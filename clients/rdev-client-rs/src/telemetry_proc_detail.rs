use std::collections::{BTreeSet, HashSet};
use std::net::{Ipv4Addr, Ipv6Addr};

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, Default, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct HostProcessConnection {
    pub proto: String,
    pub local_addr: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub remote_addr: String,
    #[serde(skip_serializing_if = "String::is_empty", default)]
    pub state: String,
}

/// Extract outer macOS `.app` display name and detect helper/renderer/XPC child processes.
pub fn classify_process_app(name: &str, exe: &str, cmd: &str) -> (String, bool) {
    let norm_exe = exe.replace('\\', "/");
    let lower_exe = norm_exe.to_ascii_lowercase();
    let lower_name = name.to_ascii_lowercase();
    let lower_cmd = cmd.to_ascii_lowercase();

    let mut app_name = String::new();
    let mut is_helper = false;

    if let Some(idx) = lower_exe.find(".app/") {
        if idx > 0 {
            let prefix = &norm_exe[..idx];
            if let Some(base) = prefix.rsplit('/').next() {
                if !base.is_empty() && base != "." {
                    app_name = base.to_string();
                }
            }
            let rest = &lower_exe[idx + 5..];
            if rest.contains(".app/") || rest.contains(".xpc/") {
                is_helper = true;
            }
        }
    } else if lower_exe.contains(".xpc/") {
        is_helper = true;
    }

    if lower_name.contains("helper")
        || lower_name.contains("renderer")
        || lower_name.contains("crashpad")
        || lower_name.contains("webcontent")
        || lower_cmd.contains("--type=renderer")
        || lower_cmd.contains("--type=gpu-process")
        || lower_cmd.contains("--type=utility")
        || lower_cmd.contains("--type=zygote")
        || lower_cmd.contains("--type=crashpad-handler")
        || lower_cmd.contains("--type=broker")
    {
        is_helper = true;
    }

    (app_name, is_helper)
}

pub fn process_icon_key(name: &str, app_name: &str, exe: &str) -> String {
    if !exe.is_empty() {
        return format!("exe:{}", exe.to_ascii_lowercase());
    }
    if !app_name.is_empty() {
        return format!("app:{}", app_name.to_ascii_lowercase());
    }
    if !name.is_empty() {
        return format!("name:{}", name.to_ascii_lowercase());
    }
    String::new()
}

pub fn normalize_process_status(status: sysinfo::ProcessStatus) -> String {
    match status {
        sysinfo::ProcessStatus::Run => "Running".to_string(),
        sysinfo::ProcessStatus::Sleep | sysinfo::ProcessStatus::Idle => "Sleeping".to_string(),
        sysinfo::ProcessStatus::UninterruptibleDiskSleep => "Disk".to_string(),
        sysinfo::ProcessStatus::Stop | sysinfo::ProcessStatus::Tracing => "Stopped".to_string(),
        sysinfo::ProcessStatus::Zombie | sysinfo::ProcessStatus::Dead => "Zombie".to_string(),
        other => other.to_string(),
    }
}

