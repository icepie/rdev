use std::{
    env,
    fs::File,
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicBool, Ordering},
        Mutex, OnceLock,
    },
    thread,
    time::{Duration, Instant},
};

use anyhow::{anyhow, Context, Result};
use base64::{engine::general_purpose::STANDARD as BASE64, Engine as _};
use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use self_update::{backends::github, Download, Extract};
use serde::Serialize;
use tempfile::TempDir;
use tracing::{info, warn};

const REPO_OWNER: &str = "icepie";
const REPO_NAME: &str = "rdev";

/// Embedded ed25519 public key (base64, 32 bytes) verifying release asset
/// signatures. Assets are signed in CI by scripts/sign with the private key
/// stored in the RDEV_UPDATE_SIGNING_KEY GitHub secret; unsigned or tampered
/// downloads must never be applied.
const UPDATE_PUBLIC_KEY_B64: &str = "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk=";

const DEFAULT_PROXY_PREFIXES: &[&str] = &[
    "",
    "https://gh-proxy.com/",
    "https://gh-proxy.net/",
    "https://gh.llkk.cc/",
    "https://hub.gitmirror.com/",
];

#[derive(Debug, Clone)]
pub struct Config {
    pub version: &'static str,
    pub enabled: bool,
    pub interval: Duration,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ApplyResult {
    pub status: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub current_version: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub target_version: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub target_flavor: String,
    #[serde(skip_serializing)]
    pub executable_path: Option<PathBuf>,
    #[serde(skip_serializing)]
    pub updated: bool,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub message: String,
}

static UPDATING: AtomicBool = AtomicBool::new(false);
static INITIAL_EXE: OnceLock<PathBuf> = OnceLock::new();
static SERVER_TARGET: OnceLock<Mutex<(String, bool)>> = OnceLock::new();

pub fn set_server_target(url: String, server_only: bool) {
    let lock = SERVER_TARGET.get_or_init(|| Mutex::new((String::new(), false)));
    if let Ok(mut guard) = lock.lock() {
        *guard = (url.trim().to_string(), server_only);
    }
}

pub fn current_server_target() -> (String, bool) {
    if let Ok(env_url) = env::var("RDEV_UPDATE_SERVER") {
        let trimmed = env_url.trim().to_string();
        if !trimmed.is_empty() {
            let server_only = SERVER_TARGET
                .get()
                .and_then(|lock| lock.lock().ok().map(|g| g.1))
                .unwrap_or(false);
            return (trimmed, server_only);
        }
    }
    SERVER_TARGET
        .get()
        .and_then(|lock| lock.lock().ok().map(|g| g.clone()))
        .unwrap_or_default()
}

fn clean_self_executable_path(path: PathBuf) -> PathBuf {
    let raw = path.to_string_lossy();
    let trimmed = raw.strip_suffix(" (deleted)").unwrap_or(&raw);
    let cleaned = PathBuf::from(trimmed);
    let Some(dir) = cleaned.parent() else {
        return cleaned;
    };
    let Some(mut base) = cleaned
        .file_name()
        .map(|s| s.to_string_lossy().into_owned())
    else {
        return cleaned;
    };
    while base.starts_with('.') && base.ends_with(".old") && base.len() > "..old".len() {
        let unwrapped = base
            .strip_prefix('.')
            .and_then(|s| s.strip_suffix(".old"))
            .unwrap_or("");
        if unwrapped.is_empty() {
            break;
        }
        base = unwrapped.to_string();
    }
    dir.join(base)
}

/// Capture the current executable path once at startup before any self-replace
/// unlinks or renames the running binary (which causes `/proc/self/exe` on
/// Linux to drift to `.old (deleted)`).
pub fn capture_initial_exe() -> Option<PathBuf> {
    if let Some(existing) = INITIAL_EXE.get() {
        return Some(existing.clone());
    }
    let exe = env::current_exe().ok()?;
    let cleaned = clean_self_executable_path(exe);
    let _ = INITIAL_EXE.set(cleaned.clone());
    Some(INITIAL_EXE.get().cloned().unwrap_or(cleaned))
}

struct UpdateGuard;

impl UpdateGuard {
    fn try_acquire() -> Option<Self> {
        UPDATING
            .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .ok()
            .map(|_| Self)
    }
}

impl Drop for UpdateGuard {
    fn drop(&mut self) {
        UPDATING.store(false, Ordering::Release);
    }
}

pub fn supports_self_update(version: &str) -> bool {
    if cfg!(target_os = "android") {
        return false;
    }
    let current = normalize_version(version);
    !current.is_empty() && current != "dev" && release_asset_name().is_some()
}

pub fn restart_self_current() -> Result<()> {
    restart_self_with_args(None, None)
}

pub fn restart_self_with_args(executable: Option<&Path>, args: Option<&[String]>) -> Result<()> {
    #[cfg(any(unix, windows))]
    {
        let resolved = match executable {
            Some(path) => path.to_path_buf(),
            None => capture_initial_exe()
                .or_else(|| env::current_exe().ok().map(clean_self_executable_path))
                .context("resolve current executable")?,
        };
        restart_self(&resolved, args)
    }
    #[cfg(not(any(unix, windows)))]
    {
        let _ = (executable, args);
        Err(anyhow!("self-restart is not supported on this platform"))
    }
}

pub fn start(cfg: Config) {
    if !cfg.enabled {
        return;
    }
    let interval = if cfg.interval.is_zero() {
        Duration::from_secs(60)
    } else {
        cfg.interval
    };
    thread::spawn(move || run(Config { interval, ..cfg }));
}

fn run(cfg: Config) {
    let mut failures = FailureLog::default();
    thread::sleep(Duration::from_secs(60));
    loop {
        let (server_url, server_only) = current_server_target();
        match check_and_apply_with_options(cfg.version, "", &server_url, server_only) {
            Ok(res) if res.updated => {
                info!("auto-update applied; restarting rdev-client-rs");
                #[cfg(any(unix, windows))]
                if let Err(err) = restart_self_with_args(res.executable_path.as_deref(), None) {
                    warn!("auto-update restart failed: {err:#}");
                }
                #[cfg(not(any(unix, windows)))]
                info!("auto-update applied; restart rdev-client-rs to use the new version");
                return;
            }
            Ok(_) => failures.recovered(),
            Err(err) => failures.record(&err),
        }
        thread::sleep(cfg.interval);
    }
}

#[cfg(unix)]
fn restart_self(executable: &Path, args: Option<&[String]>) -> Result<()> {
    use std::os::unix::process::CommandExt;

    let mut cmd = std::process::Command::new(executable);
    match args {
        Some(custom) => {
            cmd.args(custom);
        }
        None => {
            cmd.args(env::args_os().skip(1));
        }
    }
    let error = cmd.exec();
    Err(error).with_context(|| format!("exec updated binary {}", executable.display()))
}

#[cfg(windows)]
fn restart_self(executable: &std::path::Path, args: Option<&[String]>) -> Result<()> {
    use std::process::Command;

    let parent_pid = std::process::id().to_string();
    let mut cmd = Command::new(executable);
    match args {
        Some(custom) => {
            cmd.args(custom);
        }
        None => {
            cmd.args(env::args_os().skip(1));
        }
    }
    cmd.env("RDEV_UPDATE_PARENT_PID", parent_pid)
        .spawn()
        .with_context(|| format!("spawn updated executable {}", executable.display()))?;
    std::process::exit(0);
}

#[cfg(windows)]
pub fn wait_for_update_parent() {
    use windows_sys::Win32::Foundation::CloseHandle;
    use windows_sys::Win32::System::Threading::{OpenProcess, WaitForSingleObject, INFINITE};

    const SYNCHRONIZE: u32 = 0x0010_0000;

    let Ok(pid) = env::var("RDEV_UPDATE_PARENT_PID") else {
        return;
    };
    let Ok(pid) = pid.parse::<u32>() else {
        return;
    };
    let handle = unsafe { OpenProcess(SYNCHRONIZE, 0, pid) };
    if handle.is_null() {
        return;
    }
    unsafe {
        WaitForSingleObject(handle, INFINITE);
        CloseHandle(handle);
    }
}

pub fn check_and_apply(cfg: &Config) -> Result<bool> {
    let (server_url, server_only) = current_server_target();
    let res = check_and_apply_with_options(cfg.version, "", &server_url, server_only)?;
    Ok(res.updated)
}

pub fn check_and_apply_with_server(
    version: &str,
    target_version: &str,
    server_base_url: &str,
) -> Result<ApplyResult> {
    check_and_apply_with_options(version, target_version, server_base_url, false)
}

pub fn check_and_apply_with_options(
    version: &str,
    target_version: &str,
    server_base_url: &str,
    server_only: bool,
) -> Result<ApplyResult> {
    check_and_apply_with_flavor(version, target_version, "", server_base_url, server_only)
}

pub fn check_and_apply_with_flavor(
    version: &str,
    target_version: &str,
    target_flavor: &str,
    server_base_url: &str,
    server_only: bool,
) -> Result<ApplyResult> {
    let current = normalize_version(version);
    if cfg!(target_os = "android") {
        return Ok(ApplyResult {
            status: "unsupported".to_string(),
            current_version: current,
            target_version: String::new(),
            target_flavor: target_flavor.trim().to_string(),
            executable_path: None,
            updated: false,
            message: "Android requires manual APK installation".to_string(),
        });
    }
    if current.is_empty() || current == "dev" {
        return Ok(ApplyResult {
            status: "unsupported".to_string(),
            current_version: "dev".to_string(),
            target_version: String::new(),
            target_flavor: target_flavor.trim().to_string(),
            executable_path: None,
            updated: false,
            message: "development builds cannot self-update".to_string(),
        });
    }
    let Some(_guard) = UpdateGuard::try_acquire() else {
        return Ok(ApplyResult {
            status: "updating".to_string(),
            current_version: format!("v{current}"),
            target_version: String::new(),
            target_flavor: target_flavor.trim().to_string(),
            executable_path: None,
            updated: false,
            message: "update already in progress".to_string(),
        });
    };

    let specs = match resolve_target_assets(target_flavor) {
        Ok(specs) => specs,
        Err(err) => {
            return Ok(ApplyResult {
                status: "unsupported".to_string(),
                current_version: format!("v{current}"),
                target_version: String::new(),
                target_flavor: target_flavor.trim().to_string(),
                executable_path: None,
                updated: false,
                message: err.to_string(),
            });
        }
    };

    let normalized_base = normalize_server_base_url(server_base_url);
    if normalized_base.is_none() && server_only {
        return Err(anyhow!(
            "server-hosted updates enabled but update server URL is empty"
        ));
    }

    let tmp = TempDir::new().context("create updater temp dir")?;
    let mut last_err: Option<anyhow::Error> = None;
    let mut preflight_err: Option<anyhow::Error> = None;
    let mut chosen: Option<(TargetAssetSpec, String, PathBuf, Option<PathBuf>)> = None;

    for (idx, spec) in specs.into_iter().enumerate() {
        let asset_name = spec.asset_name.clone();
        let attempt_dir = tmp.path().join(format!("attempt-{idx}"));
        std::fs::create_dir_all(&attempt_dir).context("create attempt staging dir")?;
        let archive_path = attempt_dir.join(&asset_name);
        let sig_path = attempt_dir.join(format!("{asset_name}.sig"));

        let mut server_err = None;
        let mut resolved_tag: Option<String> = None;

        if let Some(base_url) = normalized_base.as_deref() {
            match fetch_from_server(
                base_url,
                &asset_name,
                &current,
                target_version,
                spec.flavor_switch,
                &archive_path,
                &sig_path,
            ) {
                Ok(ServerFetch::UpToDate(tag)) => {
                    return Ok(ApplyResult {
                        status: "up_to_date".to_string(),
                        current_version: format!("v{current}"),
                        target_version: tag,
                        target_flavor: spec.target_flavor.to_string(),
                        executable_path: None,
                        updated: false,
                        message: "already on latest version".to_string(),
                    });
                }
                Ok(ServerFetch::Downloaded(tag)) => {
                    resolved_tag = Some(tag);
                }
                Err(err) => {
                    server_err = Some(err);
                }
            }
        }

        let target_tag = if let Some(tag) = resolved_tag {
            tag
        } else if server_only {
            last_err = Some(match server_err {
                Some(srv) => anyhow!("server update failed ({asset_name}): {srv:#}"),
                None => anyhow!("server-hosted updates enabled but update server URL is empty"),
            });
            continue;
        } else {
            match fetch_from_github(
                &asset_name,
                &current,
                spec.flavor_switch,
                &archive_path,
                &sig_path,
            ) {
                Ok(ServerFetch::UpToDate(tag)) => {
                    return Ok(ApplyResult {
                        status: "up_to_date".to_string(),
                        current_version: format!("v{current}"),
                        target_version: tag,
                        target_flavor: spec.target_flavor.to_string(),
                        executable_path: None,
                        updated: false,
                        message: "already on latest version".to_string(),
                    });
                }
                Ok(ServerFetch::Downloaded(tag)) => tag,
                Err(err) => {
                    last_err = Some(match server_err {
                        Some(srv) => anyhow!("server proxy: {srv:#}; github: {err:#}"),
                        None => err,
                    });
                    continue;
                }
            }
        };

        // Security: every download path (server proxy, third-party proxies, direct
        // GitHub) cannot be trusted until its detached ed25519 signature verifies
        // against the embedded public key.
        let sig_b64 = std::fs::read_to_string(&sig_path).context("read release asset signature")?;
        let archive_bytes = std::fs::read(&archive_path)
            .with_context(|| format!("read downloaded asset {asset_name}"))?;
        verify_asset_signature(&archive_bytes, &sig_b64)
            .with_context(|| format!("reject release asset {asset_name}"))?;

        if spec.is_archive {
            let extract_dir = attempt_dir.join("extracted");
            std::fs::create_dir_all(&extract_dir).context("create archive extract dir")?;
            Extract::from_source(&archive_path)
                .extract_into(&extract_dir)
                .with_context(|| format!("extract {asset_name}"))?;
            let pkg_dir = extract_dir.join(package_dir_name(&asset_name));
            let new_exe = pkg_dir.join(binary_name());
            if !new_exe.is_file() {
                last_err = Some(anyhow!(
                    "binary {} not found in {asset_name}",
                    new_exe.display()
                ));
                continue;
            }
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                let _ = std::fs::set_permissions(&new_exe, std::fs::Permissions::from_mode(0o755));
            }
            if let Err(err) = preflight_candidate(&new_exe) {
                preflight_err = Some(anyhow!("{asset_name}: {err:#}"));
                last_err = Some(anyhow!("{asset_name}: {err:#}"));
                continue;
            }
            chosen = Some((spec, target_tag, new_exe, Some(pkg_dir)));
            break;
        } else {
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                let _ =
                    std::fs::set_permissions(&archive_path, std::fs::Permissions::from_mode(0o755));
            }
            if let Err(err) = preflight_candidate(&archive_path) {
                preflight_err = Some(anyhow!("{asset_name}: {err:#}"));
                last_err = Some(anyhow!("{asset_name}: {err:#}"));
                continue;
            }
            chosen = Some((spec, target_tag, archive_path, None));
            break;
        }
    }

    let Some((spec, target_tag, staged_bin, staged_pkg_dir)) = chosen else {
        return Err(preflight_err
            .or(last_err)
            .unwrap_or_else(|| anyhow!("no compatible release asset found")));
    };

    // Capture the original executable path before self_replace unlinks/renames it.
    let current_exe =
        capture_initial_exe().or_else(|| env::current_exe().ok().map(clean_self_executable_path));
    let (target_exe, use_self_replace) =
        resolve_install_target(current_exe.as_deref(), spec.target_flavor)?;

    if let Some(pkg_dir) = staged_pkg_dir.as_deref() {
        if let Some(dest_dir) = target_exe.parent() {
            copy_sibling_runtime_files(pkg_dir, dest_dir, binary_name())
                .with_context(|| format!("copy sibling runtime files to {}", dest_dir.display()))?;
        }
    }

    if use_self_replace {
        self_replace::self_replace(&staged_bin).context("replace current executable")?;
    } else {
        install_binary_atomic(&staged_bin, &target_exe)
            .with_context(|| format!("install binary to {}", target_exe.display()))?;
    }

    let message = if spec.flavor_switch {
        if spec.asset_name.contains("-headless") {
            format!(
                "switched client to {} headless ({target_tag}), restarting",
                spec.target_flavor
            )
        } else {
            format!(
                "switched client to {} ({target_tag}), restarting",
                spec.target_flavor
            )
        }
    } else {
        "update applied, restarting client".to_string()
    };

    Ok(ApplyResult {
        status: "updating".to_string(),
        current_version: format!("v{current}"),
        target_version: target_tag,
        target_flavor: spec.target_flavor.to_string(),
        executable_path: Some(target_exe),
        updated: true,
        message,
    })
}

