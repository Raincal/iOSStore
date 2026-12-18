//! Portable FairPlay authorization (`.fpauth`) encoding, verification, and atomic publishing.
//! Integrated from ipatool-rs `fairplay_authorization.rs` (MIT).

use std::{
    fs,
    io::{self, Write},
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
};

use anyhow::{Context, Result, bail, ensure};
use zeroize::Zeroizing;

use crate::{
    fairplay_current,
    hardware::hardware_mac_for_interface,
    sidb::{self, MAX_STATE_BYTES, Snapshot, Source},
};

pub const MAGIC: &[u8; 8] = b"IPATFPA1";
pub const MAX_EXPORT_BYTES: usize = 15 + 2 * (4 + MAX_STATE_BYTES);

pub struct ExportSummary {
    pub output_path: PathBuf,
    pub bytes: usize,
    pub database_count: usize,
    pub sources: Vec<Source>,
    pub hardware_mac: [u8; 6],
}

pub struct VerifiedAuthorization {
    pub hardware: [u8; 6],
    pub database_count: usize,
    pub state_hashes: Vec<String>,
}

/// Export this Apple Silicon Mac's FairPlay authorization databases to `path`.
pub fn export_local(path: &Path, interface: &str, force: bool) -> Result<ExportSummary> {
    ensure!(
        cfg!(all(target_os = "macos", target_arch = "aarch64")),
        "Local FairPlay authorization export requires an Apple Silicon Mac (arm64)."
    );
    let output_path = std::path::absolute(path).context("resolve output path")?;
    ensure!(
        output_path.file_name().is_some(),
        "Output path must include a filename (e.g. authorization.fpauth)."
    );
    let parent = output_path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    if !parent.exists() {
        fs::create_dir_all(parent)
            .with_context(|| format!("create output directory {}", parent.display()))?;
    }
    if !force {
        match fs::symlink_metadata(&output_path) {
            Ok(_) => bail!(
                "Output file {} already exists. Pass --force (-f) to overwrite it.",
                output_path.display()
            ),
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error.into()),
        }
    }

    let snapshot = sidb::read_local_snapshot()?;
    let hardware = Zeroizing::new(hardware_mac_for_interface(interface)?);
    let sources: Vec<Source> = snapshot.files.iter().map(|f| f.source).collect();
    let encoded = encode_and_verify(&hardware, &snapshot)?;
    let database_count = encoded[14] as usize;
    write_private_atomic(&output_path, &encoded, force)?;

    Ok(ExportSummary {
        output_path,
        bytes: encoded.len(),
        database_count,
        sources,
        hardware_mac: *hardware,
    })
}

/// Encode a snapshot into the `IPATFPA1` binary format and authenticate every container.
pub fn encode_and_verify(hardware: &[u8; 6], snapshot: &Snapshot) -> Result<Zeroizing<Vec<u8>>> {
    let mut containers: Vec<&[u8]> = Vec::new();
    for file in &snapshot.files {
        if !containers.contains(&file.bytes.as_slice()) {
            containers.push(&file.bytes);
        }
    }
    ensure!(
        (1..=2).contains(&containers.len()),
        "Invalid authorization database count."
    );
    let capacity = 15 + containers.iter().map(|c| 4 + c.len()).sum::<usize>();
    let mut bytes = Zeroizing::new(Vec::with_capacity(capacity));
    bytes.extend_from_slice(MAGIC);
    bytes.extend_from_slice(hardware);
    bytes.push(containers.len() as u8);
    for container in containers {
        ensure!(
            container.len() <= MAX_STATE_BYTES,
            "Authorization database exceeds the 2 MiB size limit."
        );
        bytes.extend_from_slice(&(container.len() as u32).to_le_bytes());
        bytes.extend_from_slice(container);
    }
    verify_bytes(&bytes).context("authenticate exported FairPlay authorization")?;
    Ok(bytes)
}

/// Parse and cryptographically authenticate an `.fpauth` byte buffer.
pub fn verify_bytes(bytes: &[u8]) -> Result<VerifiedAuthorization> {
    ensure!(
        bytes.len() <= MAX_EXPORT_BYTES,
        "Authorization file exceeds the maximum allowed size."
    );
    let rest = bytes
        .strip_prefix(MAGIC)
        .context("Unknown authorization format (missing IPATFPA1 header).")?;
    let (hardware, rest) = rest
        .split_first_chunk::<6>()
        .context("Missing 6-byte hardware binding.")?;
    let (&count, mut remainder) = rest.split_first().context("Missing database count.")?;
    ensure!(
        (1..=2).contains(&count),
        "Invalid authorization database count ({count})."
    );
    let mut state_hashes = Vec::with_capacity(count as usize);
    for _ in 0..count {
        let (size, next) = remainder
            .split_first_chunk::<4>()
            .context("Missing database length.")?;
        let size = u32::from_le_bytes(*size) as usize;
        ensure!(
            size <= MAX_STATE_BYTES,
            "Authorization database exceeds the 2 MiB size limit."
        );
        let (container, next) = next
            .split_at_checked(size)
            .context("Truncated authorization database.")?;
        let decoded = fairplay_current::state::decode(container, hardware)?;
        state_hashes.push(decoded.state_sha256);
        remainder = next;
    }
    ensure!(
        remainder.is_empty(),
        "Unexpected trailing bytes after authorization databases."
    );
    Ok(VerifiedAuthorization {
        hardware: *hardware,
        database_count: count as usize,
        state_hashes,
    })
}

