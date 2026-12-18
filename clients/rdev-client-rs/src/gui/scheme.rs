use anyhow::{bail, Result};
use url::Url;

use super::normalize_server_list;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SchemeRequest {
    pub action: String,
    pub server_url: String,
    pub client_id: String,
    pub display_name: String,
    pub password: String,
    pub auto_connect: bool,
    pub raw: String,
}

pub fn parse_scheme_url(raw: &str) -> Result<SchemeRequest> {
    let trimmed = raw.trim();
    let parsed = Url::parse(trimmed)?;
    if !parsed.scheme().eq_ignore_ascii_case("rdev") {
        bail!("unsupported scheme {}", parsed.scheme());
    }
    if !parsed.username().is_empty() || parsed.password().is_some() {
        bail!("userinfo is not allowed in rdev:// URL");
    }
    let mut action = parsed.host_str().unwrap_or("").trim().to_ascii_lowercase();
    if action.is_empty() {
        action = parsed.path().trim_matches('/').to_ascii_lowercase();
    }
    if action.is_empty() {
        action = "open".to_string();
    }
    if action != "connect" && action != "open" {
        bail!("unsupported action {action}");
    }
    if action == "open" {
        return Ok(SchemeRequest {
            action,
            server_url: String::new(),
            client_id: String::new(),
            display_name: String::new(),
            password: String::new(),
            auto_connect: false,
            raw: trimmed.to_string(),
        });
    }

    let mut server = String::new();
    let mut client_id = String::new();
    let mut display_name = String::new();
    let mut password = String::new();
    let mut auto_connect = false;
    for (k, v) in parsed.query_pairs() {
        match k.as_ref() {
            "server" => server = v.trim().to_string(),
            "id" => client_id = sanitize_line(&v, 128),
            "name" => display_name = sanitize_line(&v, 128),
            "password" => password = sanitize_line(&v, 256),
            "auto" => {
                auto_connect = matches!(
                    v.trim().to_ascii_lowercase().as_str(),
                    "1" | "true" | "yes" | "on"
                )
            }
            _ => {}
        }
    }
    if server.is_empty() {
        bail!("missing server parameter");
    }
    validate_endpoints(&server)?;
    Ok(SchemeRequest {
        action,
        server_url: normalize_server_list(&server),
        client_id,
        display_name,
        password,
        auto_connect,
        raw: trimmed.to_string(),
    })
}

fn validate_endpoints(raw: &str) -> Result<()> {
    if raw.chars().any(|c| c.is_whitespace() || c.is_control()) {
        bail!("server parameter contains whitespace or control characters");
    }
    let parts: Vec<&str> = raw.split(',').collect();
    if parts.is_empty() || parts.len() > 8 {
        bail!("invalid endpoint count");
    }
    for part in parts {
        let p = part.trim();
        if p.is_empty() {
            bail!("empty endpoint in server list");
        }
        let candidate = if p.contains("://") {
            p.to_string()
        } else {
            format!("tcp://{p}")
        };
        let ep = Url::parse(&candidate)?;
        if ep.host_str().unwrap_or("").is_empty() {
            bail!("invalid endpoint {p}");
        }
        match ep.scheme().to_ascii_lowercase().as_str() {
            "tcp" | "kcp" | "udp" | "ws" | "wss" | "http" | "https" => {}
            other => bail!("disallowed endpoint scheme {other}"),
        }
    }
    Ok(())
}

fn sanitize_line(v: &str, max_len: usize) -> String {
    v.trim()
        .replace(['\r', '\n'], "")
        .chars()
        .take(max_len)
        .collect()
}

/// Register the current executable as the user's default `rdev://` URL handler.
pub fn register_rdev_scheme() -> Result<String> {
    #[cfg(target_os = "linux")]
    {
        register_linux()
    }
    #[cfg(target_os = "windows")]
    {
        register_windows()
    }
    #[cfg(target_os = "macos")]
    {
        bail!("macOS 需通过包含 Info.plist (CFBundleURLSchemes=rdev) 的 .app 软件包注册 rdev://")
    }
    #[cfg(not(any(target_os = "linux", target_os = "windows", target_os = "macos")))]
    {
        bail!("当前平台暂不支持自动注册 rdev:// 协议")
    }
}