fn preflight_candidate(bin_path: &Path) -> Result<()> {
    let mut cmd = std::process::Command::new(bin_path);
    cmd.arg("--version")
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped());
    if let Some(dir) = bin_path.parent() {
        cmd.current_dir(dir);
    }
    let mut child = cmd
        .spawn()
        .with_context(|| format!("spawn pre-flight check {}", bin_path.display()))?;
    let deadline = Instant::now() + Duration::from_secs(10);
    loop {
        if let Some(status) = child.try_wait().context("wait pre-flight check")? {
            let output = child.wait_with_output().context("read pre-flight output")?;
            if status.success() {
                return Ok(());
            }
            let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();
            let stdout = String::from_utf8_lossy(&output.stdout).trim().to_string();
            let detail = if !stderr.is_empty() { stderr } else { stdout };
            let snippet = if detail.len() > 280 {
                format!("{}...", &detail[..280])
            } else {
                detail
            };
            if snippet.is_empty() {
                return Err(anyhow!("pre-flight check failed ({status})"));
            }
            return Err(anyhow!("pre-flight check failed ({status}): {snippet}"));
        }
        if Instant::now() >= deadline {
            let _ = child.kill();
            let _ = child.wait();
            return Err(anyhow!("pre-flight check timed out after 10s"));
        }
        thread::sleep(Duration::from_millis(50));
    }
}

