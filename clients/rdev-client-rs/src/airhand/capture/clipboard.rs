use std::time::Duration;

#[cfg(target_os = "linux")]
use super::linux_x11;

pub(crate) async fn read_host_clipboard() -> Result<String, String> {
    #[cfg(target_os = "macos")]
    {
        let out = tokio::process::Command::new("pbpaste")
            .output()
            .await
            .map_err(|e| e.to_string())?;
        return Ok(String::from_utf8_lossy(&out.stdout).to_string());
    }
    #[cfg(target_os = "windows")]
    {
        let out = tokio::process::Command::new("powershell")
            .args(["-NoProfile", "-Command", "Get-Clipboard -Raw"])
            .output()
            .await
            .map_err(|e| e.to_string())?;
        return Ok(String::from_utf8_lossy(&out.stdout)
            .trim_end_matches("\r\n")
            .to_string());
    }
    #[cfg(target_os = "linux")]
    {
        let (display, xauth) = linux_x11::detect_display_env();
        for (prog, args) in [
            ("xclip", &["-o", "-selection", "clipboard"][..]),
            ("xsel", &["--clipboard", "--output"][..]),
            ("wl-paste", &["--no-newline"][..]),
        ] {
            let mut cmd = tokio::process::Command::new(prog);
            cmd.args(args);
            if let Some(ref d) = display {
                cmd.env("DISPLAY", d);
            }
            if let Some(ref x) = xauth {
                cmd.env("XAUTHORITY", x);
            }
            if let Ok(Ok(o)) = tokio::time::timeout(Duration::from_secs(3), cmd.output()).await {
                if o.status.success() {
                    return Ok(String::from_utf8_lossy(&o.stdout).to_string());
                }
            }
        }
        Err("未找到可用的剪贴板工具（xclip/xsel/wl-paste）".into())
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", target_os = "windows")))]
    Err("当前系统暂不支持剪贴板同步".into())
}

pub(crate) async fn write_host_clipboard(text: &str) -> Result<(), String> {
    use tokio::io::AsyncWriteExt;
    #[cfg(target_os = "macos")]
    let candidates: &[(&str, &[&str])] = &[("pbcopy", &[])];
    #[cfg(target_os = "windows")]
    let candidates: &[(&str, &[&str])] = &[(
        "powershell",
        &[
            "-NoProfile",
            "-Command",
            "Set-Clipboard -Value ([Console]::In.ReadToEnd())",
        ],
    )];
    #[cfg(target_os = "linux")]
    let candidates: &[(&str, &[&str])] = &[
        ("xclip", &["-i", "-selection", "clipboard"]),
        ("xsel", &["--clipboard", "--input"]),
        ("wl-copy", &[]),
    ];
    #[cfg(not(any(target_os = "linux", target_os = "macos", target_os = "windows")))]
    let candidates: &[(&str, &[&str])] = &[];

    for (prog, args) in candidates {
        let mut cmd = tokio::process::Command::new(prog);
        cmd.args(*args).stdin(std::process::Stdio::piped());
        #[cfg(target_os = "linux")]
        {
            let (display, xauth) = linux_x11::detect_display_env();
            if let Some(ref d) = display {
                cmd.env("DISPLAY", d);
            }
            if let Some(ref x) = xauth {
                cmd.env("XAUTHORITY", x);
            }
        }
        if let Ok(mut child) = cmd.spawn() {
            if let Some(mut stdin) = child.stdin.take() {
                let _ = stdin.write_all(text.as_bytes()).await;
                let _ = stdin.shutdown().await;
            }
            if let Ok(Ok(status)) = tokio::time::timeout(Duration::from_secs(3), child.wait()).await
            {
                if status.success() {
                    return Ok(());
                }
            }
        }
    }
    Err("未找到可用的剪贴板工具（xclip/xsel/wl-paste）".into())
}
