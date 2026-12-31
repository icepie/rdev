pub(super) fn canonical_os() -> &'static str {
    match std::env::consts::OS {
        "macos" => "darwin",
        other => other,
    }
}

pub(super) fn canonical_arch() -> &'static str {
    match std::env::consts::ARCH {
        "x86_64" => "amd64",
        "aarch64" => "arm64",
        "x86" => "386",
        other => other,
    }
}

pub(super) fn should_skip_fs(fs_type: &str, mount: &str) -> bool {
    let fs = fs_type.trim().to_ascii_lowercase();
    if matches!(
        fs.as_str(),
        "tmpfs"
            | "devtmpfs"
            | "overlay"
            | "squashfs"
            | "proc"
            | "sysfs"
            | "cgroup"
            | "cgroup2"
            | "nsfs"
            | "autofs"
            | "devfs"
            | "devpts"
            | "iso9660"
            | "udf"
            | "vfat"
            | "fuse.lxcfs"
            | "fuse.portal"
    ) {
        return true;
    }
    if mount.is_empty() {
        return true;
    }
    if cfg!(target_os = "linux")
        && (mount.starts_with("/snap/")
            || mount.starts_with("/boot/efi")
            || mount.starts_with("/run/")
            || mount.starts_with("/var/lib/docker/")
            || mount.starts_with("/var/lib/containerd/"))
    {
        return true;
    }
    if cfg!(target_os = "macos")
        && mount.starts_with("/System/Volumes/")
        && mount != "/System/Volumes/Data"
    {
        return true;
    }
    false
}

pub(super) fn is_root_mount(mount: &str) -> bool {
    if cfg!(windows) {
        let up = mount.to_ascii_uppercase();
        up == "C:" || up == "C:\\"
    } else {
        mount == "/" || mount == "/System/Volumes/Data"
    }
}

pub(super) fn skip_nic(name: &str) -> bool {
    let lower = name.trim().to_ascii_lowercase();
    if lower.is_empty() || lower == "lo" || lower.starts_with("lo0") || lower.contains("loopback") {
        return true;
    }
    const PREFIXES: &[&str] = &[
        "veth",
        "docker",
        "br-",
        "virbr",
        "cni",
        "flannel",
        "cali",
        "kube",
        "podman",
        "wg",
        "tailscale",
        "utun",
        "awdl",
        "llw",
        "anpi",
        "ap1",
        "bridge",
        "gif",
        "stf",
        "vethernet",
    ];
    PREFIXES.iter().any(|p| lower.starts_with(p))
}

#[derive(Default)]
struct LinuxDistroProbe {
    kernel: String,
    os_release: String,
    issue: String,
    trim_version: String,
    has_trim_dir: bool,
    synology_ver: String,
    unraid_ver: String,
    has_pve: bool,
    etc_version: String,
    qnap_conf: String,
    armbian_release: String,
    openwrt_release: String,
}

fn read_small_text(path: &str) -> String {
    std::fs::read_to_string(path).unwrap_or_default()
}

pub(super) fn detect_linux_distro(kernel: &str) -> (String, String) {
    let mut os_release = read_small_text("/etc/os-release");
    if os_release.is_empty() {
        os_release = read_small_text("/usr/lib/os-release");
    }
    let mut trim_version = read_small_text("/etc/trim_version");
    if trim_version.is_empty() {
        trim_version = read_small_text("/usr/trim/etc/version");
    }
    let probe = LinuxDistroProbe {
        kernel: kernel.to_string(),
        os_release,
        issue: read_small_text("/etc/issue"),
        trim_version,
        has_trim_dir: std::path::Path::new("/usr/trim").exists(),
        synology_ver: read_small_text("/etc.defaults/VERSION"),
        unraid_ver: read_small_text("/etc/unraid-version"),
        has_pve: std::path::Path::new("/etc/pve").exists()
            || std::path::Path::new("/usr/bin/pveversion").exists(),
        etc_version: read_small_text("/etc/version"),
        qnap_conf: read_small_text("/etc/config/uLinux.conf"),
        armbian_release: read_small_text("/etc/armbian-release"),
        openwrt_release: read_small_text("/etc/openwrt_release"),
    };
    detect_linux_distro_from_probe(&probe)
}