#[cfg(any(windows, test))]
fn is_temp_runner_path(path: &Path) -> bool {
    let lower = path.to_string_lossy().to_ascii_lowercase();
    let sep = std::path::MAIN_SEPARATOR;
    lower.contains(&format!("{sep}rdev-run-")) || lower.contains(&format!("{sep}rdev-run."))
}

fn persistent_fallback_exe_path(flavor: &str) -> Result<PathBuf> {
    let mut candidates: Vec<PathBuf> = Vec::new();
    #[cfg(windows)]
    {
        if let Ok(local) = env::var("LOCALAPPDATA") {
            let trimmed = local.trim();
            if !trimmed.is_empty() {
                candidates.push(PathBuf::from(trimmed).join("rdev").join("runtime"));
            }
        }
        if let Ok(profile) = env::var("USERPROFILE") {
            let trimmed = profile.trim();
            if !trimmed.is_empty() {
                candidates.push(PathBuf::from(trimmed).join(".rdev").join("runtime"));
            }
        }
    }
    #[cfg(not(windows))]
    {
        if let Ok(xdg) = env::var("XDG_DATA_HOME") {
            let trimmed = xdg.trim();
            if !trimmed.is_empty() {
                candidates.push(PathBuf::from(trimmed).join("rdev").join("bin"));
            }
        }
        if let Ok(home) = env::var("HOME") {
            let trimmed = home.trim();
            if !trimmed.is_empty() {
                candidates.push(
                    PathBuf::from(trimmed)
                        .join(".local")
                        .join("share")
                        .join("rdev")
                        .join("bin"),
                );
                candidates.push(
                    PathBuf::from(trimmed)
                        .join(".cache")
                        .join("rdev")
                        .join("bin"),
                );
            }
        }
    }
    for dir in candidates {
        if std::fs::create_dir_all(&dir).is_ok() {
            #[cfg(windows)]
            let name = if flavor.is_empty() {
                "rdev-client.exe".to_string()
            } else {
                format!("rdev-{flavor}.exe")
            };
            #[cfg(not(windows))]
            let name = {
                let _ = flavor;
                "rdev-client".to_string()
            };
            return Ok(dir.join(name));
        }
    }
    Err(anyhow!(
        "no writable persistent runtime directory available for update"
    ))
}

fn resolve_install_target(current_exe: Option<&Path>, flavor: &str) -> Result<(PathBuf, bool)> {
    if let Some(exe) = current_exe {
        if exe.exists() {
            #[cfg(windows)]
            if is_temp_runner_path(exe) {
                if let Ok(relocated) = persistent_fallback_exe_path(flavor) {
                    return Ok((relocated, false));
                }
            }
            return Ok((exe.to_path_buf(), true));
        }
    }
    let fallback = persistent_fallback_exe_path(flavor)?;
    Ok((fallback, false))
}

