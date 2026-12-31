use std::collections::HashMap;
use std::path::Path;
use std::sync::{Mutex, OnceLock};

use base64::engine::general_purpose::STANDARD as BASE64_STD;
use base64::Engine;

const MAX_ICON_RAW_BYTES: usize = 24 * 1024;
const MAX_ICON_CACHE_SIZE: usize = 256;

fn icon_cache() -> &'static Mutex<HashMap<String, String>> {
    static CACHE: OnceLock<Mutex<HashMap<String, String>>> = OnceLock::new();
    CACHE.get_or_init(|| Mutex::new(HashMap::new()))
}

fn cached_icon<F: FnOnce() -> String>(key: &str, resolve: F) -> String {
    if key.is_empty() {
        return String::new();
    }
    if let Ok(guard) = icon_cache().lock() {
        if let Some(v) = guard.get(key) {
            return v.clone();
        }
    }
    let val = resolve();
    if let Ok(mut guard) = icon_cache().lock() {
        if guard.len() >= MAX_ICON_CACHE_SIZE {
            guard.clear();
        }
        guard.insert(key.to_string(), val.clone());
    }
    val
}

/// Resolve a compact data URI (`data:image/png;base64,...` or `data:image/svg+xml;base64,...`)
/// for a process by name & executable path (on-demand for Top Processes, cached per path).
pub fn resolve_process_icon(name: &str, exe_path: &str) -> String {
    #[cfg(target_os = "linux")]
    {
        linux::resolve_icon(name, exe_path)
    }
    #[cfg(target_os = "macos")]
    {
        macos::resolve_icon(name, exe_path)
    }
    #[cfg(windows)]
    {
        windows::resolve_icon(name, exe_path)
    }
    #[cfg(not(any(target_os = "linux", target_os = "macos", windows)))]
    {
        let _ = (name, exe_path);
        String::new()
    }
}

#[cfg_attr(not(any(target_os = "linux", target_os = "macos")), allow(dead_code))]
pub(crate) fn encode_icon_file_to_data_uri(path: &Path) -> String {
    let Ok(raw) = std::fs::read(path) else {
        return String::new();
    };
    if raw.is_empty() || raw.len() > MAX_ICON_RAW_BYTES {
        return String::new();
    }
    let ext = path
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    if ext == "svg" {
        let prefix_len = raw.len().min(512);
        let prefix = String::from_utf8_lossy(&raw[..prefix_len]).to_ascii_lowercase();
        if !prefix.contains("<svg") {
            return String::new();
        }
        return format!("data:image/svg+xml;base64,{}", BASE64_STD.encode(&raw));
    }
    if ext == "png" && raw.starts_with(b"\x89PNG\r\n\x1a\n") {
        return format!("data:image/png;base64,{}", BASE64_STD.encode(&raw));
    }
    String::new()
}

/// Extract the smallest crisp embedded PNG chunk from an Apple `.icns` buffer.
#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub(crate) fn extract_icns_png(data: &[u8]) -> Option<&[u8]> {
    if data.len() < 8 || &data[0..4] != b"icns" {
        return None;
    }
    let total_len = u32::from_be_bytes([data[4], data[5], data[6], data[7]]) as usize;
    let end_limit = total_len.min(data.len());
    const PNG_SIG: &[u8] = b"\x89PNG\r\n\x1a\n";

    let mut best_rank: u32 = u32::MAX;
    let mut best_chunk: Option<&[u8]> = None;
    let mut pos = 8usize;

    while pos + 8 <= end_limit {
        let tag = &data[pos..pos + 4];
        let size = u32::from_be_bytes([data[pos + 4], data[pos + 5], data[pos + 6], data[pos + 7]])
            as usize;
        if size < 8 || pos + size > end_limit {
            break;
        }
        let payload = &data[pos + 8..pos + size];
        if payload.starts_with(PNG_SIG) && payload.len() <= MAX_ICON_RAW_BYTES {
            let rank = match tag {
                b"icp5" => 1, // 32x32
                b"ic11" => 2, // 32x32@2x
                b"icp6" => 3, // 64x64
                b"icp4" => 4, // 16x16
                b"ic07" => 5, // 128x128
                b"ic12" => 6,
                b"ic08" => 7,
                _ => 50,
            };
            if rank < best_rank {
                best_rank = rank;
                best_chunk = Some(payload);
            }
        }
        pos += size;
    }
    best_chunk
}