#[cfg(target_os = "linux")]
fn register_linux() -> Result<String> {
    let exe = std::env::current_exe()?;
    let exe = std::fs::canonicalize(&exe).unwrap_or(exe);
    let data_home = std::env::var("XDG_DATA_HOME")
        .ok()
        .filter(|s| !s.trim().is_empty())
        .map(std::path::PathBuf::from)
        .or_else(|| {
            std::env::var("HOME")
                .ok()
                .map(|h| std::path::PathBuf::from(h).join(".local/share"))
        })
        .ok_or_else(|| anyhow::anyhow!("HOME not set"))?;
    let apps_dir = data_home.join("applications");
    std::fs::create_dir_all(&apps_dir)?;
    let desktop_name = "rdev-client-rs.url-handler.desktop";
    let desktop_path = apps_dir.join(desktop_name);
    let escaped_exe = exe.to_string_lossy().replace('"', "\\\"");
    let content = format!(
        "[Desktop Entry]\nType=Application\nName=RDev Client (Rust)\nExec=\"{escaped_exe}\" %u\nNoDisplay=true\nTerminal=false\nMimeType=x-scheme-handler/rdev;\n"
    );
    std::fs::write(&desktop_path, content)?;

    let _ = std::process::Command::new("xdg-mime")
        .args(["default", desktop_name, "x-scheme-handler/rdev"])
        .status();
    Ok(format!("已注册至 {}", desktop_path.display()))
}

#[cfg(target_os = "windows")]
fn register_windows() -> Result<String> {
    let exe = std::env::current_exe()?;
    let exe_str = exe.to_string_lossy().to_string();
    let cmd_val = format!("\"{exe_str}\" \"%1\"");
    let run_reg = |args: &[&str]| -> Result<()> {
        let status = std::process::Command::new("reg.exe").args(args).status()?;
        if !status.success() {
            bail!("reg.exe exited with {status}");
        }
        Ok(())
    };
    run_reg(&[
        "add",
        r"HKCU\Software\Classes\rdev",
        "/ve",
        "/d",
        "URL:RDev Client",
        "/f",
    ])?;
    run_reg(&[
        "add",
        r"HKCU\Software\Classes\rdev",
        "/v",
        "URL Protocol",
        "/d",
        "",
        "/f",
    ])?;
    run_reg(&[
        "add",
        r"HKCU\Software\Classes\rdev\shell\open\command",
        "/ve",
        "/d",
        &cmd_val,
        "/f",
    ])?;
    Ok("已注册至 HKCU\\Software\\Classes\\rdev".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_valid_connect_and_open_urls() {
        let req = parse_scheme_url(
            "rdev://connect?server=tcp%3A%2F%2F1.2.3.4%3A8081%2Cwss%3A%2F%2Frdev.example.com&id=dev1&name=Lab&password=pw&auto=1",
        )
        .unwrap();
        assert_eq!(req.action, "connect");
        assert_eq!(req.server_url, "tcp://1.2.3.4:8081,wss://rdev.example.com");
        assert_eq!(req.client_id, "dev1");
        assert_eq!(req.display_name, "Lab");
        assert_eq!(req.password, "pw");
        assert!(req.auto_connect);

        let open = parse_scheme_url("rdev://open").unwrap();
        assert_eq!(open.action, "open");
    }

    #[test]
    fn rejects_malicious_urls() {
        for bad in [
            "http://example.com",
            "rdev://user@connect?server=ws://1.2.3.4:8080",
            "rdev://exec?server=ws://1.2.3.4:8080",
            "rdev://connect",
            "rdev://connect?server=javascript://alert(1)",
            "rdev://connect?server=ws://1.2.3.4:8080%20--shell%20/bin/sh",
        ] {
            assert!(parse_scheme_url(bad).is_err(), "expected error for {bad}");
        }
    }
}