fn copy_sibling_runtime_files(src_dir: &Path, dest_dir: &Path, skip_bin: &str) -> Result<()> {
    std::fs::create_dir_all(dest_dir)?;
    copy_dir_recursive(src_dir, dest_dir, Some(skip_bin))
}

fn copy_dir_recursive(src_dir: &Path, dest_dir: &Path, skip_root_bin: Option<&str>) -> Result<()> {
    for entry in std::fs::read_dir(src_dir)? {
        let entry = entry?;
        let name = entry.file_name();
        let name_str = name.to_string_lossy();
        if let Some(skip) = skip_root_bin {
            if name_str == skip || name_str == "VERSION.txt" || name_str == "BUILD_INFO.txt" {
                continue;
            }
        }
        let src_path = entry.path();
        let dst_path = dest_dir.join(&name);
        let file_type = entry.file_type()?;
        if file_type.is_dir() {
            std::fs::create_dir_all(&dst_path)?;
            copy_dir_recursive(&src_path, &dst_path, None)?;
        } else if file_type.is_file() {
            let tmp_path = dst_path.with_extension("rdev-tmp");
            std::fs::copy(&src_path, &tmp_path)?;
            if let Err(err) = std::fs::rename(&tmp_path, &dst_path) {
                let _ = std::fs::remove_file(&dst_path);
                if std::fs::rename(&tmp_path, &dst_path).is_err() {
                    let _ = std::fs::remove_file(&tmp_path);
                    return Err(err.into());
                }
            }
        }
    }
    Ok(())
}

fn install_binary_atomic(src_bin: &Path, dst_bin: &Path) -> Result<()> {
    let dest_dir = dst_bin
        .parent()
        .ok_or_else(|| anyhow!("invalid target executable path"))?;
    std::fs::create_dir_all(dest_dir)?;
    let tmp_path = dest_dir.join(format!(".rdev-install-{}", std::process::id()));
    std::fs::copy(src_bin, &tmp_path)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = std::fs::set_permissions(&tmp_path, std::fs::Permissions::from_mode(0o755));
    }
    if let Err(err) = std::fs::rename(&tmp_path, dst_bin) {
        let _ = std::fs::remove_file(dst_bin);
        if std::fs::rename(&tmp_path, dst_bin).is_err() {
            let _ = std::fs::remove_file(&tmp_path);
            return Err(err.into());
        }
    }
    Ok(())
}

enum ServerFetch {
    UpToDate(String),
    Downloaded(String),
}

fn normalize_server_base_url(raw: &str) -> Option<String> {
    let raw = raw.trim();
    if raw.is_empty() {
        return None;
    }
    let parsed = url::Url::parse(raw).ok()?;
    let scheme = parsed.scheme();
    if scheme != "http" && scheme != "https" {
        return None;
    }
    let host = parsed.host_str()?;
    let mut base = format!("{scheme}://{host}");
    if let Some(port) = parsed.port() {
        base.push_str(&format!(":{port}"));
    }
    Some(base)
}

fn download_single_url(target: &str, out_path: &Path) -> Result<()> {
    let mut file =
        File::create(out_path).with_context(|| format!("create {}", out_path.display()))?;
    let mut download = Download::from_url(target);
    download.timeout(Duration::from_secs(180));
    let _ = download.request_header("User-Agent", "rdev-auto-updater");
    download
        .download_to(&mut file)
        .map_err(|err| anyhow!("{err}"))
}

fn fetch_from_server(
    base_url: &str,
    asset_name: &str,
    current: &str,
    requested_target: &str,
    allow_same_version: bool,
    archive_path: &Path,
    sig_path: &Path,
) -> Result<ServerFetch> {
    let mut tag = requested_target.trim().to_string();
    if tag.is_empty() || tag == "latest" {
        let mut latest_url = url::Url::parse(&format!("{base_url}/api/release/latest"))?;
        latest_url
            .query_pairs_mut()
            .append_pair("asset", asset_name);
        let mut buf = Vec::new();
        let mut download = Download::from_url(latest_url.as_str());
        download.timeout(Duration::from_secs(30));
        let _ = download.request_header("User-Agent", "rdev-auto-updater");
        download
            .download_to(&mut buf)
            .map_err(|err| anyhow!("server release lookup failed: {err}"))?;
        let json: serde_json::Value =
            serde_json::from_slice(&buf).context("decode server release tag")?;
        tag = json
            .get("tag")
            .and_then(|v| v.as_str())
            .unwrap_or("")
            .trim()
            .to_string();
    }
    let latest = normalize_version(&tag);
    if latest.is_empty() || latest == "dev" {
        return Err(anyhow!("invalid target release tag {tag:?}"));
    }
    let formatted_tag = if tag.starts_with('v') {
        tag
    } else {
        format!("v{latest}")
    };
    if !allow_same_version && !newer_version(&latest, current) {
        return Ok(ServerFetch::UpToDate(formatted_tag));
    }

    let mut asset_url = url::Url::parse(&format!("{base_url}/download-release-proxy"))?;
    asset_url
        .query_pairs_mut()
        .append_pair("asset", asset_name)
        .append_pair("tag", &formatted_tag);
    download_single_url(asset_url.as_str(), archive_path)
        .with_context(|| format!("download {asset_name} via server proxy"))?;

    let mut sig_url = url::Url::parse(&format!("{base_url}/download-release-proxy"))?;
    sig_url
        .query_pairs_mut()
        .append_pair("asset", &format!("{asset_name}.sig"))
        .append_pair("tag", &formatted_tag);
    download_single_url(sig_url.as_str(), sig_path)
        .with_context(|| format!("download {asset_name}.sig via server proxy"))?;

    Ok(ServerFetch::Downloaded(formatted_tag))
}

fn fetch_from_github(
    asset_name: &str,
    current: &str,
    allow_same_version: bool,
    archive_path: &Path,
    sig_path: &Path,
) -> Result<ServerFetch> {
    let updater = github::Update::configure()
        .repo_owner(REPO_OWNER)
        .repo_name(REPO_NAME)
        .current_version(current)
        .bin_name(binary_name())
        .show_output(false)
        .build()
        .context("build GitHub updater")?;

    let release = updater
        .get_latest_release()
        .context("fetch latest GitHub release")?;
    let Some(release) = release.latest() else {
        return Ok(ServerFetch::UpToDate(format!("v{current}")));
    };

    let latest = normalize_version(release.version());
    let formatted_tag = format!("v{latest}");
    if latest.is_empty() || (!allow_same_version && !newer_version(&latest, current)) {
        return Ok(ServerFetch::UpToDate(formatted_tag));
    }

    let asset = release
        .assets()
        .iter()
        .find(|asset| asset.name() == asset_name)
        .ok_or_else(|| {
            anyhow!(
                "release v{} asset {asset_name} not found",
                release.version()
            )
        })?;

    let download_url = github_download_url(release.version(), asset.name());
    download_with_proxies(&download_url, archive_path)
        .with_context(|| format!("download release asset {}", asset.name()))?;

    let sig_url = format!("{download_url}.sig");
    download_with_proxies(&sig_url, sig_path)
        .with_context(|| format!("download release signature {}.sig", asset.name()))?;

    Ok(ServerFetch::Downloaded(formatted_tag))
}