/// Read and authenticate an existing `.fpauth` file from disk.
pub fn verify_file(path: &Path) -> Result<VerifiedAuthorization> {
    let meta = fs::metadata(path).with_context(|| format!("stat {}", path.display()))?;
    ensure!(
        meta.len() <= MAX_EXPORT_BYTES as u64,
        "Authorization file exceeds maximum supported size."
    );
    let bytes = Zeroizing::new(fs::read(path).with_context(|| format!("read {}", path.display()))?);
    verify_bytes(&bytes)
}

fn write_private_atomic(path: &Path, bytes: &[u8], force: bool) -> Result<()> {
    let parent = path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    let mut temporary = tempfile::NamedTempFile::new_in(parent)
        .with_context(|| format!("create temporary file in {}", parent.display()))?;
    temporary
        .as_file()
        .set_permissions(fs::Permissions::from_mode(0o600))
        .context("set 0600 permissions on temporary authorization file")?;
    temporary.write_all(bytes)?;
    temporary.as_file().sync_all()?;

    // If invoked via sudo, hand ownership back to the console user so they can
    // transfer the file to Android without needing root permissions.
    if unsafe { libc::geteuid() } == 0
        && let (Some(uid), Some(gid)) = (sidb::invoking_uid(), sidb::invoking_gid())
    {
        use std::os::fd::AsRawFd;
        unsafe {
            libc::fchown(temporary.as_file().as_raw_fd(), uid, gid);
        }
    }

    if force {
        temporary
            .persist(path)
            .map_err(|e| e.error)
            .with_context(|| format!("write {}", path.display()))?;
    } else {
        temporary
            .persist_noclobber(path)
            .map_err(|e| e.error)
            .with_context(|| format!("publish {}", path.display()))?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sidb::StateFile;

    #[derive(serde::Deserialize)]
    struct Control {
        container: Vec<u8>,
        hardware: [u8; 6],
        state_sha256: String,
    }

    #[derive(serde::Deserialize)]
    struct Fixture {
        controls: Vec<Control>,
    }

    fn controls() -> Vec<Control> {
        let raw = include_str!(
            "../../../app/src/main/cpp/tests/data/fairplay/fairplay-current-recovery-public-vectors.json"
        );
        serde_json::from_str::<Fixture>(raw).unwrap().controls
    }

    #[test]
    fn encodes_verifies_and_rejects_tampering_on_real_ipatool_vectors() {
        let controls = controls();
        assert_eq!(controls.len(), 2);
        let first = &controls[0];
        let second = &controls[1];
        assert_eq!(first.hardware, second.hardware);

        let snapshot = Snapshot::checked(vec![
            StateFile {
                source: Source::System,
                bytes: Zeroizing::new(first.container.clone()),
            },
            StateFile {
                source: Source::Shared,
                bytes: Zeroizing::new(second.container.clone()),
            },
        ])
        .unwrap();

        let encoded = encode_and_verify(&first.hardware, &snapshot).unwrap();
        assert_eq!(&encoded[..8], MAGIC);
        assert_eq!(&encoded[8..14], &first.hardware);
        assert_eq!(encoded[14], 2);

        let verified = verify_bytes(&encoded).unwrap();
        assert_eq!(verified.database_count, 2);
        assert_eq!(verified.hardware, first.hardware);
        assert_eq!(
            verified.state_hashes,
            vec![first.state_sha256.clone(), second.state_sha256.clone()]
        );

        // Deduplicates identical databases.
        let dup_snapshot = Snapshot::checked(vec![
            StateFile {
                source: Source::System,
                bytes: Zeroizing::new(first.container.clone()),
            },
            StateFile {
                source: Source::Shared,
                bytes: Zeroizing::new(first.container.clone()),
            },
        ])
        .unwrap();
        let dedup = encode_and_verify(&first.hardware, &dup_snapshot).unwrap();
        assert_eq!(dedup[14], 1);

        // Tampering or truncation must fail authentication.
        let mut tampered = encoded.to_vec();
        *tampered.last_mut().unwrap() ^= 1;
        assert!(verify_bytes(&tampered).is_err());
        assert!(verify_bytes(&encoded[..encoded.len() - 1]).is_err());

        // Atomic file write + verify roundtrip.
        let dir = tempfile::tempdir().unwrap();
        let out = dir.path().join("authorization.fpauth");
        write_private_atomic(&out, &encoded, false).unwrap();
        assert_eq!(fs::metadata(&out).unwrap().permissions().mode() & 0o777, 0o600);
        assert!(write_private_atomic(&out, &encoded, false).is_err());
        write_private_atomic(&out, &encoded, true).unwrap();
        let roundtrip = verify_file(&out).unwrap();
        assert_eq!(roundtrip.database_count, 2);
    }
}
