//! Fixed, bounded SIDB reader integrated from ipatool-rs `crates/authorization-helper` (MIT).
//!
//! Reads only the two fixed macOS FairPlay authorization databases:
//! - `/private/var/db/fpsd/SC Info/SC Info.sidb`
//! - `/Users/Shared/SC Info/SC Info.sidb`
//!
//! Enforces `openat` + `O_NOFOLLOW`, regular-file, single hard link, owner, header,
//! size limit, and read-stability checks. Supports running either as the current
//! console user or via `sudo` (when `/private/var/db/fpsd/SC Info` is root/fpsd-only).

use std::{
    error::Error,
    ffi::CString,
    fmt,
    fs::{File, OpenOptions},
    io::Read,
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::fs::{MetadataExt, OpenOptionsExt},
    },
    path::Path,
};

use zeroize::Zeroizing;

pub const MAX_STATE_BYTES: usize = 2 * 1024 * 1024;
const CURRENT_SIDB_HEADER: [u8; 4] = [0, 7, 0, 11];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Problem {
    #[allow(dead_code)]
    Unsupported,
    MissingState,
    PermissionDenied,
    InvalidState,
    StateChanged,
    UnsafeStateMetadata,
    StateTooLarge,
    UnsupportedStateFormat,
    StateOwner,
    StateLinks,
}

impl fmt::Display for Problem {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Unsupported => "Local FairPlay authorization export requires an Apple Silicon Mac.",
            Self::MissingState => "This Mac has no readable App Store authorization database (SC Info.sidb). Sign in to Mac App Store and install at least one iPhone/iPad app first.",
            Self::PermissionDenied => "Permission denied reading /private/var/db/fpsd/SC Info/SC Info.sidb. Re-run this command with sudo.",
            Self::InvalidState => "This Mac's authorization database has an unsupported format or unsafe file metadata.",
            Self::StateChanged => "App Store authorization changed while being read. Finish any App Store activity before retrying.",
            Self::UnsafeStateMetadata => "The local authorization database has an unsupported file type or symlink component.",
            Self::StateTooLarge => "The local authorization database exceeds the 2 MiB size limit.",
            Self::UnsupportedStateFormat => "The local authorization database version is not supported (expected 0007000b header).",
            Self::StateOwner => "A local authorization database component belongs to another Mac user.",
            Self::StateLinks => "The local authorization database has multiple hard links.",
        })
    }
}

impl Error for Problem {}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Source {
    System,
    Shared,
}

impl Source {
    pub const ALL: [Self; 2] = [Self::System, Self::Shared];

    pub fn components(self) -> &'static [&'static str] {
        match self {
            Self::System => &["private", "var", "db", "fpsd", "SC Info", "SC Info.sidb"],
            Self::Shared => &["Users", "Shared", "SC Info", "SC Info.sidb"],
        }
    }

    pub fn display_path(self) -> &'static str {
        match self {
            Self::System => "/private/var/db/fpsd/SC Info/SC Info.sidb",
            Self::Shared => "/Users/Shared/SC Info/SC Info.sidb",
        }
    }
}

pub struct StateFile {
    pub source: Source,
    pub bytes: Zeroizing<Vec<u8>>,
}

pub struct Snapshot {
    pub files: Vec<StateFile>,
}

impl Snapshot {
    pub fn checked(files: Vec<StateFile>) -> Result<Self, Problem> {
        if files.is_empty() {
            return Err(Problem::MissingState);
        }
        if files.len() > 2 {
            return Err(Problem::InvalidState);
        }
        let mut seen = Vec::new();
        for file in &files {
            if seen.contains(&file.source) {
                return Err(Problem::InvalidState);
            }
            if file.bytes.len() > MAX_STATE_BYTES {
                return Err(Problem::StateTooLarge);
            }
            if file.bytes.get(..4) != Some(&CURRENT_SIDB_HEADER) {
                return Err(Problem::UnsupportedStateFormat);
            }
            seen.push(file.source);
        }
        Ok(Self { files })
    }
}

/// Determine the trusted console user UID (handling `sudo` cleanly).
pub fn invoking_uid() -> Option<u32> {
    let euid = unsafe { libc::geteuid() };
    if euid > 500 {
        return Some(euid);
    }
    std::env::var("SUDO_UID")
        .ok()
        .and_then(|v| v.parse::<u32>().ok())
        .filter(|&uid| uid > 500)
}

pub fn invoking_gid() -> Option<u32> {
    let euid = unsafe { libc::geteuid() };
    if euid > 500 {
        return Some(unsafe { libc::getegid() });
    }
    std::env::var("SUDO_GID")
        .ok()
        .and_then(|v| v.parse::<u32>().ok())
}

pub fn read_local_snapshot() -> Result<Snapshot, Problem> {
    #[cfg(not(target_os = "macos"))]
    {
        Err(Problem::Unsupported)
    }
    #[cfg(target_os = "macos")]
    {
        let allowed_uid = invoking_uid();
        let mut files = Vec::new();
        for source in Source::ALL {
            match read_fixed(Path::new("/"), source.components(), allowed_uid) {
                Ok(Some(bytes)) => files.push(StateFile { source, bytes }),
                Ok(None) => {}
                Err(error) => return Err(error),
            }
        }
        Snapshot::checked(files)
    }
}

fn map_io(error: std::io::Error) -> Problem {
    if error.kind() == std::io::ErrorKind::PermissionDenied {
        Problem::PermissionDenied
    } else if matches!(error.raw_os_error(), Some(libc::ELOOP | libc::ENOTDIR)) {
        Problem::UnsafeStateMetadata
    } else {
        Problem::InvalidState
    }
}