fn download_with_proxies(target: &str, archive_path: &Path) -> Result<()> {
    let mut last_err = None;
    for prefix in proxy_prefixes() {
        let url = proxied_url(&prefix, target);
        let mut file = File::create(archive_path)
            .with_context(|| format!("create {}", archive_path.display()))?;
        let mut download = Download::from_url(&url);
        download.timeout(Duration::from_secs(180));
        let _ = download.request_header("User-Agent", "rdev-auto-updater");
        let _ = download.request_header("Accept", "application/octet-stream");
        if let Err(err) = download.download_to(&mut file) {
            last_err = Some(err);
            continue;
        }
        return Ok(());
    }
    Err(anyhow!(
        "{}",
        last_err
            .map(|err| err.to_string())
            .unwrap_or_else(|| "all update URLs failed".to_string())
    ))
}

/// verify_asset_signature rejects any asset whose bytes do not match the
/// detached base64 ed25519 signature produced by scripts/sign in release CI.
fn verify_asset_signature(data: &[u8], sig_b64: &str) -> Result<()> {
    let sig_bytes = BASE64
        .decode(sig_b64.trim())
        .context("decode release asset signature")?;
    let sig_bytes: [u8; 64] = sig_bytes
        .try_into()
        .map_err(|_| anyhow!("release asset signature must be 64 bytes"))?;
    let signature = Signature::from_bytes(&sig_bytes);
    let key_bytes = BASE64
        .decode(UPDATE_PUBLIC_KEY_B64)
        .context("decode embedded update public key")?;
    let key_bytes: [u8; 32] = key_bytes
        .try_into()
        .map_err(|_| anyhow!("embedded update public key must be 32 bytes"))?;
    let key = VerifyingKey::from_bytes(&key_bytes)
        .map_err(|err| anyhow!("invalid update public key: {err}"))?;
    key.verify(data, &signature)
        .map_err(|err| anyhow!("ed25519 signature mismatch: {err}"))
}

/// valid_proxy_prefix reports whether a proxy prefix uses an acceptable
/// scheme: https, or http only when targeting loopback (for local testing).
fn valid_proxy_prefix(prefix: &str) -> bool {
    if prefix.is_empty() {
        return true;
    }
    let Ok(url) = url::Url::parse(prefix) else {
        return false;
    };
    match url.scheme() {
        "https" => true,
        "http" => match url.host_str() {
            Some("localhost") => true,
            // url::Url keeps IPv6 brackets in host_str (e.g. "[::1]").
            Some(host) => host
                .trim_start_matches('[')
                .trim_end_matches(']')
                .parse::<std::net::IpAddr>()
                .map(|ip| ip.is_loopback())
                .unwrap_or(false),
            None => false,
        },
        _ => false,
    }
}

fn binary_name() -> &'static str {
    if cfg!(windows) {
        "rdev-client-rs.exe"
    } else {
        "rdev-client-rs"
    }
}

fn package_dir_name(asset_name: &str) -> &str {
    asset_name
        .strip_suffix(".tar.gz")
        .or_else(|| asset_name.strip_suffix(".zip"))
        .unwrap_or(asset_name)
}

fn github_download_url(version: &str, asset_name: &str) -> String {
    format!(
        "https://github.com/{REPO_OWNER}/{REPO_NAME}/releases/download/v{}/{}",
        normalize_version(version),
        asset_name
    )
}

struct TargetAssetSpec {
    asset_name: String,
    is_archive: bool,
    flavor_switch: bool,
    target_flavor: &'static str,
}

fn normalize_flavor(raw: &str) -> Result<&'static str> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "" => Ok(""),
        "go" | "client" => Ok("go"),
        "rust" | "rs" => Ok("rust"),
        "nx" | "native" | "tailremote" => Ok("nx"),
        other => Err(anyhow!("unsupported client flavor {other:?}")),
    }
}

fn canonical_arch() -> &'static str {
    match env::consts::ARCH {
        "x86_64" => "amd64",
        "aarch64" => "arm64",
        "arm" => "armv7",
        "x86" => "386",
        other => other,
    }
}

#[cfg(target_os = "linux")]
#[derive(Debug, Clone, Copy, Default)]
struct LinuxLibcInfo {
    is_musl: bool,
    major: u32,
    minor: u32,
    known: bool,
}

#[cfg(target_os = "linux")]
fn parse_glibc_version(s: &str) -> Option<(u32, u32)> {
    for token in s.split_whitespace().rev() {
        let mut parts = token.split('.');
        if let (Some(a), Some(b)) = (parts.next(), parts.next()) {
            if let (Ok(maj), Ok(min)) = (a.parse::<u32>(), b.parse::<u32>()) {
                if maj > 0 {
                    return Some((maj, min));
                }
            }
        }
    }
    None
}

#[cfg(target_os = "linux")]
fn detect_linux_libc() -> LinuxLibcInfo {
    if let Ok(os_release) = std::fs::read_to_string("/etc/os-release") {
        for line in os_release.lines() {
            let trimmed = line.trim();
            if trimmed == "ID=arch" || trimmed == "ID=\"arch\"" {
                return LinuxLibcInfo {
                    is_musl: false,
                    major: 2,
                    minor: 41,
                    known: true,
                };
            }
            if trimmed == "ID=alpine"
                || trimmed == "ID=\"alpine\""
                || trimmed == "ID=openwrt"
                || trimmed == "ID=\"openwrt\""
            {
                return LinuxLibcInfo {
                    is_musl: true,
                    major: 0,
                    minor: 0,
                    known: true,
                };
            }
        }
    }
    if let Ok(out) = std::process::Command::new("getconf")
        .arg("GNU_LIBC_VERSION")
        .output()
    {
        if out.status.success() {
            let text = String::from_utf8_lossy(&out.stdout);
            if let Some((major, minor)) = parse_glibc_version(&text) {
                return LinuxLibcInfo {
                    is_musl: false,
                    major,
                    minor,
                    known: true,
                };
            }
        }
    }
    if let Ok(out) = std::process::Command::new("ldd").arg("--version").output() {
        let combined = format!(
            "{}\n{}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        if combined.to_ascii_lowercase().contains("musl") {
            return LinuxLibcInfo {
                is_musl: true,
                major: 0,
                minor: 0,
                known: true,
            };
        }
        if let Some(first) = combined.lines().next() {
            if let Some((major, minor)) = parse_glibc_version(first) {
                return LinuxLibcInfo {
                    is_musl: false,
                    major,
                    minor,
                    known: true,
                };
            }
        }
    }
    LinuxLibcInfo::default()
}