#[cfg_attr(not(target_os = "macos"), allow(dead_code))]
pub(crate) fn parse_xml_plist_string(xml: &str, key: &str) -> Option<String> {
    let needle = format!("<key>{key}</key>");
    let idx = xml.find(&needle)?;
    let rest = &xml[idx + needle.len()..];
    let start = rest.find("<string>")?;
    let rest = &rest[start + "<string>".len()..];
    let end = rest.find("</string>")?;
    let val = rest[..end].trim();
    if val.is_empty() {
        None
    } else {
        Some(val.to_string())
    }
}

/// Minimal dependency-free uncompressed-zlib PNG encoder for small RGBA icons (e.g. 16x16 / 32x32).
#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn downscale_rgba_square(
    src: &[u8],
    src_w: u32,
    src_h: u32,
    dst_size: u32,
) -> (u32, u32, Vec<u8>) {
    if src_w == 0 || src_h == 0 || dst_size == 0 || (src_w <= dst_size && src_h <= dst_size) {
        return (src_w, src_h, src.to_vec());
    }
    let sw = src_w as usize;
    let sh = src_h as usize;
    let ds = dst_size as usize;
    let mut dst = vec![0u8; ds * ds * 4];
    for dy in 0..ds {
        let sy0 = dy * sh / ds;
        let sy1 = ((dy + 1) * sh / ds).max(sy0 + 1).min(sh);
        for dx in 0..ds {
            let sx0 = dx * sw / ds;
            let sx1 = ((dx + 1) * sw / ds).max(sx0 + 1).min(sw);
            let mut r_sum: u64 = 0;
            let mut g_sum: u64 = 0;
            let mut b_sum: u64 = 0;
            let mut a_sum: u64 = 0;
            let mut count: u64 = 0;
            for sy in sy0..sy1 {
                for sx in sx0..sx1 {
                    let off = (sy * sw + sx) * 4;
                    if off + 3 < src.len() {
                        r_sum += src[off] as u64;
                        g_sum += src[off + 1] as u64;
                        b_sum += src[off + 2] as u64;
                        a_sum += src[off + 3] as u64;
                        count += 1;
                    }
                }
            }
            if let Some(c) = std::num::NonZeroU64::new(count) {
                let out_off = (dy * ds + dx) * 4;
                dst[out_off] = (r_sum / c) as u8;
                dst[out_off + 1] = (g_sum / c) as u8;
                dst[out_off + 2] = (b_sum / c) as u8;
                dst[out_off + 3] = (a_sum / c) as u8;
            }
        }
    }
    (dst_size, dst_size, dst)
}

