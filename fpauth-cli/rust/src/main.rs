//! Standalone macOS CLI tool for exporting FairPlay `.fpauth` authorization files
//! for the iOS Store Android app.
//!
//! Core FairPlay SIDB reader, hardware binding, container authentication, and
//! `IPATFPA1` export format are integrated from `ipatool-rs` (MIT).

mod fairplay_current;
mod fpauth;
mod hardware;
mod sidb;

use std::{
    env,
    path::{Path, PathBuf},
    process::{Command, ExitCode},
};

use anyhow::{Context, Result, bail};

const VERSION: &str = env!("CARGO_PKG_VERSION");
const DEFAULT_OUTPUT: &str = "authorization.fpauth";
const DEFAULT_ADB_REMOTE: &str =
    "/sdcard/Android/data/com.wind.iosstore/files/fpauth/authorization.fpauth";

struct Args {
    output: PathBuf,
    force: bool,
    interface: String,
    verify: Option<PathBuf>,
    adb_push: bool,
    adb_remote: String,
    adb_serial: Option<String>,
    upload_url: Option<String>,
    help: bool,
    version: bool,
}

impl Default for Args {
    fn default() -> Self {
        Self {
            output: PathBuf::from(DEFAULT_OUTPUT),
            force: false,
            interface: "en0".to_string(),
            verify: None,
            adb_push: false,
            adb_remote: DEFAULT_ADB_REMOTE.to_string(),
            adb_serial: None,
            upload_url: None,
            help: false,
            version: false,
        }
    }
}

fn parse_args() -> Result<Args> {
    let mut args = Args::default();
    let mut iter = env::args().skip(1);
    while let Some(arg) = iter.next() {
        match arg.as_str() {
            "-h" | "--help" => args.help = true,
            "-V" | "--version" => args.version = true,
            "-f" | "--force" => args.force = true,
            "-o" | "--output" => {
                let value = iter.next().context("missing value for --output")?;
                args.output = PathBuf::from(value);
            }
            "--interface" => {
                args.interface = iter.next().context("missing value for --interface")?;
            }
            "--verify" => {
                let value = iter.next().context("missing value for --verify")?;
                args.verify = Some(PathBuf::from(value));
            }
            "--adb-push" => {
                args.adb_push = true;
            }
            "--adb-path" => {
                args.adb_remote = iter.next().context("missing value for --adb-path")?;
            }
            "--adb-serial" | "-s" => {
                args.adb_serial = Some(iter.next().context("missing value for --adb-serial")?);
            }
            "--upload-url" => {
                args.upload_url = Some(iter.next().context("missing value for --upload-url")?);
            }
            other if other.starts_with('-') => {
                bail!("unknown option: {other}\nRun with --help for usage.");
            }
            positional => {
                args.output = PathBuf::from(positional);
            }
        }
    }
    Ok(args)
}

fn print_help() {
    println!(
        "\
ipadownload-fpauth v{VERSION}
Export this Apple Silicon Mac's FairPlay authorization (.fpauth) for iOS Store (Android).

USAGE:
  sudo ./ipadownload-fpauth [OPTIONS]

OPTIONS:
  -o, --output <FILE>        Output .fpauth file path (default: ./{DEFAULT_OUTPUT})
  -f, --force                Overwrite output file if it already exists
      --interface <NAME>     Built-in network interface for hardware MAC (default: en0)
      --verify <FILE>        Verify an existing .fpauth file without exporting
      --adb-push             Automatically push the exported .fpauth to Android via adb
      --adb-path <REMOTE>    Remote Android destination for --adb-push
                             (default: {DEFAULT_ADB_REMOTE})
  -s, --adb-serial <SERIAL>  Target Android device serial for adb -s <SERIAL>
      --upload-url <URL>     Upload the exported .fpauth to Android app's LAN server URL
  -h, --help                 Print help information
  -V, --version              Print version

EXAMPLES:
  sudo ./ipadownload-fpauth -f -o ./authorization.fpauth
  sudo ./ipadownload-fpauth -f --adb-push
  sudo ./ipadownload-fpauth -f --upload-url http://192.168.1.10:18765/upload"
    );
}

fn format_mac(mac: &[u8; 6]) -> String {
    mac.iter()
        .map(|b| format!("{b:02X}"))
        .collect::<Vec<_>>()
        .join(":")
}

fn find_adb() -> Option<PathBuf> {
    if let Ok(path) = env::var("ADB")
        && Path::new(&path).is_file()
    {
        return Some(PathBuf::from(path));
    }
    if let Ok(paths) = env::var("PATH") {
        for dir in env::split_paths(&paths) {
            let candidate = dir.join("adb");
            if candidate.is_file() {
                return Some(candidate);
            }
        }
    }
    let mut candidates = vec![
        PathBuf::from("/opt/homebrew/bin/adb"),
        PathBuf::from("/usr/local/bin/adb"),
    ];
    for home in candidate_homes() {
        candidates.push(home.join("Library/Android/sdk/platform-tools/adb"));
    }
    candidates.into_iter().find(|p| p.is_file())
}