#[cfg(target_os = "linux")]
fn linux_rs_asset_suffixes(arch: &str, libc: LinuxLibcInfo) -> Vec<&'static str> {
    if !libc.known {
        return if arch == "amd64" {
            vec!["-debian11", "-centos8", "-centos7", "-headless"]
        } else {
            vec!["-debian11", "-centos8", "-headless"]
        };
    }
    if libc.major < 2 || (libc.major == 2 && libc.minor < 28) {
        return if arch == "amd64" {
            vec!["-centos7", "-headless"]
        } else {
            vec!["-centos8", "-headless"]
        };
    }
    if libc.major == 2 && libc.minor < 31 {
        return if arch == "amd64" {
            vec!["-centos8", "-centos7", "-headless"]
        } else {
            vec!["-centos8", "-headless"]
        };
    }
    if libc.major == 2 && libc.minor < 36 {
        return if arch == "amd64" {
            vec!["-debian11", "-centos8", "-centos7", "-headless"]
        } else {
            vec!["-debian11", "-centos8", "-headless"]
        };
    }
    if libc.major == 2 && libc.minor < 41 {
        return if arch == "amd64" {
            vec![
                "-debian12",
                "-debian11",
                "-centos8",
                "-centos7",
                "-headless",
            ]
        } else {
            vec!["-debian12", "-debian11", "-centos8", "-headless"]
        };
    }
    if arch == "amd64" {
        vec![
            "",
            "-debian12",
            "-debian11",
            "-centos8",
            "-centos7",
            "-headless",
        ]
    } else {
        vec!["", "-debian12", "-debian11", "-centos8", "-headless"]
    }
}

#[cfg(all(target_os = "linux", test))]
fn linux_rs_asset_suffix(arch: &str, libc: LinuxLibcInfo) -> &'static str {
    linux_rs_asset_suffixes(arch, libc)[0]
}

fn go_release_asset_name(os: &str, arch: &str) -> Result<String> {
    let goos = if os == "macos" { "darwin" } else { os };
    let ext = if goos == "windows" { ".exe" } else { "" };
    match (goos, arch) {
        ("linux", "amd64" | "arm64")
        | ("darwin", "amd64" | "arm64")
        | ("windows", "amd64" | "arm64" | "386") => Ok(format!("rdev-client-{goos}-{arch}{ext}")),
        _ => Err(anyhow!("Go client is not published for {goos}/{arch}")),
    }
}

fn nx_release_asset_name(os: &str, arch: &str) -> Result<String> {
    let goos = if os == "macos" { "darwin" } else { os };
    match (goos, arch) {
        ("linux", "amd64") => {
            #[cfg(target_os = "linux")]
            {
                let libc = detect_linux_libc();
                if libc.is_musl {
                    return Err(anyhow!(
                        "NX client requires glibc >= 2.31 and is unsupported on musl Linux"
                    ));
                }
                if libc.known && (libc.major < 2 || (libc.major == 2 && libc.minor < 31)) {
                    return Err(anyhow!(
                        "NX client requires glibc >= 2.31 (detected {}.{})",
                        libc.major,
                        libc.minor
                    ));
                }
            }
            Ok("rdev-native-linux-amd64".to_string())
        }
        ("darwin", "arm64") => Ok("rdev-native-darwin-arm64".to_string()),
        ("windows", "amd64") => Ok("rdev-native-windows-amd64.exe".to_string()),
        _ => Err(anyhow!("NX client is not published for {goos}/{arch}")),
    }
}

fn check_nx_prerequisites(os: &str) -> Result<()> {
    if os == "linux" {
        return Ok(());
    }
    let has_env_key = env::var("NX_LOCAL_KEY")
        .ok()
        .filter(|v| !v.trim().is_empty())
        .is_some()
        || env::var("TAILREMOTE_LOCAL_KEY")
            .ok()
            .filter(|v| !v.trim().is_empty())
            .is_some();
    if has_env_key {
        return Ok(());
    }
    if os == "macos" {
        if let Ok(home) = env::var("HOME") {
            let key_path = PathBuf::from(home)
                .join("Library")
                .join("Application Support")
                .join("TailRemote")
                .join("local.key");
            if let Ok(content) = std::fs::read_to_string(key_path) {
                if !content.trim().is_empty() {
                    return Ok(());
                }
            }
        }
        return Err(anyhow!(
            "switching to NX on macOS requires TailRemote/local.key or NX_LOCAL_KEY to be configured first"
        ));
    }
    if os == "windows" {
        return Err(anyhow!(
            "switching to NX on Windows requires NX_LOCAL_KEY (and rdev-client-nx-host.exe) to be configured first"
        ));
    }
    Ok(())
}

fn resolve_target_assets(requested_flavor: &str) -> Result<Vec<TargetAssetSpec>> {
    let flavor = normalize_flavor(requested_flavor)?;
    match flavor {
        "" | "rust" => {
            let assets = release_asset_candidates();
            if assets.is_empty() {
                return Err(anyhow!(
                    "auto-update is not supported for {}/{}",
                    env::consts::OS,
                    env::consts::ARCH
                ));
            }
            Ok(assets
                .into_iter()
                .map(|asset_name| TargetAssetSpec {
                    asset_name,
                    is_archive: true,
                    flavor_switch: false,
                    target_flavor: "rust",
                })
                .collect())
        }
        "go" => {
            let asset_name = go_release_asset_name(env::consts::OS, canonical_arch())?;
            Ok(vec![TargetAssetSpec {
                asset_name,
                is_archive: false,
                flavor_switch: true,
                target_flavor: "go",
            }])
        }
        "nx" => {
            let asset_name = nx_release_asset_name(env::consts::OS, canonical_arch())?;
            check_nx_prerequisites(env::consts::OS)?;
            Ok(vec![TargetAssetSpec {
                asset_name,
                is_archive: false,
                flavor_switch: true,
                target_flavor: "nx",
            }])
        }
        other => Err(anyhow!("unsupported client flavor {other:?}")),
    }
}

fn release_asset_candidates() -> Vec<String> {
    let arch = match env::consts::ARCH {
        "x86_64" => "amd64",
        "aarch64" => "arm64",
        "arm" => "armv7",
        "x86" => "x86",
        other => other,
    };
    match env::consts::OS {
        "windows" => {
            #[cfg(windows)]
            if crate::winpty::is_legacy_windows() {
                return vec!["rdev-client-rs-windows-win7-amd64.zip".to_string()];
            }
            vec![format!("rdev-client-rs-windows-{arch}.zip")]
        }
        "linux" => {
            #[cfg(target_os = "linux")]
            {
                linux_rs_asset_suffixes(arch, detect_linux_libc())
                    .into_iter()
                    .map(|suffix| format!("rdev-client-rs-linux-{arch}{suffix}.tar.gz"))
                    .collect()
            }
            #[cfg(not(target_os = "linux"))]
            {
                vec![format!("rdev-client-rs-linux-{arch}.tar.gz")]
            }
        }
        "macos" | "android" => vec![format!(
            "rdev-client-rs-{}-{arch}.tar.gz",
            if env::consts::OS == "macos" {
                "darwin"
            } else {
                env::consts::OS
            }
        )],
        _ => Vec::new(),
    }
}

fn release_asset_name() -> Option<String> {
    release_asset_candidates().into_iter().next()
}