#[cfg_attr(not(windows), allow(dead_code))]
pub(crate) fn encode_rgba_png_data_uri(width: u32, height: u32, rgba: &[u8]) -> String {
    if width == 0 || height == 0 || rgba.len() != (width as usize) * (height as usize) * 4 {
        return String::new();
    }
    let row_len = (width as usize) * 4;
    let raw_len = (height as usize) * (1 + row_len);
    let mut raw = Vec::with_capacity(raw_len);
    for y in 0..height as usize {
        raw.push(0u8); // filter type 0 (None)
        raw.extend_from_slice(&rgba[y * row_len..(y + 1) * row_len]);
    }

    // Wrap raw scanlines in valid zlib stored blocks (RFC 1950 + RFC 1951).
    let mut zbuf = Vec::with_capacity(raw.len() + 32);
    zbuf.push(0x78); // CMF: deflate, 32K window
    zbuf.push(0x01); // FLG: no dict, check bits
    let mut pos = 0usize;
    while pos < raw.len() {
        let chunk_len = (raw.len() - pos).min(65535);
        let is_last = pos + chunk_len >= raw.len();
        zbuf.push(if is_last { 0x01 } else { 0x00 });
        let len_u16 = chunk_len as u16;
        zbuf.extend_from_slice(&len_u16.to_le_bytes());
        zbuf.extend_from_slice(&(!len_u16).to_le_bytes());
        zbuf.extend_from_slice(&raw[pos..pos + chunk_len]);
        pos += chunk_len;
    }
    let adler = adler32(&raw);
    zbuf.extend_from_slice(&adler.to_be_bytes());

    let mut png = Vec::with_capacity(zbuf.len() + 64);
    png.extend_from_slice(b"\x89PNG\r\n\x1a\n");

    let mut ihdr = [0u8; 13];
    ihdr[0..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // color type RGBA
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    write_png_chunk(&mut png, b"IHDR", &ihdr);
    write_png_chunk(&mut png, b"IDAT", &zbuf);
    write_png_chunk(&mut png, b"IEND", &[]);

    if png.len() > MAX_ICON_RAW_BYTES {
        return String::new();
    }
    format!("data:image/png;base64,{}", BASE64_STD.encode(&png))
}

#[cfg_attr(not(windows), allow(dead_code))]
fn write_png_chunk(out: &mut Vec<u8>, chunk_type: &[u8; 4], data: &[u8]) {
    out.extend_from_slice(&(data.len() as u32).to_be_bytes());
    out.extend_from_slice(chunk_type);
    out.extend_from_slice(data);
    let mut crc = crc32_update(0xffff_ffff, chunk_type);
    crc = crc32_update(crc, data);
    out.extend_from_slice(&(!crc).to_be_bytes());
}

#[cfg_attr(not(windows), allow(dead_code))]
fn crc32_update(mut crc: u32, data: &[u8]) -> u32 {
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            if crc & 1 != 0 {
                crc = (crc >> 1) ^ 0xedb8_8320;
            } else {
                crc >>= 1;
            }
        }
    }
    crc
}

#[cfg_attr(not(windows), allow(dead_code))]
fn adler32(data: &[u8]) -> u32 {
    let mut a: u32 = 1;
    let mut b: u32 = 0;
    for &byte in data {
        a = (a + byte as u32) % 65521;
        b = (b + a) % 65521;
    }
    (b << 16) | a
}

#[cfg(target_os = "linux")]
mod linux {
    use super::*;
    use std::collections::HashSet;
    use std::path::PathBuf;

    struct DesktopIndex {
        by_exec: HashMap<String, String>,
        by_name: HashMap<String, String>,
        icon_dirs: Vec<PathBuf>,
    }