fn detect_linux_distro_from_probe(p: &LinuxDistroProbe) -> (String, String) {
    let (base_name, base_id) = parse_os_release(&p.os_release);
    let lower_kernel = p.kernel.to_ascii_lowercase();

    // 1. fnOS (飞牛私有云)
    let has_fnos = p.has_trim_dir
        || lower_kernel.contains("-trim")
        || p.issue.to_ascii_lowercase().contains("fnos");
    let fnos_ver = parse_fnos_version(&p.issue, &p.trim_version);
    if !fnos_ver.is_empty() || has_fnos {
        let name = if fnos_ver.is_empty() {
            "fnOS".to_string()
        } else {
            format!("fnOS {fnos_ver}")
        };
        return (name, "fnos".to_string());
    }

    // 2. Synology DSM
    let syn_ver = parse_kv_field(&p.synology_ver, "productversion");
    if !syn_ver.is_empty() {
        return (format!("Synology DSM {syn_ver}"), "synology".to_string());
    }
    if format!("{base_id} {base_name}")
        .to_ascii_lowercase()
        .contains("synology")
    {
        let name = if base_name.is_empty() {
            "Synology DSM".to_string()
        } else {
            base_name
        };
        return (name, "synology".to_string());
    }

    // 3. Unraid
    let unraid_ver = parse_kv_field(&p.unraid_ver, "version");
    if !unraid_ver.is_empty() {
        return (format!("Unraid {unraid_ver}"), "unraid".to_string());
    }

    // 4. Proxmox VE
    if p.has_pve || lower_kernel.contains("-pve") {
        return ("Proxmox VE".to_string(), "proxmox".to_string());
    }

    // 5. TrueNAS
    if let Some(first) = first_non_empty_line(&p.etc_version) {
        if first.to_ascii_lowercase().starts_with("truenas") {
            return (first.to_string(), "truenas".to_string());
        }
    }

    // 6. QNAP QTS / QuTS
    if !p.qnap_conf.is_empty() {
        let lower_conf = p.qnap_conf.to_ascii_lowercase();
        if lower_conf.contains("qts") || lower_conf.contains("qnap") {
            let ver = parse_kv_field(&p.qnap_conf, "Version");
            let name = if ver.is_empty() {
                "QNAP QTS".to_string()
            } else {
                format!("QNAP QTS {ver}")
            };
            return (name, "qnap".to_string());
        }
    }

    // 7. Armbian
    if !p.armbian_release.is_empty() {
        let ver = parse_kv_field(&p.armbian_release, "VERSION");
        let name = if ver.is_empty() {
            "Armbian".to_string()
        } else {
            format!("Armbian {ver}")
        };
        return (name, "armbian".to_string());
    }

    // 8. OpenWrt / ImmortalWrt
    if !p.openwrt_release.is_empty() {
        let desc = parse_kv_field(&p.openwrt_release, "DISTRIB_DESCRIPTION");
        let name = if !desc.is_empty() {
            desc
        } else if !base_name.is_empty() {
            base_name
        } else {
            "OpenWrt".to_string()
        };
        return (name, "openwrt".to_string());
    }

    (base_name, base_id)
}

fn parse_os_release(content: &str) -> (String, String) {
    let mut pretty = String::new();
    let mut name = String::new();
    let mut version_id = String::new();
    let mut id = String::new();
    let mut id_like = String::new();

    for raw in content.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        let val = v.trim().trim_matches(|c| c == '"' || c == '\'');
        match k.trim() {
            "PRETTY_NAME" => pretty = val.to_string(),
            "NAME" => name = val.to_string(),
            "VERSION_ID" => version_id = val.to_string(),
            "ID" => id = val.trim().to_ascii_lowercase(),
            "ID_LIKE" => id_like = val.trim().to_ascii_lowercase(),
            _ => {}
        }
    }
    let os_name = if !pretty.is_empty() {
        pretty
    } else if !name.is_empty() {
        format!("{name} {version_id}").trim().to_string()
    } else {
        id.clone()
    };
    let os_id = if !id.is_empty() {
        id
    } else {
        id_like
            .split_whitespace()
            .next()
            .unwrap_or_default()
            .to_string()
    };
    (os_name, os_id)
}

fn parse_fnos_version(issue: &str, trim_version: &str) -> String {
    if let Some(v) = first_non_empty_line(trim_version) {
        return v.to_string();
    }
    let lower = issue.to_ascii_lowercase();
    let Some(idx) = lower.find("fnos") else {
        return String::new();
    };
    let rest = issue[idx + 4..].trim();
    let Some(tok) = rest.split_whitespace().next() else {
        return String::new();
    };
    let tok = tok.trim_matches(|c| matches!(c, ',' | ';' | '(' | ')'));
    if tok
        .as_bytes()
        .first()
        .is_some_and(|b| matches!(b, b'v' | b'V' | b'0'..=b'9'))
    {
        tok.to_string()
    } else {
        String::new()
    }
}

fn parse_kv_field(content: &str, key: &str) -> String {
    for raw in content.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        if k.trim().eq_ignore_ascii_case(key) {
            return v.trim().trim_matches(|c| c == '"' || c == '\'').to_string();
        }
    }
    String::new()
}

fn first_non_empty_line(s: &str) -> Option<&str> {
    s.lines().map(str::trim).find(|l| !l.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn filters_pseudo_fs_and_virtual_nics() {
        assert!(should_skip_fs("tmpfs", "/run"));
        assert!(should_skip_fs("overlay", "/var/lib/docker/overlay2/x"));
        assert!(!should_skip_fs("ext4", "/"));
        assert!(skip_nic("lo"));
        assert!(skip_nic("veth1234"));
        assert!(skip_nic("docker0"));
        assert!(!skip_nic("eth0"));
    }

    #[test]
    fn detects_fnos_and_nas_linux_distros() {
        let debian = "PRETTY_NAME=\"Debian GNU/Linux 12 (bookworm)\"\nID=debian\n";
        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            kernel: "6.6.38-trim".to_string(),
            os_release: debian.to_string(),
            issue: "OS version: fnOS v0.8.45\n".to_string(),
            has_trim_dir: true,
            ..Default::default()
        });
        assert_eq!(name, "fnOS v0.8.45");
        assert_eq!(id, "fnos");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            os_release: debian.to_string(),
            has_pve: true,
            ..Default::default()
        });
        assert_eq!(name, "Proxmox VE");
        assert_eq!(id, "proxmox");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            synology_ver: "productversion=\"7.2.1\"\n".to_string(),
            ..Default::default()
        });
        assert_eq!(name, "Synology DSM 7.2.1");
        assert_eq!(id, "synology");

        let (name, id) = detect_linux_distro_from_probe(&LinuxDistroProbe {
            os_release: "NAME=\"Alpine Linux\"\nID=alpine\nVERSION_ID=3.20.3\n".to_string(),
            ..Default::default()
        });
        assert_eq!(name, "Alpine Linux 3.20.3");
        assert_eq!(id, "alpine");
    }
}