fn normalize_version(version: &str) -> String {
    let version = version.trim();
    let version = version.rsplit('/').next().unwrap_or(version);
    let mut version = version.trim_start_matches('v');
    if let Some(idx) = version.find(['-', '+']) {
        version = &version[..idx];
    }
    if version.is_empty() || !version.as_bytes()[0].is_ascii_digit() {
        return "dev".to_string();
    }
    version.to_string()
}

fn newer_version(latest: &str, current: &str) -> bool {
    let latest = version_parts(latest);
    let current = version_parts(current);
    latest > current
}

fn version_parts(version: &str) -> [u64; 3] {
    let mut out = [0; 3];
    for (idx, part) in version.split('.').take(3).enumerate() {
        out[idx] = part.parse::<u64>().unwrap_or(0);
    }
    out
}

fn proxy_prefixes() -> Vec<String> {
    let mut prefixes = Vec::new();
    if let Ok(env) = env::var("RDEV_UPDATE_PROXY") {
        prefixes.extend(
            env.split(',')
                .map(str::trim)
                .filter(|prefix| !prefix.is_empty())
                .map(ToOwned::to_owned),
        );
    }
    prefixes.extend(
        DEFAULT_PROXY_PREFIXES
            .iter()
            .map(|prefix| (*prefix).to_string()),
    );

    let mut out = Vec::with_capacity(prefixes.len());
    for prefix in prefixes {
        // Security: only https proxy prefixes are allowed (loopback http is
        // kept for tests); a plaintext proxy could otherwise serve tampered
        // assets/signatures and defeat the download path before verification.
        if !valid_proxy_prefix(&prefix) {
            warn!("ignoring insecure auto-update proxy prefix (https required): {prefix}");
            continue;
        }
        if !out.contains(&prefix) {
            out.push(prefix);
        }
    }
    out
}

fn proxied_url(prefix: &str, target: &str) -> String {
    if prefix.is_empty() {
        return target.to_string();
    }
    if prefix.contains("${url}") {
        return prefix.replace("${url}", target);
    }
    format!("{}/{}", prefix.trim_end_matches('/'), target)
}

#[derive(Debug)]
struct FailureLog {
    last_err: String,
    suppressed: usize,
    last_logged_at: Instant,
}

impl Default for FailureLog {
    fn default() -> Self {
        Self {
            last_err: String::new(),
            suppressed: 0,
            last_logged_at: Instant::now() - Duration::from_secs(15 * 60),
        }
    }
}

impl FailureLog {
    fn record(&mut self, err: &anyhow::Error) {
        let message = err.to_string();
        if message != self.last_err {
            if !self.last_err.is_empty() && self.suppressed > 0 {
                warn!(
                    "auto-update check changed after suppressing {} repeated failures",
                    self.suppressed
                );
            }
            self.last_err = message;
            self.suppressed = 0;
            self.last_logged_at = Instant::now();
            warn!("auto-update check failed: {err:#}");
            return;
        }

        self.suppressed += 1;
        if self.last_logged_at.elapsed() >= Duration::from_secs(15 * 60) {
            warn!(
                "auto-update check still failing; suppressed {} repeated failures: {err:#}",
                self.suppressed
            );
            self.suppressed = 0;
            self.last_logged_at = Instant::now();
        }
    }