fn read_fixed(
    root: &Path,
    components: &[&str],
    allowed_uid: Option<u32>,
) -> Result<Option<Zeroizing<Vec<u8>>>, Problem> {
    if components.is_empty()
        || components.iter().any(|part| {
            part.is_empty() || part.contains(['/', '\\', '\0']) || matches!(*part, "." | "..")
        })
    {
        return Err(Problem::InvalidState);
    }
    let mut parent = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(root)
        .map_err(map_io)?;
    for (index, part) in components.iter().enumerate() {
        let directory = index + 1 != components.len();
        let name = CString::new(*part).map_err(|_| Problem::InvalidState)?;
        let flags = libc::O_RDONLY
            | libc::O_NOFOLLOW
            | libc::O_CLOEXEC
            | if directory {
                libc::O_DIRECTORY
            } else {
                libc::O_NONBLOCK
            };
        // SAFETY: parent remains live; the component contains no separators or NUL.
        let raw = unsafe { libc::openat(parent.as_raw_fd(), name.as_ptr(), flags) };
        if raw < 0 {
            let error = std::io::Error::last_os_error();
            if error.kind() == std::io::ErrorKind::NotFound {
                return Ok(None);
            }
            return Err(map_io(error));
        }
        // SAFETY: this call owns the fresh openat descriptor.
        let next = unsafe { File::from_raw_fd(raw) };
        let meta = next.metadata().map_err(map_io)?;
        if (directory && !meta.is_dir()) || (!directory && !meta.is_file()) {
            return Err(Problem::UnsafeStateMetadata);
        }
        if meta.uid() > 500
            && let Some(uid) = allowed_uid
            && meta.uid() != uid
        {
            return Err(Problem::StateOwner);
        }
        if !directory && meta.nlink() != 1 {
            return Err(Problem::StateLinks);
        }
        parent = next;
    }
    let before = parent.metadata().map_err(map_io)?;
    if before.len() > MAX_STATE_BYTES as u64 {
        return Err(Problem::StateTooLarge);
    }
    let mut bytes = Zeroizing::new(Vec::new());
    (&mut parent)
        .take(MAX_STATE_BYTES as u64 + 1)
        .read_to_end(&mut bytes)
        .map_err(map_io)?;
    let after = parent.metadata().map_err(map_io)?;
    if before.len() != after.len()
        || bytes.len() as u64 != after.len()
        || before.mtime() != after.mtime()
        || before.mtime_nsec() != after.mtime_nsec()
        || before.ctime() != after.ctime()
        || before.ctime_nsec() != after.ctime_nsec()
    {
        return Err(Problem::StateChanged);
    }
    if bytes.len() > MAX_STATE_BYTES {
        return Err(Problem::StateTooLarge);
    }
    Ok(Some(bytes))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        fs,
        os::unix::fs::{PermissionsExt, symlink},
    };

    #[test]
    fn bounded_reader_rejects_symlinks_hardlinks_nonfiles_and_unsafe_components() {
        let root = tempfile::tempdir().unwrap();
        fs::create_dir(root.path().join("SC Info")).unwrap();
        let file = root.path().join("SC Info/SC Info.sidb");
        fs::write(&file, [0, 7, 0, 11]).unwrap();
        fs::set_permissions(&file, fs::Permissions::from_mode(0o600)).unwrap();
        let uid = unsafe { libc::geteuid() };
        assert_eq!(
            read_fixed(root.path(), &["SC Info", "SC Info.sidb"], Some(uid))
                .unwrap()
                .unwrap()
                .as_slice(),
            [0, 7, 0, 11]
        );
        symlink("SC Info", root.path().join("alias")).unwrap();
        assert_eq!(
            read_fixed(root.path(), &["alias", "SC Info.sidb"], Some(uid)).err(),
            Some(Problem::UnsafeStateMetadata)
        );
        fs::hard_link(&file, root.path().join("linked")).unwrap();
        assert_eq!(
            read_fixed(root.path(), &["SC Info", "SC Info.sidb"], Some(uid)).err(),
            Some(Problem::StateLinks)
        );
        fs::remove_file(root.path().join("linked")).unwrap();
        assert_eq!(
            read_fixed(root.path(), &["SC Info", "SC Info.sidb"], Some(uid + 1)).err(),
            Some(Problem::StateOwner)
        );
        assert!(read_fixed(root.path(), &["SC Info"], Some(uid)).is_err());
        for name in ["../SC Info.sidb", "..", "/etc/passwd", ""] {
            assert!(read_fixed(root.path(), &[name], Some(uid)).is_err());
        }
        assert!(
            read_fixed(root.path(), &["missing"], Some(uid))
                .unwrap()
                .is_none()
        );
    }

    #[test]
    fn snapshot_checks_magic_size_and_duplicates() {
        assert_eq!(Snapshot::checked(vec![]).err(), Some(Problem::MissingState));
        let ok = || StateFile {
            source: Source::System,
            bytes: Zeroizing::new(vec![0, 7, 0, 11]),
        };
        assert!(Snapshot::checked(vec![ok()]).is_ok());
        assert_eq!(
            Snapshot::checked(vec![ok(), ok()]).err(),
            Some(Problem::InvalidState)
        );
        assert_eq!(
            Snapshot::checked(vec![StateFile {
                source: Source::Shared,
                bytes: Zeroizing::new(vec![0, 7, 0, 12]),
            }])
            .err(),
            Some(Problem::UnsupportedStateFormat)
        );
    }
}