pub fn sort_connections(conns: &mut [HostProcessConnection]) {
    conns.sort_by(|a, b| {
        let la = a.state == "LISTEN";
        let lb = b.state == "LISTEN";
        lb.cmp(&la)
            .then_with(|| a.proto.cmp(&b.proto))
            .then_with(|| a.local_addr.cmp(&b.local_addr))
            .then_with(|| a.remote_addr.cmp(&b.remote_addr))
    });
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub fn parse_proc_net_table(
    proto: &str,
    raw: &str,
    target_inodes: &HashSet<u64>,
) -> (Vec<HostProcessConnection>, Vec<i32>) {
    if target_inodes.is_empty() {
        return (Vec::new(), Vec::new());
    }
    let is_v6 = proto.ends_with('6');
    let is_udp = proto.starts_with("udp");
    let mut conns = Vec::new();
    let mut ports = BTreeSet::new();

    for line in raw.lines().skip(1) {
        let fields: Vec<&str> = line.split_whitespace().collect();
        if fields.len() < 10 {
            continue;
        }
        let Ok(inode) = fields[9].parse::<u64>() else {
            continue;
        };
        if inode == 0 || !target_inodes.contains(&inode) {
            continue;
        }
        let Some((local_addr, local_port)) = decode_proc_net_addr(fields[1], is_v6) else {
            continue;
        };
        let (remote_addr, remote_port) = decode_proc_net_addr(fields[2], is_v6)
            .map(|(a, p)| if p == 0 { (String::new(), 0) } else { (a, p) })
            .unwrap_or_default();
        let state = decode_proc_net_state(fields[3], is_udp).to_string();
        if (state == "LISTEN" || (is_udp && remote_port == 0)) && local_port > 0 {
            ports.insert(local_port as i32);
        }
        conns.push(HostProcessConnection {
            proto: proto.to_string(),
            local_addr,
            remote_addr,
            state,
        });
    }
    (conns, ports.into_iter().collect())
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
fn decode_proc_net_addr(hex_addr_port: &str, is_v6: bool) -> Option<(String, u16)> {
    let (hex_ip, hex_port) = hex_addr_port.split_once(':')?;
    let port = u16::from_str_radix(hex_port, 16).ok()?;
    let bytes = decode_hex_bytes(hex_ip)?;
    if !is_v6 && bytes.len() == 4 {
        let ip = Ipv4Addr::new(bytes[3], bytes[2], bytes[1], bytes[0]);
        Some((format!("{ip}:{port}"), port))
    } else if is_v6 && bytes.len() == 16 {
        let mut out = [0u8; 16];
        for w in 0..4 {
            let off = w * 4;
            out[off] = bytes[off + 3];
            out[off + 1] = bytes[off + 2];
            out[off + 2] = bytes[off + 1];
            out[off + 3] = bytes[off];
        }
        let ip = Ipv6Addr::from(out);
        Some((format!("[{ip}]:{port}"), port))
    } else {
        None
    }
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
fn decode_hex_bytes(s: &str) -> Option<Vec<u8>> {
    #[allow(clippy::manual_is_multiple_of)]
    if s.len() % 2 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(s.len() / 2);
    let raw = s.as_bytes();
    for chunk in raw.chunks_exact(2) {
        let hi = (chunk[0] as char).to_digit(16)? as u8;
        let lo = (chunk[1] as char).to_digit(16)? as u8;
        out.push((hi << 4) | lo);
    }
    Some(out)
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
fn decode_proc_net_state(hex_state: &str, is_udp: bool) -> &'static str {
    match hex_state.trim().to_ascii_uppercase().as_str() {
        "01" => "ESTABLISHED",
        "02" => "SYN_SENT",
        "03" => "SYN_RECV",
        "04" => "FIN_WAIT1",
        "05" => "FIN_WAIT2",
        "06" => "TIME_WAIT",
        "07" => {
            if is_udp {
                "UNCONN"
            } else {
                "CLOSE"
            }
        }
        "08" => "CLOSE_WAIT",
        "09" => "LAST_ACK",
        "0A" => "LISTEN",
        "0B" => "CLOSING",
        _ => "",
    }
}

#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub fn parse_systemd_inhibitor(raw: &str, target_pid: i32) -> Option<String> {
    let mut pid = 0i32;
    let mut what = String::new();
    let mut who = String::new();
    let mut why = String::new();
    for line in raw.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let Some((k, v)) = trimmed.split_once('=') else {
            continue;
        };
        match k {
            "PID" => {
                if let Ok(n) = v.trim().parse::<i32>() {
                    pid = n;
                }
            }
            "WHAT" => what = v.trim().to_string(),
            "WHO" => who = v.trim().to_string(),
            "WHY" => why = v.trim().to_string(),
            _ => {}
        }
    }
    if pid == 0 || pid != target_pid {
        return None;
    }
    let mut parts = Vec::new();
    if !what.is_empty() {
        parts.push(what);
    }
    if !why.is_empty() {
        parts.push(why);
    } else if !who.is_empty() {
        parts.push(who);
    }
    if parts.is_empty() {
        None
    } else {
        Some(parts.join(": "))
    }
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub fn parse_lsof_connections(raw: &str) -> (Vec<HostProcessConnection>, Vec<i32>) {
    let mut conns = Vec::new();
    let mut ports = BTreeSet::new();
    for line in raw.lines().skip(1) {
        let fields: Vec<&str> = line.split_whitespace().collect();
        if fields.len() < 9 {
            continue;
        }
        let ip_type = fields[4].to_ascii_lowercase();
        let mut proto = fields[7].to_ascii_lowercase();
        if proto != "tcp" && proto != "udp" {
            continue;
        }
        if ip_type == "ipv6" {
            proto.push('6');
        }
        let name_field = fields[8];
        let state = fields
            .get(9)
            .map(|s| s.trim_matches(&['(', ')'][..]).to_ascii_uppercase())
            .unwrap_or_default();
        let (local_addr, remote_addr) = match name_field.split_once("->") {
            Some((l, r)) => (l.to_string(), r.to_string()),
            None => (name_field.to_string(), String::new()),
        };
        if state == "LISTEN" || (proto.starts_with("udp") && remote_addr.is_empty()) {
            if let Some(port) = extract_port(&local_addr) {
                ports.insert(port);
            }
        }
        conns.push(HostProcessConnection {
            proto,
            local_addr,
            remote_addr,
            state,
        });
    }
    (conns, ports.into_iter().collect())
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub fn parse_pmset_assertions(raw: &str, target_pid: i32) -> Vec<String> {
    let prefix = format!("pid {target_pid}(");
    let mut seen = HashSet::new();
    let mut out = Vec::new();
    for line in raw.lines() {
        let trimmed = line.trim();
        if !trimmed.starts_with(&prefix) {
            continue;
        }
        let Some((_, rest)) = trimmed.split_once("] ") else {
            continue;
        };
        let fields: Vec<&str> = rest.split_whitespace().collect();
        if fields.len() < 2 {
            continue;
        }
        let kind = fields[1];
        let mut label = kind.to_string();
        if let Some(idx) = rest.find("named:") {
            let name = rest[idx + "named:".len()..].trim().trim_matches('"');
            if !name.is_empty() {
                label = format!("{kind}: {name}");
            }
        }
        if seen.insert(label.clone()) {
            out.push(label);
        }
    }
    out
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
fn extract_port(addr: &str) -> Option<i32> {
    let (_, p) = addr.rsplit_once(':')?;
    let port: i32 = p.parse().ok()?;
    if (1..=65535).contains(&port) {
        Some(port)
    } else {
        None
    }
}

pub fn collect_process_extras(
    pid: i32,
) -> (Vec<i32>, Vec<HostProcessConnection>, i32, Vec<String>) {
    platform::collect_process_extras(pid)
}

#[cfg(target_os = "linux")]
mod platform {
    use super::*;
    use std::fs;
    use std::path::Path;

    pub fn collect_process_extras(
        pid: i32,
    ) -> (Vec<i32>, Vec<HostProcessConnection>, i32, Vec<String>) {
        let fd_dir = format!("/proc/{pid}/fd");
        let mut open_fds = 0i32;
        let mut inodes = HashSet::new();
        if let Ok(entries) = fs::read_dir(&fd_dir) {
            for entry in entries.flatten() {
                open_fds += 1;
                if let Ok(link) = fs::read_link(entry.path()) {
                    let s = link.to_string_lossy();
                    if let Some(inner) =
                        s.strip_prefix("socket:[").and_then(|v| v.strip_suffix(']'))
                    {
                        if let Ok(inode) = inner.parse::<u64>() {
                            if inode > 0 {
                                inodes.insert(inode);
                            }
                        }
                    }
                }
            }
        }

        let mut conns = Vec::new();
        let mut ports = BTreeSet::new();
        if !inodes.is_empty() {
            for proto in ["tcp", "tcp6", "udp", "udp6"] {
                let path = format!("/proc/net/{proto}");
                if let Ok(raw) = fs::read_to_string(path) {
                    let (mut c, p) = parse_proc_net_table(proto, &raw, &inodes);
                    conns.append(&mut c);
                    for port in p {
                        ports.insert(port);
                    }
                }
            }
            sort_connections(&mut conns);
        }

        let mut awake = Vec::new();
        if let Ok(entries) = fs::read_dir(Path::new("/run/systemd/inhibit")) {
            for entry in entries.flatten() {
                let name = entry.file_name().to_string_lossy().into_owned();
                if name.ends_with(".ref") {
                    continue;
                }
                if let Ok(raw) = fs::read_to_string(entry.path()) {
                    if let Some(reason) = parse_systemd_inhibitor(&raw, pid) {
                        awake.push(reason);
                    }
                }
            }
        }

        (ports.into_iter().collect(), conns, open_fds, awake)
    }
}

#[cfg(target_os = "macos")]
mod platform {
    use super::*;
    use std::process::Command;

    pub fn collect_process_extras(
        pid: i32,
    ) -> (Vec<i32>, Vec<HostProcessConnection>, i32, Vec<String>) {
        let mut conns = Vec::new();
        let mut ports = Vec::new();
        if let Ok(output) = Command::new("lsof")
            .args(["-nP", "-a", "-p", &pid.to_string(), "-i"])
            .output()
        {
            if output.status.success() {
                let raw = String::from_utf8_lossy(&output.stdout);
                let (mut c, p) = parse_lsof_connections(&raw);
                sort_connections(&mut c);
                conns = c;
                ports = p;
            }
        }
        let mut awake = Vec::new();
        if let Ok(output) = Command::new("pmset").args(["-g", "assertions"]).output() {
            if output.status.success() {
                let raw = String::from_utf8_lossy(&output.stdout);
                awake = parse_pmset_assertions(&raw, pid);
            }
        }
        (ports, conns, 0, awake)
    }
}

#[cfg(windows)]
mod platform {
    use super::*;
    use std::ffi::c_void;

    const AF_INET: u32 = 2;
    const AF_INET6: u32 = 23;
    const TCP_TABLE_OWNER_PID_ALL: u32 = 5;
    const UDP_TABLE_OWNER_PID: u32 = 1;
    const ERROR_INSUFFICIENT_BUFFER: u32 = 122;

    #[repr(C)]
    struct MibTcpRowOwnerPid {
        state: u32,
        local_addr: u32,
        local_port: u32,
        remote_addr: u32,
        remote_port: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    struct MibTcp6RowOwnerPid {
        local_addr: [u8; 16],
        local_scope_id: u32,
        local_port: u32,
        remote_addr: [u8; 16],
        remote_scope_id: u32,
        remote_port: u32,
        state: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    struct MibUdpRowOwnerPid {
        local_addr: u32,
        local_port: u32,
        owning_pid: u32,
    }

    #[repr(C)]
    struct MibUdp6RowOwnerPid {
        local_addr: [u8; 16],
        local_scope_id: u32,
        local_port: u32,
        owning_pid: u32,
    }

    type GetExtendedTcpTableFn =
        unsafe extern "system" fn(*mut c_void, *mut u32, i32, u32, u32, u32) -> u32;
    type GetExtendedUdpTableFn =
        unsafe extern "system" fn(*mut c_void, *mut u32, i32, u32, u32, u32) -> u32;
    type OpenProcessFn = unsafe extern "system" fn(u32, i32, u32) -> *mut c_void;
    type GetProcessHandleCountFn = unsafe extern "system" fn(*mut c_void, *mut u32) -> i32;
    type CloseHandleFn = unsafe extern "system" fn(*mut c_void) -> i32;

    fn win_tcp_state(state: u32) -> &'static str {
        match state {
            1 => "CLOSED",
            2 => "LISTEN",
            3 => "SYN_SENT",
            4 => "SYN_RECV",
            5 => "ESTABLISHED",
            6 => "FIN_WAIT1",
            7 => "FIN_WAIT2",
            8 => "CLOSE_WAIT",
            9 => "CLOSING",
            10 => "LAST_ACK",
            11 => "TIME_WAIT",
            12 => "DELETE_TCB",
            _ => "",
        }
    }

    fn ntohs_port(raw: u32) -> u16 {
        u16::from_be((raw & 0xffff) as u16)
    }

    fn query_handle_count(pid: u32) -> i32 {
        unsafe {
            let Ok(lib) = libloading::Library::new("kernel32.dll") else {
                return 0;
            };
            let Ok(open_proc) = lib.get::<OpenProcessFn>(b"OpenProcess\0") else {
                return 0;
            };
            let Ok(get_handles) = lib.get::<GetProcessHandleCountFn>(b"GetProcessHandleCount\0")
            else {
                return 0;
            };
            let Ok(close_handle) = lib.get::<CloseHandleFn>(b"CloseHandle\0") else {
                return 0;
            };
            // PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
            let handle = open_proc(0x1000, 0, pid);
            if handle.is_null() {
                return 0;
            }
            let mut count = 0u32;
            let ok = get_handles(handle, &mut count);
            close_handle(handle);
            if ok != 0 {
                count as i32
            } else {
                0
            }
        }
    }

    pub fn collect_process_extras(
        pid: i32,
    ) -> (Vec<i32>, Vec<HostProcessConnection>, i32, Vec<String>) {
        let target_pid = pid.max(0) as u32;
        let open_handles = query_handle_count(target_pid);
        let mut conns = Vec::new();
        let mut ports = BTreeSet::new();

        unsafe {
            let Ok(lib) = libloading::Library::new("iphlpapi.dll") else {
                return (Vec::new(), Vec::new(), open_handles, Vec::new());
            };
            if let Ok(get_tcp) = lib.get::<GetExtendedTcpTableFn>(b"GetExtendedTcpTable\0") {
                // IPv4 TCP
                let mut size = 0u32;
                let rc = get_tcp(
                    std::ptr::null_mut(),
                    &mut size,
                    0,
                    AF_INET,
                    TCP_TABLE_OWNER_PID_ALL,
                    0,
                );
                if (rc == ERROR_INSUFFICIENT_BUFFER || rc == 0) && size >= 4 {
                    let mut buf = vec![0u8; size as usize];
                    if get_tcp(
                        buf.as_mut_ptr() as *mut c_void,
                        &mut size,
                        0,
                        AF_INET,
                        TCP_TABLE_OWNER_PID_ALL,
                        0,
                    ) == 0
                    {
                        let count = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
                        let row_size = std::mem::size_of::<MibTcpRowOwnerPid>();
                        for i in 0..count {
                            let off = 4 + i * row_size;
                            if off + row_size > buf.len() {
                                break;
                            }
                            let row = std::ptr::read_unaligned(
                                buf.as_ptr().add(off) as *const MibTcpRowOwnerPid
                            );
                            if row.owning_pid != target_pid {
                                continue;
                            }
                            let lp = ntohs_port(row.local_port);
                            let rp = ntohs_port(row.remote_port);
                            let lip = Ipv4Addr::from(row.local_addr.to_ne_bytes());
                            let rip = Ipv4Addr::from(row.remote_addr.to_ne_bytes());
                            let state = win_tcp_state(row.state).to_string();
                            if state == "LISTEN" && lp > 0 {
                                ports.insert(lp as i32);
                            }
                            conns.push(HostProcessConnection {
                                proto: "tcp".to_string(),
                                local_addr: format!("{lip}:{lp}"),
                                remote_addr: if rp > 0 {
                                    format!("{rip}:{rp}")
                                } else {
                                    String::new()
                                },
                                state,
                            });
                        }
                    }
                }
                // IPv6 TCP
                let mut size6 = 0u32;
                let rc6 = get_tcp(
                    std::ptr::null_mut(),
                    &mut size6,
                    0,
                    AF_INET6,
                    TCP_TABLE_OWNER_PID_ALL,
                    0,
                );
                if (rc6 == ERROR_INSUFFICIENT_BUFFER || rc6 == 0) && size6 >= 4 {
                    let mut buf = vec![0u8; size6 as usize];
                    if get_tcp(
                        buf.as_mut_ptr() as *mut c_void,
                        &mut size6,
                        0,
                        AF_INET6,
                        TCP_TABLE_OWNER_PID_ALL,
                        0,
                    ) == 0
                    {
                        let count = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
                        let row_size = std::mem::size_of::<MibTcp6RowOwnerPid>();
                        for i in 0..count {
                            let off = 4 + i * row_size;
                            if off + row_size > buf.len() {
                                break;
                            }
                            let row = std::ptr::read_unaligned(
                                buf.as_ptr().add(off) as *const MibTcp6RowOwnerPid
                            );
                            if row.owning_pid != target_pid {
                                continue;
                            }
                            let lp = ntohs_port(row.local_port);
                            let rp = ntohs_port(row.remote_port);
                            let lip = Ipv6Addr::from(row.local_addr);
                            let rip = Ipv6Addr::from(row.remote_addr);
                            let state = win_tcp_state(row.state).to_string();
                            if state == "LISTEN" && lp > 0 {
                                ports.insert(lp as i32);
                            }
                            conns.push(HostProcessConnection {
                                proto: "tcp6".to_string(),
                                local_addr: format!("[{lip}]:{lp}"),
                                remote_addr: if rp > 0 {
                                    format!("[{rip}]:{rp}")
                                } else {
                                    String::new()
                                },
                                state,
                            });
                        }
                    }
                }
            }
            if let Ok(get_udp) = lib.get::<GetExtendedUdpTableFn>(b"GetExtendedUdpTable\0") {
                let mut size = 0u32;
                let rc = get_udp(
                    std::ptr::null_mut(),
                    &mut size,
                    0,
                    AF_INET,
                    UDP_TABLE_OWNER_PID,
                    0,
                );
                if (rc == ERROR_INSUFFICIENT_BUFFER || rc == 0) && size >= 4 {
                    let mut buf = vec![0u8; size as usize];
                    if get_udp(
                        buf.as_mut_ptr() as *mut c_void,
                        &mut size,
                        0,
                        AF_INET,
                        UDP_TABLE_OWNER_PID,
                        0,
                    ) == 0
                    {
                        let count = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
                        let row_size = std::mem::size_of::<MibUdpRowOwnerPid>();
                        for i in 0..count {
                            let off = 4 + i * row_size;
                            if off + row_size > buf.len() {
                                break;
                            }
                            let row = std::ptr::read_unaligned(
                                buf.as_ptr().add(off) as *const MibUdpRowOwnerPid
                            );
                            if row.owning_pid != target_pid {
                                continue;
                            }
                            let lp = ntohs_port(row.local_port);
                            let lip = Ipv4Addr::from(row.local_addr.to_ne_bytes());
                            if lp > 0 {
                                ports.insert(lp as i32);
                            }
                            conns.push(HostProcessConnection {
                                proto: "udp".to_string(),
                                local_addr: format!("{lip}:{lp}"),
                                remote_addr: String::new(),
                                state: "UNCONN".to_string(),
                            });
                        }
                    }
                }
                let mut size6 = 0u32;
                let rc6 = get_udp(
                    std::ptr::null_mut(),
                    &mut size6,
                    0,
                    AF_INET6,
                    UDP_TABLE_OWNER_PID,
                    0,
                );
                if (rc6 == ERROR_INSUFFICIENT_BUFFER || rc6 == 0) && size6 >= 4 {
                    let mut buf = vec![0u8; size6 as usize];
                    if get_udp(
                        buf.as_mut_ptr() as *mut c_void,
                        &mut size6,
                        0,
                        AF_INET6,
                        UDP_TABLE_OWNER_PID,
                        0,
                    ) == 0
                    {
                        let count = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
                        let row_size = std::mem::size_of::<MibUdp6RowOwnerPid>();
                        for i in 0..count {
                            let off = 4 + i * row_size;
                            if off + row_size > buf.len() {
                                break;
                            }
                            let row = std::ptr::read_unaligned(
                                buf.as_ptr().add(off) as *const MibUdp6RowOwnerPid
                            );
                            if row.owning_pid != target_pid {
                                continue;
                            }
                            let lp = ntohs_port(row.local_port);
                            let lip = Ipv6Addr::from(row.local_addr);
                            if lp > 0 {
                                ports.insert(lp as i32);
                            }
                            conns.push(HostProcessConnection {
                                proto: "udp6".to_string(),
                                local_addr: format!("[{lip}]:{lp}"),
                                remote_addr: String::new(),
                                state: "UNCONN".to_string(),
                            });
                        }
                    }
                }
            }
        }

        sort_connections(&mut conns);
        (ports.into_iter().collect(), conns, open_handles, Vec::new())
    }
}

#[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
mod platform {
    use super::*;

    pub fn collect_process_extras(
        _pid: i32,
    ) -> (Vec<i32>, Vec<HostProcessConnection>, i32, Vec<String>) {
        (Vec::new(), Vec::new(), 0, Vec::new())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_proc_net_and_systemd_inhibit() {
        let raw = "\
  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode
   0: 0100007F:1F90 00000000:0000 0A 00000000:00000000 00:00000000 00000000  1000        0 424242 1 0 100 0 0 10 0
   1: 0100007F:C350 0100007F:1F90 01 00000000:00000000 00:00000000 00000000  1000        0 999999 1 0 100 0 0 10 0
";
        let inodes: HashSet<u64> = [424242, 999999].into_iter().collect();
        let (conns, ports) = parse_proc_net_table("tcp", raw, &inodes);
        assert_eq!(conns.len(), 2);
        assert_eq!(ports, vec![8080]);
        assert_eq!(conns[0].local_addr, "127.0.0.1:8080");
        assert_eq!(conns[0].state, "LISTEN");
        assert_eq!(conns[1].remote_addr, "127.0.0.1:8080");

        let inh = "WHO=Chrome\nWHAT=sleep:idle\nWHY=Video playback\nPID=1234\n";
        assert_eq!(
            parse_systemd_inhibitor(inh, 1234).as_deref(),
            Some("sleep:idle: Video playback")
        );
        assert_eq!(parse_systemd_inhibitor(inh, 99), None);
    }

    #[test]
    fn parses_lsof_pmset_and_app_helpers() {
        let lsof = "\
COMMAND PID USER FD TYPE DEVICE SIZE/OFF NODE NAME
rdev 12 u 5u IPv4 0x1 0t0 TCP 127.0.0.1:8080 (LISTEN)
rdev 12 u 6u IPv6 0x2 0t0 TCP [::1]:8080->[::1]:54321 (ESTABLISHED)
";
        let (conns, ports) = parse_lsof_connections(lsof);
        assert_eq!(conns.len(), 2);
        assert_eq!(ports, vec![8080]);
        assert_eq!(conns[1].proto, "tcp6");

        let pmset = "   pid 12(caffeinate): [0x123] 00:01:00 PreventUserIdleSystemSleep named: \"Remote desktop\"\n";
        assert_eq!(
            parse_pmset_assertions(pmset, 12),
            vec!["PreventUserIdleSystemSleep: Remote desktop".to_string()]
        );

        let (app, helper) = classify_process_app(
            "Google Chrome Helper (Renderer)",
            "/Applications/Google Chrome.app/Contents/Frameworks/Helper.app/Contents/MacOS/Helper",
            "--type=renderer",
        );
        assert_eq!(app, "Google Chrome");
        assert!(helper);
    }
}