    fn index() -> &'static DesktopIndex {
        static IDX: OnceLock<DesktopIndex> = OnceLock::new();
        IDX.get_or_init(DesktopIndex::build)
    }

    impl DesktopIndex {
        fn build() -> Self {
            let mut by_exec = HashMap::new();
            let mut by_name = HashMap::new();
            let mut icon_dirs = Vec::new();
            let data_dirs = xdg_data_dirs();

            for d in &data_dirs {
                icon_dirs.push(d.join("icons"));
                let app_dir = d.join("applications");
                let Ok(entries) = std::fs::read_dir(app_dir) else {
                    continue;
                };
                for entry in entries.flatten() {
                    let path = entry.path();
                    if path.extension().and_then(|s| s.to_str()) != Some("desktop") {
                        continue;
                    }
                    parse_desktop_file(&path, &mut by_exec, &mut by_name);
                }
            }
            icon_dirs.push(PathBuf::from("/usr/share/pixmaps"));
            Self {
                by_exec,
                by_name,
                icon_dirs,
            }
        }

        fn resolve_icon_path(&self, icon_name: &str) -> Option<PathBuf> {
            if icon_name.is_empty() {
                return None;
            }
            let p = Path::new(icon_name);
            if p.is_absolute() {
                return if p.is_file() {
                    Some(p.to_path_buf())
                } else {
                    None
                };
            }
            let themes = [
                "hicolor",
                "Adwaita",
                "Papirus",
                "breeze",
                "Yaru",
                "elementary",
            ];
            let sizes = ["32x32", "48x48", "64x64", "scalable", "24x24", "128x128"];
            let exts = [".png", ".svg"];
            let lower = icon_name.to_ascii_lowercase();
            let has_ext = lower.ends_with(".png") || lower.ends_with(".svg");

            for root in &self.icon_dirs {
                if root.file_name().and_then(|s| s.to_str()) == Some("pixmaps") {
                    if has_ext {
                        let cand = root.join(icon_name);
                        if cand.is_file() {
                            return Some(cand);
                        }
                    } else {
                        for ext in exts {
                            let cand = root.join(format!("{icon_name}{ext}"));
                            if cand.is_file() {
                                return Some(cand);
                            }
                        }
                    }
                    continue;
                }
                for theme in themes {
                    for sz in sizes {
                        let dir = root.join(theme).join(sz).join("apps");
                        if has_ext {
                            let cand = dir.join(icon_name);
                            if cand.is_file() {
                                return Some(cand);
                            }
                        } else {
                            for ext in exts {
                                let cand = dir.join(format!("{icon_name}{ext}"));
                                if cand.is_file() {
                                    return Some(cand);
                                }
                            }
                        }
                    }
                }
            }
            None
        }
    }

    fn xdg_data_dirs() -> Vec<PathBuf> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        let mut add = |p: PathBuf| {
            if seen.insert(p.clone()) {
                out.push(p);
            }
        };
        if let Ok(xdg_home) = std::env::var("XDG_DATA_HOME") {
            if !xdg_home.trim().is_empty() {
                add(PathBuf::from(xdg_home));
            }
        } else if let Ok(home) = std::env::var("HOME") {
            if !home.trim().is_empty() {
                add(PathBuf::from(&home).join(".local/share"));
                add(PathBuf::from(&home).join(".local/share/flatpak/exports/share"));
            }
        }
        if let Ok(dirs) = std::env::var("XDG_DATA_DIRS") {
            for d in dirs.split(':') {
                if !d.trim().is_empty() {
                    add(PathBuf::from(d));
                }
            }
        }
        add(PathBuf::from("/usr/local/share"));
        add(PathBuf::from("/usr/share"));
        add(PathBuf::from("/var/lib/flatpak/exports/share"));
        add(PathBuf::from("/var/lib/snapd/desktop"));
        out
    }

    fn parse_desktop_file(
        path: &Path,
        by_exec: &mut HashMap<String, String>,
        by_name: &mut HashMap<String, String>,
    ) {
        let Ok(content) = std::fs::read_to_string(path) else {
            return;
        };
        let mut in_main = false;
        let mut exec_val = String::new();
        let mut icon_val = String::new();
        let mut name_val = String::new();
        let mut wm_class = String::new();

        for raw in content.lines() {
            let line = raw.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            if line.starts_with('[') {
                in_main = line == "[Desktop Entry]";
                continue;
            }
            if !in_main {
                continue;
            }
            let Some((k, v)) = line.split_once('=') else {
                continue;
            };
            match k.trim() {
                "Exec" if exec_val.is_empty() => exec_val = v.trim().to_string(),
                "Icon" if icon_val.is_empty() => icon_val = v.trim().to_string(),
                "Name" if name_val.is_empty() => name_val = v.trim().to_string(),
                "StartupWMClass" if wm_class.is_empty() => wm_class = v.trim().to_string(),
                _ => {}
            }
        }
        if icon_val.is_empty() {
            return;
        }
        if let Some(bin) = extract_exec_base(&exec_val) {
            by_exec
                .entry(bin.to_ascii_lowercase())
                .or_insert_with(|| icon_val.clone());
        }
        let stem = path
            .file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .to_string();
        for alias in [wm_class, name_val, stem] {
            let key = alias.trim().to_ascii_lowercase();
            if !key.is_empty() {
                by_name.entry(key).or_insert_with(|| icon_val.clone());
            }
        }
    }

    fn extract_exec_base(exec_line: &str) -> Option<String> {
        for tok in exec_line.split_whitespace() {
            let tok = tok.trim_matches(|c| c == '"' || c == '\'');
            if tok.is_empty()
                || tok == "env"
                || tok.contains('=')
                || tok.starts_with('%')
                || tok.starts_with('-')
            {
                continue;
            }
            return Path::new(tok)
                .file_name()
                .and_then(|s| s.to_str())
                .map(|s| s.to_string());
        }
        None
    }

    pub fn resolve_icon(name: &str, exe_path: &str) -> String {
        let bin = Path::new(exe_path)
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .trim()
            .to_ascii_lowercase();
        let proc_name = name.trim().to_ascii_lowercase();
        let cache_key = if !bin.is_empty() { &bin } else { &proc_name };

        cached_icon(cache_key, || {
            let idx = index();
            let icon_name = (!bin.is_empty())
                .then(|| idx.by_exec.get(&bin))
                .flatten()
                .or_else(|| idx.by_exec.get(&proc_name))
                .or_else(|| idx.by_name.get(&proc_name))
                .or_else(|| (!bin.is_empty()).then(|| idx.by_name.get(&bin)).flatten());
            let Some(icon_name) = icon_name else {
                return String::new();
            };
            let Some(path) = idx.resolve_icon_path(icon_name) else {
                return String::new();
            };
            encode_icon_file_to_data_uri(&path)
        })
    }
}