    fn recovered(&mut self) {
        if self.last_err.is_empty() {
            return;
        }
        if self.suppressed > 0 {
            info!(
                "auto-update check recovered; suppressed {} repeated failures",
                self.suppressed
            );
        }
        self.last_err.clear();
        self.suppressed = 0;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn normalizes_versions() {
        assert_eq!(normalize_version("v0.2.98"), "0.2.98");
        assert_eq!(normalize_version("0.2.98-dirty"), "0.2.98");
        assert_eq!(normalize_version("main"), "dev");
    }

    #[test]
    fn compares_versions() {
        assert!(newer_version("0.2.99", "0.2.98"));
        assert!(newer_version("0.3.0", "0.2.99"));
        assert!(!newer_version("0.2.98", "0.2.98"));
        assert!(!newer_version("0.2.97", "0.2.98"));
    }

    #[test]
    fn strips_package_suffixes() {
        assert_eq!(
            package_dir_name("rdev-client-rs-linux-amd64.tar.gz"),
            "rdev-client-rs-linux-amd64"
        );
        assert_eq!(
            package_dir_name("rdev-client-rs-windows-amd64.zip"),
            "rdev-client-rs-windows-amd64"
        );
    }

    #[test]
    fn builds_proxy_urls() {
        let target = "https://github.com/icepie/rdev/releases/download/v0.2.98/a.zip";
        assert_eq!(proxied_url("", target), target);
        assert_eq!(
            proxied_url("https://gh-proxy.com/", target),
            format!("https://gh-proxy.com/{target}")
        );
        assert_eq!(
            proxied_url("http://proxy/?url=${url}", target),
            format!("http://proxy/?url={target}")
        );
    }

    #[test]
    fn builds_github_download_url() {
        assert_eq!(
            github_download_url("v0.2.98", "rdev-client-rs-linux-amd64.tar.gz"),
            "https://github.com/icepie/rdev/releases/download/v0.2.98/rdev-client-rs-linux-amd64.tar.gz"
        );
    }

    // Test-only key pair; the secret below is a fixed test vector, not the
    // production signing key.
    fn sign_test_payload(data: &[u8]) -> (VerifyingKey, String) {
        use ed25519_dalek::{Signer, SigningKey};
        let secret = [7u8; 32];
        let signing = SigningKey::from_bytes(&secret);
        let signature = signing.sign(data);
        (signing.verifying_key(), BASE64.encode(signature.to_bytes()))
    }

    fn verify_with_key(key: &VerifyingKey, data: &[u8], sig_b64: &str) -> Result<()> {
        let sig_bytes = BASE64.decode(sig_b64.trim()).context("decode sig")?;
        let sig_bytes: [u8; 64] = sig_bytes.try_into().map_err(|_| anyhow!("bad sig len"))?;
        key.verify(data, &Signature::from_bytes(&sig_bytes))
            .map_err(|err| anyhow!("mismatch: {err}"))
    }

    #[test]
    fn verifies_asset_signature() {
        let payload = b"release archive bytes";
        let (key, sig_b64) = sign_test_payload(payload);
        assert!(verify_with_key(&key, payload, &sig_b64).is_ok());

        let mut tampered = payload.to_vec();
        tampered[0] ^= 0xff;
        assert!(verify_with_key(&key, &tampered, &sig_b64).is_err());

        let (_, wrong_sig) = sign_test_payload(b"different payload");
        assert!(verify_with_key(&key, payload, &wrong_sig).is_err());

        assert!(verify_asset_signature(payload, "not-base64!!").is_err());
        assert!(verify_asset_signature(payload, &BASE64.encode([0u8; 10])).is_err());
    }

    #[test]
    fn validates_proxy_prefixes() {
        assert!(valid_proxy_prefix(""));
        assert!(valid_proxy_prefix("https://gh-proxy.com/"));
        assert!(valid_proxy_prefix("https://proxy.example/?url=${url}"));
        assert!(valid_proxy_prefix("http://127.0.0.1:8080/"));
        assert!(valid_proxy_prefix("http://localhost:8080/"));
        assert!(valid_proxy_prefix("http://[::1]:8080/"));
        assert!(!valid_proxy_prefix("http://evil.example/"));
        assert!(!valid_proxy_prefix("http://proxy/?url=${url}"));
        assert!(!valid_proxy_prefix("http://192.168.1.1/"));
        assert!(!valid_proxy_prefix("ftp://proxy.example/"));
        assert!(!valid_proxy_prefix("gh-proxy.com/"));
    }

    #[test]
    fn cleans_deleted_and_old_self_executable_paths() {
        assert_eq!(
            clean_self_executable_path(PathBuf::from(
                "/var/tmp/rdev-run.abc/.rdev-client-rs.old (deleted)"
            )),
            PathBuf::from("/var/tmp/rdev-run.abc/rdev-client-rs")
        );
        assert_eq!(
            clean_self_executable_path(PathBuf::from(
                "/var/tmp/rdev-run.abc/..rdev-client-rs.old.old"
            )),
            PathBuf::from("/var/tmp/rdev-run.abc/rdev-client-rs")
        );
        assert_eq!(
            clean_self_executable_path(PathBuf::from("/usr/local/bin/rdev-client-rs (deleted)")),
            PathBuf::from("/usr/local/bin/rdev-client-rs")
        );
    }

    #[test]
    fn server_only_uses_server_and_never_falls_back_to_github() {
        use std::io::{Read, Write};
        use std::net::TcpListener;

        let listener = TcpListener::bind("127.0.0.1:0").expect("bind mock server");
        let addr = listener.local_addr().expect("mock addr");
        let handle = thread::spawn(move || {
            if let Ok((mut stream, _)) = listener.accept() {
                let mut buf = [0u8; 1024];
                let _ = stream.read(&mut buf);
                let body = r#"{"tag":"v0.2.100"}"#;
                let resp = format!(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                    body.len(),
                    body
                );
                let _ = stream.write_all(resp.as_bytes());
            }
        });

        let base = format!("http://{addr}");
        let res = check_and_apply_with_options("0.2.100", "", &base, true)
            .expect("server_only up_to_date check");
        assert_eq!(res.status, "up_to_date");
        assert_eq!(res.target_version, "v0.2.100");
        assert!(!res.updated);
        let _ = handle.join();

        let err = check_and_apply_with_options("0.2.100", "", "", true)
            .expect_err("empty server url with server_only must fail");
        assert!(err.to_string().contains("server-hosted updates enabled"));
    }

    #[test]
    fn normalizes_flavors_and_resolves_cross_flavor_assets() {
        assert_eq!(normalize_flavor("").unwrap(), "");
        assert_eq!(normalize_flavor("go").unwrap(), "go");
        assert_eq!(normalize_flavor("RS").unwrap(), "rust");
        assert_eq!(normalize_flavor("native").unwrap(), "nx");
        assert!(normalize_flavor("invalid").is_err());

        assert_eq!(
            go_release_asset_name("linux", "amd64").unwrap(),
            "rdev-client-linux-amd64"
        );
        assert_eq!(
            go_release_asset_name("macos", "arm64").unwrap(),
            "rdev-client-darwin-arm64"
        );
        assert_eq!(
            go_release_asset_name("windows", "amd64").unwrap(),
            "rdev-client-windows-amd64.exe"
        );
        assert_eq!(
            nx_release_asset_name("macos", "arm64").unwrap(),
            "rdev-native-darwin-arm64"
        );
        assert_eq!(
            nx_release_asset_name("windows", "amd64").unwrap(),
            "rdev-native-windows-amd64.exe"
        );
        assert!(nx_release_asset_name("macos", "amd64").is_err());
        assert!(nx_release_asset_name("linux", "arm64").is_err());

        #[cfg(target_os = "linux")]
        {
            assert_eq!(
                linux_rs_asset_suffix(
                    "amd64",
                    LinuxLibcInfo {
                        is_musl: false,
                        major: 2,
                        minor: 17,
                        known: true
                    }
                ),
                "-centos7"
            );
            assert_eq!(
                linux_rs_asset_suffix(
                    "amd64",
                    LinuxLibcInfo {
                        is_musl: false,
                        major: 2,
                        minor: 36,
                        known: true
                    }
                ),
                "-debian12"
            );
            assert_eq!(
                linux_rs_asset_suffix(
                    "amd64",
                    LinuxLibcInfo {
                        is_musl: false,
                        major: 2,
                        minor: 41,
                        known: true
                    }
                ),
                ""
            );
            assert_eq!(
                linux_rs_asset_suffixes(
                    "amd64",
                    LinuxLibcInfo {
                        is_musl: false,
                        major: 2,
                        minor: 36,
                        known: true
                    }
                ),
                vec![
                    "-debian12",
                    "-debian11",
                    "-centos8",
                    "-centos7",
                    "-headless"
                ]
            );
        }
    }

    #[test]
    fn detects_temp_runner_paths_and_copies_siblings() {
        assert!(is_temp_runner_path(Path::new(
            "/tmp/rdev-run.abc/rdev-client"
        )));
        assert!(is_temp_runner_path(Path::new(
            "/tmp/rdev-run-123/rdev-client.exe"
        )));
        assert!(!is_temp_runner_path(Path::new(
            "/usr/local/bin/rdev-client"
        )));

        let src = TempDir::new().unwrap();
        let dst = TempDir::new().unwrap();
        std::fs::write(src.path().join(binary_name()), b"bin").unwrap();
        std::fs::write(src.path().join("VERSION.txt"), b"v0.2.205").unwrap();
        std::fs::create_dir_all(src.path().join("Frameworks")).unwrap();
        std::fs::write(src.path().join("Frameworks/libfoo.dylib"), b"dylib").unwrap();

        copy_sibling_runtime_files(src.path(), dst.path(), binary_name()).unwrap();
        assert!(!dst.path().join(binary_name()).exists());
        assert!(!dst.path().join("VERSION.txt").exists());
        assert_eq!(
            std::fs::read(dst.path().join("Frameworks/libfoo.dylib")).unwrap(),
            b"dylib"
        );
    }

    #[cfg(unix)]
    #[test]
    fn preflight_rejects_broken_binary_and_accepts_working_binary() {
        use std::os::unix::fs::PermissionsExt;

        let dir = TempDir::new().unwrap();
        let bad = dir.path().join("bad-bin");
        std::fs::write(
            &bad,
            b"#!/bin/sh\necho 'missing libX11.so.6' >&2\nexit 127\n",
        )
        .unwrap();
        std::fs::set_permissions(&bad, std::fs::Permissions::from_mode(0o755)).unwrap();
        let err = preflight_candidate(&bad).unwrap_err();
        assert!(err.to_string().contains("libX11.so.6"));

        let good = dir.path().join("good-bin");
        std::fs::write(&good, b"#!/bin/sh\necho 'v0.2.205'\nexit 0\n").unwrap();
        std::fs::set_permissions(&good, std::fs::Permissions::from_mode(0o755)).unwrap();
        preflight_candidate(&good).unwrap();
    }
}