fn candidate_homes() -> Vec<PathBuf> {
    let mut homes = Vec::new();
    if let Ok(sudo_user) = env::var("SUDO_USER")
        && !sudo_user.is_empty()
    {
        homes.push(PathBuf::from("/Users").join(&sudo_user));
    }
    if let Ok(home) = env::var("HOME")
        && !home.is_empty()
    {
        let p = PathBuf::from(home);
        if !homes.contains(&p) {
            homes.push(p);
        }
    }
    homes
}

fn adb_push(local: &Path, remote: &str, serial: Option<&str>) -> Result<()> {
    let adb = find_adb().context(
        "未在 PATH 或 Android SDK 目录中找到 adb。请手动执行：\n  adb push <fpauth> <remote>",
    )?;
    let mut cmd = Command::new(&adb);
    if let Some(s) = serial {
        cmd.args(["-s", s]);
    }
    cmd.arg("push").arg(local).arg(remote);
    println!("正在通过 adb 推送到 Android 设备...");
    let status = cmd
        .status()
        .with_context(|| format!("execute {}", adb.display()))?;
    if !status.success() {
        bail!(
            "adb push 失败（退出码 {:?}）。若连接了多台设备，请使用 --adb-serial <设备序列号>，或手动执行：\n  adb push {} {}",
            status.code(),
            local.display(),
            remote
        );
    }
    println!("已推送到 Android：{remote}");
    println!("iOS Store App 将自动检测并导入该授权文件！");
    Ok(())
}

fn upload_to_lan(local: &Path, url: &str) -> Result<()> {
    println!("正在上传到 Android 局域网服务 ({url})...");
    let output = Command::new("/usr/bin/curl")
        .args([
            "-fsS",
            "-X",
            "POST",
            "-H",
            "Content-Type: application/octet-stream",
            "--data-binary",
        ])
        .arg(format!("@{}", local.display()))
        .arg(url)
        .output()
        .context("run /usr/bin/curl to upload .fpauth")?;
    if !output.status.success() {
        let stderr = String::from_utf8_lossy(&output.stderr);
        bail!("上传到 {url} 失败：{}", stderr.trim());
    }
    let body = String::from_utf8_lossy(&output.stdout);
    println!("上传成功！Android 响应：{}", body.trim());
    Ok(())
}

fn run() -> Result<()> {
    let args = parse_args()?;
    if args.help {
        print_help();
        return Ok(());
    }
    if args.version {
        println!("ipadownload-fpauth {VERSION}");
        return Ok(());
    }

    if let Some(path) = args.verify {
        let verified = fpauth::verify_file(&path)?;
        println!("校验通过：{}", path.display());
        println!("  硬件标识 (MAC): {}", format_mac(&verified.hardware));
        println!("  授权数据库数量: {}", verified.database_count);
        for (i, hash) in verified.state_hashes.iter().enumerate() {
            println!("  数据库 #{}: sha256={hash}", i + 1);
        }
        return Ok(());
    }

    let summary = match fpauth::export_local(&args.output, &args.interface, args.force) {
        Ok(summary) => summary,
        Err(error) => {
            if error.downcast_ref::<sidb::Problem>() == Some(&sidb::Problem::PermissionDenied) {
                eprintln!("错误：权限不足，无法读取系统 FairPlay 数据库 (/private/var/db/fpsd/SC Info/SC Info.sidb)。");
                eprintln!("请使用 sudo 重新运行：");
                let exe = env::args().next().unwrap_or_else(|| "./ipadownload-fpauth".into());
                let extra: Vec<String> = env::args().skip(1).collect();
                if extra.is_empty() {
                    eprintln!("  sudo {exe} -f");
                } else {
                    eprintln!("  sudo {exe} {}", extra.join(" "));
                }
                std::process::exit(2);
            }
            return Err(error);
        }
    };

    println!("FairPlay 授权文件已生成并校验通过！");
    println!("  输出文件: {}", summary.output_path.display());
    println!("  文件大小: {} 字节", summary.bytes);
    println!("  硬件标识: {}", format_mac(&summary.hardware_mac));
    println!(
        "  数据来源: {} ({} 个数据库)",
        summary
            .sources
            .iter()
            .map(|s| s.display_path())
            .collect::<Vec<_>>()
            .join(", "),
        summary.database_count
    );

    if let Some(url) = args.upload_url.as_deref() {
        upload_to_lan(&summary.output_path, url)?;
    } else if args.adb_push {
        adb_push(
            &summary.output_path,
            &args.adb_remote,
            args.adb_serial.as_deref(),
        )?;
    } else {
        println!();
        println!("下一步：将授权文件传输到 Android（iOS Store 会自动导入）：");
        println!(
            "  adb push \"{}\" \"{}\"",
            summary.output_path.display(),
            args.adb_remote
        );
    }

    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("导出失败：{error:#}");
            ExitCode::FAILURE
        }
    }
}