#[cfg(target_os = "macos")]
mod macos {
    use super::*;
    use std::path::PathBuf;

    fn find_app_bundle(exe_path: &str) -> Option<PathBuf> {
        let mut p = PathBuf::from(exe_path);
        loop {
            if let Some(name) = p.file_name().and_then(|s| s.to_str()) {
                if name.to_ascii_lowercase().ends_with(".app") {
                    return Some(p);
                }
            }
            if !p.pop() {
                return None;
            }
        }
    }

    pub fn resolve_icon(_name: &str, exe_path: &str) -> String {
        let Some(bundle) = find_app_bundle(exe_path) else {
            return String::new();
        };
        let key = bundle.to_string_lossy().into_owned();
        cached_icon(&key, || {
            let res_dir = bundle.join("Contents/Resources");
            let mut candidates: Vec<PathBuf> = Vec::new();
            if let Ok(plist_raw) = std::fs::read(bundle.join("Contents/Info.plist")) {
                if let Ok(xml) = std::str::from_utf8(&plist_raw) {
                    if let Some(icon_name) = parse_xml_plist_string(xml, "CFBundleIconFile")
                        .or_else(|| parse_xml_plist_string(xml, "CFBundleIconName"))
                    {
                        if icon_name.to_ascii_lowercase().ends_with(".icns") {
                            candidates.push(res_dir.join(&icon_name));
                        } else {
                            candidates.push(res_dir.join(format!("{icon_name}.icns")));
                        }
                    }
                }
            }
            candidates.push(res_dir.join("AppIcon.icns"));
            if let Ok(entries) = std::fs::read_dir(&res_dir) {
                for entry in entries.flatten() {
                    let p = entry.path();
                    if p.extension()
                        .and_then(|s| s.to_str())
                        .is_some_and(|e| e.eq_ignore_ascii_case("icns"))
                    {
                        candidates.push(p);
                        break;
                    }
                }
            }
            for path in candidates {
                let Ok(raw) = std::fs::read(&path) else {
                    continue;
                };
                if let Some(png) = extract_icns_png(&raw) {
                    return format!("data:image/png;base64,{}", BASE64_STD.encode(png));
                }
            }
            String::new()
        })
    }
}

#[cfg(windows)]
mod windows {
    use super::*;
    use libloading::Library;
    use std::ffi::{c_int, c_void};

    const SHGFI_ICON: u32 = 0x0000_0100;
    const SHGFI_LARGEICON: u32 = 0x0000_0000;
    const SHGFI_SMALLICON: u32 = 0x0000_0001;
    const COINIT_APARTMENTTHREADED: u32 = 0x2;
    const COINIT_DISABLE_OLE1DDE: u32 = 0x4;
    const BI_RGB: u32 = 0;
    const DIB_RGB_COLORS: u32 = 0;

    #[repr(C)]
    struct ShFileInfoW {
        hicon: *mut c_void,
        iicon: i32,
        dw_attributes: u32,
        sz_display_name: [u16; 260],
        sz_type_name: [u16; 80],
    }

    #[repr(C)]
    struct IconInfo {
        f_icon: i32,
        x_hotspot: u32,
        y_hotspot: u32,
        hbm_mask: *mut c_void,
        hbm_color: *mut c_void,
    }

    #[repr(C)]
    struct Bitmap {
        bm_type: i32,
        bm_width: i32,
        bm_height: i32,
        bm_width_bytes: i32,
        bm_planes: u16,
        bm_bits_pixel: u16,
        bm_bits: *mut c_void,
    }

    #[repr(C)]
    struct BitmapInfoHeader {
        bi_size: u32,
        bi_width: i32,
        bi_height: i32,
        bi_planes: u16,
        bi_bit_count: u16,
        bi_compression: u32,
        bi_size_image: u32,
        bi_x_pels_per_meter: i32,
        bi_y_pels_per_meter: i32,
        bi_clr_used: u32,
        bi_clr_important: u32,
    }

    pub fn resolve_icon(_name: &str, exe_path: &str) -> String {
        let trimmed = exe_path.trim();
        if trimmed.is_empty() {
            return String::new();
        }
        let key = trimmed.to_ascii_lowercase();
        cached_icon(&key, || extract_win_icon(trimmed))
    }

    fn extract_win_icon(exe_path: &str) -> String {
        unsafe {
            let Ok(shell32) = Library::new("shell32.dll") else {
                return String::new();
            };
            let Ok(user32) = Library::new("user32.dll") else {
                return String::new();
            };
            let Ok(gdi32) = Library::new("gdi32.dll") else {
                return String::new();
            };
            let Ok(sh_get_file_info) = shell32.get::<unsafe extern "system" fn(
                *const u16,
                u32,
                *mut ShFileInfoW,
                u32,
                u32,
            ) -> usize>(b"SHGetFileInfoW\0") else {
                return String::new();
            };
            let Ok(destroy_icon) =
                user32.get::<unsafe extern "system" fn(*mut c_void) -> i32>(b"DestroyIcon\0")
            else {
                return String::new();
            };
            let Ok(get_icon_info) = user32
                .get::<unsafe extern "system" fn(*mut c_void, *mut IconInfo) -> i32>(
                    b"GetIconInfo\0",
                )
            else {
                return String::new();
            };
            let Ok(get_dc) =
                user32.get::<unsafe extern "system" fn(*mut c_void) -> *mut c_void>(b"GetDC\0")
            else {
                return String::new();
            };
            let Ok(release_dc) = user32
                .get::<unsafe extern "system" fn(*mut c_void, *mut c_void) -> i32>(b"ReleaseDC\0")
            else {
                return String::new();
            };
            let Ok(get_object_w) =
                gdi32.get::<unsafe extern "system" fn(*mut c_void, c_int, *mut c_void) -> c_int>(
                    b"GetObjectW\0",
                )
            else {
                return String::new();
            };
            let Ok(get_di_bits) = gdi32.get::<unsafe extern "system" fn(
                *mut c_void,
                *mut c_void,
                u32,
                u32,
                *mut c_void,
                *mut BitmapInfoHeader,
                u32,
            ) -> c_int>(b"GetDIBits\0") else {
                return String::new();
            };
            let Ok(delete_object) =
                gdi32.get::<unsafe extern "system" fn(*mut c_void) -> i32>(b"DeleteObject\0")
            else {
                return String::new();
            };

            let wide: Vec<u16> = exe_path.encode_utf16().chain(std::iter::once(0)).collect();
            let mut hicon: *mut c_void = std::ptr::null_mut();

            // Primary: ExtractIconExW directly extracts PE icon resources with zero COM dependency.
            if let Ok(extract_icon_ex) = shell32.get::<unsafe extern "system" fn(
                *const u16,
                c_int,
                *mut *mut c_void,
                *mut *mut c_void,
                u32,
            ) -> u32>(b"ExtractIconExW\0")
            {
                let mut hlarge: *mut c_void = std::ptr::null_mut();
                let mut hsmall: *mut c_void = std::ptr::null_mut();
                let count = extract_icon_ex(wide.as_ptr(), 0, &mut hlarge, &mut hsmall, 1);
                if count > 0 && count != u32::MAX {
                    if !hlarge.is_null() {
                        if !hsmall.is_null() {
                            destroy_icon(hsmall);
                        }
                        hicon = hlarge;
                    } else if !hsmall.is_null() {
                        hicon = hsmall;
                    }
                }
            }

            // Fallback: COM-guarded SHGetFileInfoW for shell-associated icons.
            if hicon.is_null() {
                let ole32 = Library::new("ole32.dll").ok();
                let com_inited = ole32.as_ref().is_some_and(|lib| {
                    lib.get::<unsafe extern "system" fn(*mut c_void, u32) -> i32>(
                        b"CoInitializeEx\0",
                    )
                    .ok()
                    .map(|co_init| {
                        let hr = co_init(
                            std::ptr::null_mut(),
                            COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE,
                        );
                        hr == 0 || hr == 1
                    })
                    .unwrap_or(false)
                });

                let mut shfi: ShFileInfoW = std::mem::zeroed();
                let mut ok = sh_get_file_info(
                    wide.as_ptr(),
                    0,
                    &mut shfi,
                    std::mem::size_of::<ShFileInfoW>() as u32,
                    SHGFI_ICON | SHGFI_LARGEICON,
                );
                if ok == 0 || shfi.hicon.is_null() {
                    ok = sh_get_file_info(
                        wide.as_ptr(),
                        0,
                        &mut shfi,
                        std::mem::size_of::<ShFileInfoW>() as u32,
                        SHGFI_ICON | SHGFI_SMALLICON,
                    );
                }
                if ok != 0 && !shfi.hicon.is_null() {
                    hicon = shfi.hicon;
                }

                if com_inited {
                    if let Some(lib) = ole32.as_ref() {
                        if let Ok(co_uninit) =
                            lib.get::<unsafe extern "system" fn()>(b"CoUninitialize\0")
                        {
                            co_uninit();
                        }
                    }
                }
            }
            if hicon.is_null() {
                return String::new();
            }

            let mut ii: IconInfo = std::mem::zeroed();
            let got_info = get_icon_info(hicon, &mut ii) != 0;
            destroy_icon(hicon);
            if !got_info {
                return String::new();
            }

            let result = (|| -> String {
                if ii.hbm_color.is_null() {
                    return String::new();
                }
                let mut bmp: Bitmap = std::mem::zeroed();
                if get_object_w(
                    ii.hbm_color,
                    std::mem::size_of::<Bitmap>() as c_int,
                    &mut bmp as *mut _ as *mut c_void,
                ) == 0
                {
                    return String::new();
                }
                let (w, h) = (bmp.bm_width, bmp.bm_height);
                if w <= 0 || h <= 0 || w > 256 || h > 256 {
                    return String::new();
                }
                let hdc = get_dc(std::ptr::null_mut());
                if hdc.is_null() {
                    return String::new();
                }
                let mut bih = BitmapInfoHeader {
                    bi_size: std::mem::size_of::<BitmapInfoHeader>() as u32,
                    bi_width: w,
                    bi_height: -h,
                    bi_planes: 1,
                    bi_bit_count: 32,
                    bi_compression: BI_RGB,
                    bi_size_image: 0,
                    bi_x_pels_per_meter: 0,
                    bi_y_pels_per_meter: 0,
                    bi_clr_used: 0,
                    bi_clr_important: 0,
                };
                let mut bgra = vec![0u8; (w as usize) * (h as usize) * 4];
                let lines = get_di_bits(
                    hdc,
                    ii.hbm_color,
                    0,
                    h as u32,
                    bgra.as_mut_ptr() as *mut c_void,
                    &mut bih,
                    DIB_RGB_COLORS,
                );
                let has_alpha = bgra.chunks_exact(4).any(|px| px[3] != 0);
                let mut mask = Vec::new();
                if !has_alpha && !ii.hbm_mask.is_null() {
                    mask.resize(bgra.len(), 0u8);
                    let mut m_bih = bih;
                    if get_di_bits(
                        hdc,
                        ii.hbm_mask,
                        0,
                        h as u32,
                        mask.as_mut_ptr() as *mut c_void,
                        &mut m_bih,
                        DIB_RGB_COLORS,
                    ) == 0
                    {
                        mask.clear();
                    }
                }
                release_dc(std::ptr::null_mut(), hdc);
                if lines == 0 {
                    return String::new();
                }
                let mut rgba = vec![0u8; bgra.len()];
                for (i, px) in bgra.chunks_exact(4).enumerate() {
                    let off = i * 4;
                    rgba[off] = px[2];
                    rgba[off + 1] = px[1];
                    rgba[off + 2] = px[0];
                    rgba[off + 3] = if has_alpha {
                        px[3]
                    } else if !mask.is_empty() && mask[off] != 0 {
                        0
                    } else {
                        255
                    };
                }
                let (out_w, out_h, out_rgba) = if w > 48 || h > 48 {
                    downscale_rgba_square(&rgba, w as u32, h as u32, 32)
                } else {
                    (w as u32, h as u32, rgba)
                };
                encode_rgba_png_data_uri(out_w, out_h, &out_rgba)
            })();

            if !ii.hbm_mask.is_null() {
                delete_object(ii.hbm_mask);
            }
            if !ii.hbm_color.is_null() {
                delete_object(ii.hbm_color);
            }
            result
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_rgba_png_and_extracts_icns() {
        let rgba = vec![255u8; 4 * 4 * 4];
        let uri = encode_rgba_png_data_uri(4, 4, &rgba);
        assert!(uri.starts_with("data:image/png;base64,"));
        let raw_png = BASE64_STD
            .decode(uri.trim_start_matches("data:image/png;base64,"))
            .unwrap();
        assert!(raw_png.starts_with(b"\x89PNG\r\n\x1a\n"));

        let mut icns = Vec::new();
        icns.extend_from_slice(b"icns");
        icns.extend_from_slice(&((8 + 8 + raw_png.len()) as u32).to_be_bytes());
        icns.extend_from_slice(b"icp5");
        icns.extend_from_slice(&((8 + raw_png.len()) as u32).to_be_bytes());
        icns.extend_from_slice(&raw_png);
        assert_eq!(extract_icns_png(&icns), Some(raw_png.as_slice()));

        let xml = "<plist><dict><key>CFBundleIconFile</key><string>AppIcon</string></dict></plist>";
        assert_eq!(
            parse_xml_plist_string(xml, "CFBundleIconFile").as_deref(),
            Some("AppIcon")
        );
    }
}
