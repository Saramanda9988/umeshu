//! Wine `WINE REGISTRY Version 2` 离线注册表修补器与 `regedit` 导出工具。
//!
//! 在 `wineserver` 未启动时直接读写 prefix 下的 `system.reg`、`user.reg` 和
//! `userdef.reg`，省去多秒的 `wineserver` + `regedit.exe` 往返，同时遵循 Wine
//! `server/unicode.c:dump_strW` 的 7 位 ASCII `\xNNNN` 转义规则；并保留面向
//! `regedit.exe` 的 UTF-16LE（带 BOM）`.reg` 导出序列化能力。

use std::collections::HashSet;
use std::fmt::Write as _;
use std::fs;
use std::io::{self, Read};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use umeshu_launch::{RegistryEntry, RegistryValue};

const HEADER_SYSTEM: &str =
    "WINE REGISTRY Version 2\n;; All keys relative to \\\\Machine\n\n#arch=win64\n";
const HEADER_USER: &str =
    "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\\\\S-1-5-21-0-0-0-1000\n\n#arch=win64\n";
const HEADER_USERDEF: &str =
    "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\\\\.Default\n\n#arch=win64\n";

/// 视觉小说不需要且会拖慢每次 Wine 启动（或因模块已裁剪而加载失败）的桌面/企业后台服务。
///
/// 裁剪时仅禁用这些服务，保留 `MountMgr`、`RpcSs` 与 `nsiproxy`。
pub const DISABLED_DESKTOP_SERVICES: &[&str] = &[
    "bits",
    "eventlog",
    "http",
    "msiserver",
    "ndis",
    "plugplay",
    "samss",
    "scardsvr",
    "spooler",
    "stisvc",
    "winebth",
    "winebus",
    "winehid",
    "wineusb",
    "winexinput",
];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Hive {
    System,
    User,
    UserDef,
}

impl Hive {
    const fn file_name(self) -> &'static str {
        match self {
            Self::System => "system.reg",
            Self::User => "user.reg",
            Self::UserDef => "userdef.reg",
        }
    }

    const fn default_header(self) -> &'static str {
        match self {
            Self::System => HEADER_SYSTEM,
            Self::User => HEADER_USER,
            Self::UserDef => HEADER_USERDEF,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct HiveKey {
    hive: Hive,
    relative_path: String,
}

#[derive(Debug, Clone)]
enum Mutation {
    SetValue { name: String, value: RegistryValue },
    DeleteValue { name: String },
}

impl Mutation {
    fn name(&self) -> &str {
        match self {
            Self::SetValue { name, .. } | Self::DeleteValue { name } => name,
        }
    }
}

/// 保持首次插入顺序的轻量映射（与 Java/Kotlin `LinkedHashMap` 语义一致）。
#[derive(Clone)]
struct OrderedMap<K, V> {
    entries: Vec<(K, V)>,
}

impl<K: PartialEq, V> OrderedMap<K, V> {
    fn new() -> Self {
        Self {
            entries: Vec::new(),
        }
    }

    fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    fn insert(&mut self, key: K, value: V) {
        if let Some((_, existing)) = self.entries.iter_mut().find(|(k, _)| *k == key) {
            *existing = value;
        } else {
            self.entries.push((key, value));
        }
    }

    fn get_or_insert_with(&mut self, key: K, default: impl FnOnce() -> V) -> &mut V {
        if let Some(pos) = self.entries.iter().position(|(k, _)| *k == key) {
            &mut self.entries[pos].1
        } else {
            self.entries.push((key, default()));
            &mut self.entries.last_mut().expect("just pushed").1
        }
    }

    fn get(&self, key: &K) -> Option<&V> {
        self.entries.iter().find(|(k, _)| k == key).map(|(_, v)| v)
    }

    fn remove(&mut self, key: &K) -> Option<V> {
        self.entries
            .iter()
            .position(|(k, _)| k == key)
            .map(|pos| self.entries.remove(pos).1)
    }

    fn iter(&self) -> impl Iterator<Item = (&K, &V)> {
        self.entries.iter().map(|(k, v)| (k, v))
    }

    fn values(&self) -> impl Iterator<Item = &V> {
        self.entries.iter().map(|(_, v)| v)
    }
}

impl<K, V> IntoIterator for OrderedMap<K, V> {
    type Item = (K, V);
    type IntoIter = std::vec::IntoIter<(K, V)>;

    fn into_iter(self) -> Self::IntoIter {
        self.entries.into_iter()
    }
}

/// 将 `entries` 直接写入 prefix 下的 `system.reg`、`user.reg` 和 `userdef.reg`。
///
/// 调用期间不得有使用该 prefix 的 `wineserver` 进程。未知根键或无法路由到上述三个
/// 注册表文件的条目会被跳过。仅在需要设置值时创建缺失的注册表文件或小节。
pub fn apply_entries(prefix: &Path, entries: &[RegistryEntry]) -> io::Result<()> {
    let mutations = entries.iter().map(|entry| {
        let name = entry.name.clone();
        let mutation = match &entry.value {
            RegistryValue::Delete => Mutation::DeleteValue { name },
            value => Mutation::SetValue {
                name,
                value: value.clone(),
            },
        };
        (entry.path.as_str(), mutation)
    });
    patch_entries(prefix, mutations, true)
}

/// Delete each (full registry key path, value name) pair from an offline Wine prefix.
///
/// Missing hives, sections and values are skipped. As with [apply_entries], the
/// caller must ensure no wineserver is using this prefix.
pub fn delete_values(prefix: &Path, entries: &[(&str, &str)]) -> io::Result<()> {
    let mutations = entries
        .iter()
        .map(|&(path, name)| (path, Mutation::DeleteValue { name: name.into() }));
    patch_entries(prefix, mutations, false)
}

fn patch_entries<'a>(
    prefix: &Path,
    mutations: impl Iterator<Item = (&'a str, Mutation)>,
    create_missing_sections: bool,
) -> io::Result<()> {
    let mut by_hive: OrderedMap<Hive, OrderedMap<String, Vec<Mutation>>> = OrderedMap::new();
    for (path, mutation) in mutations {
        let Some(resolved) = resolve_hive_key(path) else {
            continue;
        };
        let sections = by_hive.get_or_insert_with(resolved.hive, OrderedMap::new);
        sections
            .get_or_insert_with(resolved.relative_path, Vec::new)
            .push(mutation);
    }
    for (hive, sections) in by_hive {
        let file = prefix.join(hive.file_name());
        patch_hive_file(
            &file,
            hive.default_header(),
            &sections,
            create_missing_sections,
        )?;
    }
    Ok(())
}

/// 在 `system.reg` 中禁用不需要的桌面后台服务（`Start = dword:00000004`），并从
/// `Software\Microsoft\Windows\CurrentVersion\Run` 移除 `winemenubuilder`。
///
/// 仅修改 `system.reg` 中已存在的服务小节，避免创建空占位键；若 `system.reg` 不存在
/// 则直接返回 `Ok(())`。
pub fn prune_desktop_services(prefix: &Path) -> io::Result<()> {
    let system_reg = prefix.join(Hive::System.file_name());
    let mut sections: OrderedMap<String, Vec<Mutation>> = OrderedMap::new();
    for control in ["CurrentControlSet", "ControlSet001"] {
        for &service in DISABLED_DESKTOP_SERVICES {
            sections.insert(
                format!(r"System\{control}\Services\{service}"),
                vec![Mutation::SetValue {
                    name: "Start".to_string(),
                    value: RegistryValue::Dword(4),
                }],
            );
        }
    }
    for key in ["Run", "RunServices"] {
        sections.insert(
            format!(r"Software\Microsoft\Windows\CurrentVersion\{key}"),
            vec![Mutation::DeleteValue {
                name: "winemenubuilder".to_string(),
            }],
        );
    }
    patch_hive_file(&system_reg, Hive::System.default_header(), &sections, false)
}

/// 将 `entries` 序列化为 `Windows Registry Editor Version 5.00` 文本格式（CRLF 换行）。
///
/// 按键路径首次出现的顺序分组；若路径、值名或字符串值包含非法控制字符（如 `\r`、`\n`、
/// `\0`，以及路径中的 `]`），返回 [`io::ErrorKind::InvalidInput`]。
pub fn render_regedit_text(entries: &[RegistryEntry]) -> io::Result<String> {
    let mut groups: Vec<(&str, Vec<&RegistryEntry>)> = Vec::new();
    for entry in entries {
        if entry.path.contains(['\r', '\n', ']', '\0']) || entry.name.contains(['\r', '\n', '\0']) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "invalid registry path or name",
            ));
        }
        if let Some((_, group)) = groups.iter_mut().find(|(k, _)| *k == entry.path) {
            group.push(entry);
        } else {
            groups.push((&entry.path, vec![entry]));
        }
    }

    let mut out = String::from("Windows Registry Editor Version 5.00\r\n");
    for (key, group_entries) in groups {
        let _ = write!(out, "\r\n[{key}]\r\n");
        for entry in group_entries {
            if entry.name == "@" {
                out.push('@');
            } else {
                let _ = write!(out, "\"{}\"", escape_regedit(&entry.name));
            }
            match &entry.value {
                RegistryValue::Delete => out.push_str("=-"),
                RegistryValue::String(s) => {
                    if s.contains(['\r', '\n', '\0']) {
                        return Err(io::Error::new(
                            io::ErrorKind::InvalidInput,
                            "invalid registry string",
                        ));
                    }
                    let _ = write!(out, "=\"{}\"", escape_regedit(s));
                }
                RegistryValue::Dword(n) => {
                    let _ = write!(out, "=dword:{n:08x}");
                }
                RegistryValue::MultiSz(strings) => {
                    out.push_str("=hex(7):");
                    write_multi_sz_hex(&mut out, strings);
                }
            }
            out.push_str("\r\n");
        }
    }
    Ok(out)
}

/// 将 `regedit` 文本编码为带 BOM（`0xFF, 0xFE`）的 UTF-16LE 字节序列。
#[must_use]
pub fn encode_utf16le_bom(text: &str) -> Vec<u8> {
    std::iter::once(0xfeffu16)
        .chain(text.encode_utf16())
        .flat_map(u16::to_le_bytes)
        .collect()
}

fn escape_regedit(value: &str) -> String {
    value.replace('\\', r"\\").replace('"', r#"\""#)
}

fn write_multi_sz_hex(out: &mut String, entries: &[String]) {
    let mut payload = entries.join("\0");
    if !entries.is_empty() {
        payload.push('\0');
    }
    payload.push('\0');
    for (i, byte) in payload
        .encode_utf16()
        .flat_map(u16::to_le_bytes)
        .enumerate()
    {
        if i > 0 {
            out.push(',');
        }
        let _ = write!(out, "{byte:02x}");
    }
}

fn resolve_hive_key(full_path: &str) -> Option<HiveKey> {
    let normalized = full_path.trim().replace('/', "\\");
    let normalized = normalized.trim_matches('\\');
    let first_sep = normalized.find('\\')?;
    if first_sep == 0 {
        return None;
    }
    let root = &normalized[..first_sep];
    let rest = &normalized[first_sep + 1..];
    if rest.is_empty() {
        return None;
    }
    if root.eq_ignore_ascii_case("HKEY_LOCAL_MACHINE") || root.eq_ignore_ascii_case("HKLM") {
        Some(HiveKey {
            hive: Hive::System,
            relative_path: rest.to_string(),
        })
    } else if root.eq_ignore_ascii_case("HKEY_CLASSES_ROOT") || root.eq_ignore_ascii_case("HKCR") {
        Some(HiveKey {
            hive: Hive::System,
            relative_path: format!("Software\\Classes\\{rest}"),
        })
    } else if root.eq_ignore_ascii_case("HKEY_CURRENT_USER") || root.eq_ignore_ascii_case("HKCU") {
        Some(HiveKey {
            hive: Hive::User,
            relative_path: rest.to_string(),
        })
    } else if root.eq_ignore_ascii_case("HKEY_USERS") || root.eq_ignore_ascii_case("HKU") {
        const DEFAULT_PREFIX: &str = ".default\\";
        if rest
            .get(..DEFAULT_PREFIX.len())
            .is_some_and(|prefix| prefix.eq_ignore_ascii_case(DEFAULT_PREFIX))
        {
            Some(HiveKey {
                hive: Hive::UserDef,
                relative_path: rest[DEFAULT_PREFIX.len()..].to_string(),
            })
        } else {
            None
        }
    } else {
        None
    }
}

/// Check an offline hive before changing any associated prefix state.
pub(crate) fn hive_exists(file: &Path) -> io::Result<bool> {
    match fs::symlink_metadata(file) {
        Ok(meta) if meta.is_file() => Ok(true),
        Ok(_) => Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!(
                "expected a regular Wine registry file at {}",
                file.display()
            ),
        )),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(err) => Err(err),
    }
}

fn patch_hive_file(
    file: &Path,
    default_header: &str,
    mutations_by_path: &OrderedMap<String, Vec<Mutation>>,
    create_missing_sections: bool,
) -> io::Result<()> {
    if mutations_by_path.is_empty() {
        return Ok(());
    }
    let exists = hive_exists(file)?;
    let existing_text = if exists {
        let mut text = String::new();
        fs::File::options()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW)
            .open(file)?
            .read_to_string(&mut text)?;
        text
    } else if create_missing_sections {
        default_header.to_string()
    } else {
        return Ok(());
    };
    let lines: Vec<&str> = existing_text
        .split('\n')
        .map(|line| line.trim_end_matches('\r'))
        .collect();

    // 规范化小写相对路径 -> (原始路径, 按插入顺序排列的值变更映射)
    let mut pending: OrderedMap<String, (String, OrderedMap<String, Mutation>)> = OrderedMap::new();
    for (path, muts) in mutations_by_path.iter() {
        let key = canonical_path(path);
        let entry = pending.get_or_insert_with(key, || (path.clone(), OrderedMap::new()));
        for m in muts {
            let value_key = canonical_value_name(m.name());
            entry.1.insert(value_key, m.clone());
        }
    }

    let mut touched_sections: HashSet<String> = HashSet::new();
    let mut out: Vec<String> = Vec::with_capacity(lines.len() + 64);
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        let Some(section_path) = parse_section_header(line) else {
            out.push(line.to_string());
            i += 1;
            continue;
        };

        let canon_section = canonical_path(&section_path);
        let Some((_, section_mutations)) = pending.get(&canon_section) else {
            out.push(line.to_string());
            i += 1;
            continue;
        };

        touched_sections.insert(canon_section);
        out.push(line.to_string());
        i += 1;

        // 收集当前小节直至下一个小节头或文件尾的所有行。
        let mut remaining = section_mutations.clone();
        let mut section_lines: Vec<String> = Vec::new();
        while i < lines.len() && parse_section_header(lines[i]).is_none() {
            // 将反斜杠续行视为同一逻辑项。
            let start_idx = i;
            let mut end_idx = i;
            while end_idx + 1 < lines.len() && lines[end_idx].ends_with('\\') {
                end_idx += 1;
            }
            let first_line = lines[start_idx];
            if let Some(parsed_name) = parse_value_name(first_line) {
                let canon_name = canonical_value_name(&parsed_name);
                if section_mutations.get(&canon_name).is_some() {
                    if let Some(Mutation::SetValue { name, value }) = remaining.remove(&canon_name)
                    {
                        section_lines.push(format_value_line(&name, &value));
                    }
                    // DeleteValue 直接丢弃原有行（含续行）。
                    i = end_idx + 1;
                    continue;
                }
            }
            for &raw in &lines[start_idx..=end_idx] {
                section_lines.push(raw.to_string());
            }
            i = end_idx + 1;
        }

        // 将本小节尚未出现的新增 SetValue 插入到尾部空行之前，保持格式整洁。
        let mut insert_at = section_lines.len();
        while insert_at > 0 && section_lines[insert_at - 1].trim().is_empty() {
            insert_at -= 1;
        }
        let additions: Vec<String> = remaining
            .values()
            .filter_map(|m| match m {
                Mutation::SetValue { name, value } => Some(format_value_line(name, value)),
                Mutation::DeleteValue { .. } => None,
            })
            .collect();
        if !additions.is_empty() {
            section_lines.splice(insert_at..insert_at, additions);
        }
        out.extend(section_lines);
    }

    if create_missing_sections {
        let now_sec = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_secs())
            .unwrap_or(0);
        for (canon_section, (orig_path, mut_map)) in pending.iter() {
            if touched_sections.contains(canon_section) {
                continue;
            }
            let set_values: Vec<(&str, &RegistryValue)> = mut_map
                .values()
                .filter_map(|m| match m {
                    Mutation::SetValue { name, value } => Some((name.as_str(), value)),
                    Mutation::DeleteValue { .. } => None,
                })
                .collect();
            if set_values.is_empty() {
                continue;
            }
            if out.last().is_some_and(|last| !last.trim().is_empty()) {
                out.push(String::new());
            }
            out.push(format!("[{}] {now_sec}", encode_wine_key_path(orig_path)));
            for (name, value) in set_values {
                out.push(format_value_line(name, value));
            }
            out.push(String::new());
        }
    }

    let mut rendered = out.join("\n");
    if !rendered.ends_with('\n') {
        rendered.push('\n');
    }
    // A missing hive starts with the default header. Deletions alone leave it unchanged.
    if existing_text == rendered {
        return Ok(());
    }
    crate::paths::write_atomic(file, rendered.as_bytes())
}

fn parse_section_header(line: &str) -> Option<String> {
    let trimmed = line.trim_start();
    if !trimmed.starts_with('[') {
        return None;
    }
    let chars: Vec<char> = trimmed.chars().collect();
    let mut i = 1;
    let mut utf16 = Vec::new();
    while i < chars.len() {
        let ch = chars[i];
        if ch == ']' {
            return Some(String::from_utf16_lossy(&utf16));
        }
        if ch == '\\' && i + 1 < chars.len() {
            i = decode_wine_escape(&chars, i + 1, &mut utf16);
        } else {
            push_char_utf16(&mut utf16, ch);
            i += 1;
        }
    }
    None
}

fn parse_value_name(line: &str) -> Option<String> {
    let trimmed = line.trim_start();
    if trimmed.is_empty() || trimmed.starts_with(';') || trimmed.starts_with('#') {
        return None;
    }
    if trimmed.starts_with("@=") {
        return Some("@".to_string());
    }
    if !trimmed.starts_with('"') {
        return None;
    }
    let chars: Vec<char> = trimmed.chars().collect();
    let mut i = 1;
    let mut utf16 = Vec::new();
    while i < chars.len() {
        let ch = chars[i];
        if ch == '"' {
            return if i + 1 < chars.len() && chars[i + 1] == '=' {
                Some(String::from_utf16_lossy(&utf16))
            } else {
                None
            };
        }
        if ch == '\\' && i + 1 < chars.len() {
            i = decode_wine_escape(&chars, i + 1, &mut utf16);
        } else {
            push_char_utf16(&mut utf16, ch);
            i += 1;
        }
    }
    None
}

fn push_char_utf16(out: &mut Vec<u16>, ch: char) {
    let mut buf = [0u16; 2];
    out.extend_from_slice(ch.encode_utf16(&mut buf));
}

fn decode_wine_escape(chars: &[char], idx: usize, out: &mut Vec<u16>) -> usize {
    let ch = chars[idx];
    match ch {
        'a' => {
            out.push(0x0007);
            idx + 1
        }
        'b' => {
            out.push(0x0008);
            idx + 1
        }
        'e' => {
            out.push(0x001b);
            idx + 1
        }
        'f' => {
            out.push(0x000c);
            idx + 1
        }
        'n' => {
            out.push(u16::from(b'\n'));
            idx + 1
        }
        'r' => {
            out.push(u16::from(b'\r'));
            idx + 1
        }
        't' => {
            out.push(u16::from(b'\t'));
            idx + 1
        }
        'v' => {
            out.push(0x000b);
            idx + 1
        }
        'x' => {
            let mut pos = idx + 1;
            let mut value: u16 = 0;
            let mut digits = 0;
            while pos < chars.len() && digits < 4 {
                let Some(d) = chars[pos].to_digit(16) else {
                    break;
                };
                value = (value << 4) | (d as u16);
                pos += 1;
                digits += 1;
            }
            if digits == 0 {
                out.push(u16::from(b'x'));
                idx + 1
            } else {
                out.push(value);
                pos
            }
        }
        '0'..='7' => {
            let mut pos = idx;
            let mut value: u16 = 0;
            let mut digits = 0;
            while pos < chars.len() && digits < 3 && matches!(chars[pos], '0'..='7') {
                value = (value << 3) | ((chars[pos] as u16) - u16::from(b'0'));
                pos += 1;
                digits += 1;
            }
            out.push(value);
            pos
        }
        _ => {
            push_char_utf16(out, ch);
            idx + 1
        }
    }
}

pub(crate) fn encode_wine_string(value: &str, escape_brackets: bool) -> String {
    let mut out = String::with_capacity(value.len() + 16);
    for unit in value.encode_utf16() {
        match unit {
            u if u > 127 => {
                let _ = write!(out, "\\x{u:04x}");
            }
            0x5c => out.push_str("\\\\"),
            0x22 if !escape_brackets => out.push_str("\\\""),
            0x5b | 0x5d if escape_brackets => {
                out.push('\\');
                out.push(char::from(unit as u8));
            }
            0x0a => out.push_str("\\n"),
            0x0d => out.push_str("\\r"),
            0x09 => out.push_str("\\t"),
            u if u < 32 => {
                let _ = write!(out, "\\{u:03o}");
            }
            u => out.push(char::from(u as u8)),
        }
    }
    out
}

fn encode_wine_key_path(relative_path: &str) -> String {
    relative_path
        .split('\\')
        .map(|segment| encode_wine_string(segment, true))
        .collect::<Vec<_>>()
        .join("\\\\")
}

fn format_value_line(name: &str, value: &RegistryValue) -> String {
    let lhs = if name == "@" {
        "@".to_string()
    } else {
        format!("\"{}\"", encode_wine_string(name, false))
    };
    match value {
        RegistryValue::Delete => unreachable!("deletions use Mutation::DeleteValue"),
        RegistryValue::String(s) => format!("{lhs}=\"{}\"", encode_wine_string(s, false)),
        RegistryValue::Dword(n) => format!("{lhs}=dword:{n:08x}"),
        RegistryValue::MultiSz(entries) => {
            let mut out = format!("{lhs}=hex(7):");
            write_multi_sz_hex(&mut out, entries);
            out
        }
    }
}

fn canonical_path(path: &str) -> String {
    path.trim()
        .replace('/', "\\")
        .trim_matches('\\')
        .to_lowercase()
}

fn canonical_value_name(name: &str) -> String {
    if name == "@" {
        "@".to_string()
    } else {
        name.to_lowercase()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static COUNTER: AtomicUsize = AtomicUsize::new(0);

    struct TempDir {
        path: PathBuf,
    }

    impl TempDir {
        fn new() -> Self {
            let n = COUNTER.fetch_add(1, Ordering::Relaxed);
            let path = std::env::temp_dir().join(format!(
                "umeshu-wine-registry-test-{}-{n}",
                std::process::id()
            ));
            let _ = fs::remove_dir_all(&path);
            fs::create_dir_all(&path).unwrap();
            Self { path }
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.path);
        }
    }

    fn entry(path: &str, name: &str, value: RegistryValue) -> RegistryEntry {
        RegistryEntry {
            path: path.to_string(),
            name: name.to_string(),
            value,
        }
    }

    #[test]
    fn disabled_desktop_services_matches_expected_fifteen() {
        assert_eq!(
            DISABLED_DESKTOP_SERVICES,
            &[
                "bits",
                "eventlog",
                "http",
                "msiserver",
                "ndis",
                "plugplay",
                "samss",
                "scardsvr",
                "spooler",
                "stisvc",
                "winebth",
                "winebus",
                "winehid",
                "wineusb",
                "winexinput",
            ]
        );
    }

    #[test]
    fn delete_entries_skip_missing_hives_and_sections() {
        let dir = TempDir::new();
        let hive = dir.path.join("user.reg");
        let delete = entry(r"HKCU\Software\Wine", "Version", RegistryValue::Delete);
        let default = entry(r"HKCU\Software\Wine", "@", RegistryValue::Delete);
        let deletes = [delete.clone(), default];
        apply_entries(&dir.path, &deletes).unwrap();
        assert!(!hive.exists());
        assert!(
            render_regedit_text(&deletes)
                .unwrap()
                .ends_with("\"Version\"=-\r\n@=-\r\n")
        );

        let other = entry(r"HKCU\Software\Other", "Keep", RegistryValue::Dword(1));
        apply_entries(&dir.path, &[delete, other]).unwrap();
        let text = fs::read_to_string(&hive).unwrap();
        assert!(!text.contains("[Software\\\\Wine]"));
        assert!(text.contains("\"Keep\"=dword:00000001"));
        apply_entries(&dir.path, &deletes).unwrap();
        assert_eq!(fs::read_to_string(&hive).unwrap(), text);
    }

    #[test]
    fn automatic_windows_version_removes_previous_prefix_value() {
        use umeshu_launch::{DeviceCaps, plan};
        use umeshu_profile::{GameFacts, GameSettings};

        let facts: GameFacts = serde_json::from_value(serde_json::json!({
            "primary_executable": "game.exe", "arch": "x86", "engine": "kirikiri",
            "detected_locale": "ja_jp_sjis", "recommended_graphics": "gdi_dirty_surface"
        }))
        .unwrap();
        let make_plan = |windows_version| {
            let settings = GameSettings {
                windows_version,
                ..Default::default()
            };
            plan(&facts, &settings, &DeviceCaps::default()).unwrap()
        };
        let dir = TempDir::new();
        let hive = dir.path.join("user.reg");
        let win7 = make_plan(Some("win7".into()));
        for version in [Some("auto".into()), None] {
            apply_entries(&dir.path, &win7.registry).unwrap();
            assert!(
                fs::read_to_string(&hive)
                    .unwrap()
                    .contains("\"Version\"=\"win7\"")
            );
            let reset = make_plan(version);
            assert_ne!(win7.font_stamp_key, reset.font_stamp_key);
            let regedit = render_regedit_text(&reset.registry).unwrap();
            assert!(regedit.contains("[HKEY_CURRENT_USER\\Software\\Wine]\r\n\"Version\"=-\r\n"));
            apply_entries(&dir.path, &reset.registry).unwrap();
            let updated = fs::read_to_string(&hive).unwrap();
            assert!(!updated.contains("\"Version\"="));
            assert!(updated.contains("\"LocaleName\"=\"ja-JP\""));
        }
    }

    #[test]
    fn delete_values_skips_missing_hives_and_removes_continuations() {
        let dir = TempDir::new();
        let hive = dir.path.join("system.reg");
        fs::write(
            &hive,
            concat!(
                "[Software\\\\Test] 1\n",
                "\"Remove\"=hex:41,\\\n  00,00\n",
                "\"remove\"=\"duplicate\"\n",
                "\"Keep\"=\"value\"\n",
            ),
        )
        .unwrap();
        let pairs = [
            (r"HKLM\Software\Test", "REMOVE"),
            (r"HKLM\Software\Missing", "Remove"),
            (r"HKCU\Software\Test", "Remove"),
            (r"HKU\.Default\Test", "Remove"),
        ];
        delete_values(&dir.path, &pairs).unwrap();
        assert_eq!(
            fs::read_to_string(&hive).unwrap(),
            "[Software\\\\Test] 1\n\"Keep\"=\"value\"\n"
        );
        assert!(!dir.path.join("user.reg").exists());
        assert!(!dir.path.join("userdef.reg").exists());
    }

    #[test]
    fn registry_mutations_refuse_symlinked_hives() {
        let dir = TempDir::new();
        let hive = dir.path.join("system.reg");
        let target = dir.path.join("original");
        std::os::unix::fs::symlink(&target, &hive).unwrap();
        for contents in [None, Some("[Test] 1\n\"Name\"=\"keep\"\n")] {
            if let Some(text) = contents {
                fs::write(&target, text).unwrap();
            }
            assert!(delete_values(&dir.path, &[(r"HKLM\Test", "Name")]).is_err());
            let entries = [entry(r"HKLM\Test", "Name", RegistryValue::Dword(1))];
            assert!(apply_entries(&dir.path, &entries).is_err());
            assert_eq!(fs::read_link(&hive).unwrap(), target);
            assert_eq!(fs::read_to_string(&target).ok().as_deref(), contents);
        }
    }

    #[test]
    fn identical_apply_keeps_original_hive_inode() {
        use std::os::unix::fs::MetadataExt;

        let dir = TempDir::new();
        let entries = [entry(
            r"HKLM\Software\Test",
            "Flag",
            RegistryValue::Dword(1),
        )];
        let hive = dir.path.join("system.reg");
        apply_entries(&dir.path, &entries).unwrap();
        let original = fs::read(&hive).unwrap();
        let crlf = String::from_utf8(original.clone())
            .unwrap()
            .replace('\n', "\r\n");
        fs::write(&hive, crlf).unwrap();
        apply_entries(&dir.path, &entries).unwrap();
        assert_eq!(fs::read(&hive).unwrap(), original);
        let inode = hive.metadata().unwrap().ino();
        apply_entries(&dir.path, &entries).unwrap();
        delete_values(&dir.path, &[(r"HKLM\Software\Test", "Absent")]).unwrap();
        assert_eq!(fs::read(&hive).unwrap(), original);
        assert_eq!(hive.metadata().unwrap().ino(), inode);
    }

    #[test]
    fn apply_entries_creates_missing_hives_and_routes_roots() {
        let dir = TempDir::new();
        let entries = vec![
            entry(
                r"HKEY_LOCAL_MACHINE\Software\Umeshu",
                "Version",
                RegistryValue::Dword(0x8000_0001),
            ),
            entry(r"HKCR\.vn", "@", RegistryValue::String("VNFile".into())),
            entry(
                r"HKEY_CURRENT_USER/Software/Wine/Drivers/",
                "Graphics",
                RegistryValue::String("android".into()),
            ),
            entry(
                r"HKU\.Default\Control Panel\Desktop",
                "FontSmoothing",
                RegistryValue::String("2".into()),
            ),
            // 非 .Default 的 HKU 与未知根键应被忽略。
            entry(
                r"HKU\S-1-5-21-999\Software\Ignored",
                "Skip",
                RegistryValue::Dword(1),
            ),
            entry(r"UNKNOWN\Foo", "Skip", RegistryValue::Dword(1)),
        ];

        apply_entries(&dir.path, &entries).unwrap();

        let system = fs::read_to_string(dir.path.join("system.reg")).unwrap();
        assert!(system.starts_with(HEADER_SYSTEM));
        assert!(system.contains("[Software\\\\Umeshu] "));
        assert!(system.contains("\"Version\"=dword:80000001\n"));
        assert!(system.contains("[Software\\\\Classes\\\\.vn] "));
        assert!(system.contains("@=\"VNFile\"\n"));
        assert!(!system.contains("Skip"));

        let user = fs::read_to_string(dir.path.join("user.reg")).unwrap();
        assert!(user.starts_with(HEADER_USER));
        assert!(user.contains("[Software\\\\Wine\\\\Drivers] "));
        assert!(user.contains("\"Graphics\"=\"android\"\n"));

        let userdef = fs::read_to_string(dir.path.join("userdef.reg")).unwrap();
        assert!(userdef.starts_with(HEADER_USERDEF));
        assert!(userdef.contains("[Control Panel\\\\Desktop] "));
        assert!(userdef.contains("\"FontSmoothing\"=\"2\"\n"));
    }

    #[test]
    fn apply_entries_updates_in_place_preserving_comments_order_and_continuations() {
        let dir = TempDir::new();
        let initial = concat!(
            "WINE REGISTRY Version 2\n",
            ";; All keys relative to \\\\User\\\\S-1-5-21-0-0-0-1000\n\n",
            "#arch=win64\n\n",
            "[Software\\\\Wine\\\\Fonts\\\\SystemLink] 1700000000\n",
            "#time=1da000000000000\n",
            "; keep this comment\n",
            "\"KeepMulti\"=hex(7):41,00,\\\n",
            "  00,00,00,00\n",
            "\"ReplaceMe\"=hex(7):42,00,\\\n",
            "  43,00,00,00,00,00\n",
            "@=\"OldDefault\"\n",
            "\n",
            "[Software\\\\Untouched] 1700000001\n",
            "\"StillHere\"=\"Yes\"\n",
        );
        fs::write(dir.path.join("user.reg"), initial).unwrap();

        let entries = vec![
            entry(
                r"HKCU\software\wine\fonts\systemlink",
                "replaceme",
                RegistryValue::MultiSz(vec!["A".into(), "中".into()]),
            ),
            entry(
                r"HKCU\Software\Wine\Fonts\SystemLink",
                "@",
                RegistryValue::String("NewDefault".into()),
            ),
            entry(
                r"HKCU\Software\Wine\Fonts\SystemLink",
                "AddedLast",
                RegistryValue::MultiSz(vec![]),
            ),
        ];

        apply_entries(&dir.path, &entries).unwrap();
        let patched = fs::read_to_string(dir.path.join("user.reg")).unwrap();

        let expected = concat!(
            "WINE REGISTRY Version 2\n",
            ";; All keys relative to \\\\User\\\\S-1-5-21-0-0-0-1000\n\n",
            "#arch=win64\n\n",
            "[Software\\\\Wine\\\\Fonts\\\\SystemLink] 1700000000\n",
            "#time=1da000000000000\n",
            "; keep this comment\n",
            "\"KeepMulti\"=hex(7):41,00,\\\n",
            "  00,00,00,00\n",
            "\"replaceme\"=hex(7):41,00,00,00,2d,4e,00,00,00,00\n",
            "@=\"NewDefault\"\n",
            "\"AddedLast\"=hex(7):00,00\n",
            "\n",
            "[Software\\\\Untouched] 1700000001\n",
            "\"StillHere\"=\"Yes\"\n",
        );
        assert_eq!(patched, expected);
    }

    #[test]
    fn apply_entries_handles_unicode_and_octal_escapes() {
        let dir = TempDir::new();
        // 既有文件使用 Wine 的 \xNNNN 转义保存 CJK 小节名与值名。
        let initial = concat!(
            "WINE REGISTRY Version 2\n\n",
            "[Software\\\\Wine\\\\\\x65e5\\x672c\\\\My\\[App\\]] 100\n",
            "\"\\xff2d\\xff33 \\x30b4\\x30b7\\x30c3\\x30af\"=\"OldFont\"\n",
        );
        fs::write(dir.path.join("user.reg"), initial).unwrap();

        let entries = vec![
            entry(
                r"HKCU\Software\Wine\日本\My[App]",
                "ＭＳ ゴシック",
                RegistryValue::String("Noto \"CJK\"\\Regular\t\x07".into()),
            ),
            entry(
                r"HKCU\Software\新[键]",
                "Emoji",
                RegistryValue::String("𝄞".into()),
            ),
        ];

        apply_entries(&dir.path, &entries).unwrap();
        let patched = fs::read_to_string(dir.path.join("user.reg")).unwrap();

        // 原小节内命中 \xNNNN 值名并原地更新。
        assert!(patched.contains(
            "\"\\xff2d\\xff33 \\x30b4\\x30b7\\x30c3\\x30af\"=\"Noto \\\"CJK\\\"\\\\Regular\\t\\007\"\n"
        ));
        assert!(!patched.contains("OldFont"));
        // 新建小节对非 ASCII 与方括号按 Wine 规则转义，非 BMP 字符编码为 UTF-16 代理对。
        assert!(patched.contains("[Software\\\\\\x65b0\\[\\x952e\\]] "));
        assert!(patched.contains("\"Emoji\"=\"\\xd834\\xdd1e\"\n"));

        // 验证 parse_section_header 与 parse_value_name 往返解析一致。
        assert_eq!(
            parse_section_header(r"[Software\\\x65b0\[\x952e\]] 12345").as_deref(),
            Some(r"Software\新[键]")
        );
        assert_eq!(
            parse_value_name(r#""\xd834\xdd1e\007\n"="val""#).as_deref(),
            Some("𝄞\x07\n")
        );
    }

    #[test]
    fn prune_desktop_services_disables_only_existing_and_removes_winemenubuilder() {
        let dir = TempDir::new();

        // system.reg 不存在时应为空操作，不创建文件。
        prune_desktop_services(&dir.path).unwrap();
        assert!(!dir.path.join("system.reg").exists());

        let initial = concat!(
            "WINE REGISTRY Version 2\n",
            ";; All keys relative to \\\\Machine\n\n",
            "#arch=win64\n\n",
            "[System\\\\CurrentControlSet\\\\Services\\\\Spooler] 1700000000\n",
            "\"Start\"=dword:00000002\n",
            "\"Type\"=dword:00000010\n\n",
            "[System\\\\CurrentControlSet\\\\Services\\\\winebus] 1700000000\n",
            "\"Type\"=dword:00000001\n\n",
            "[System\\\\CurrentControlSet\\\\Services\\\\MountMgr] 1700000000\n",
            "\"Start\"=dword:00000002\n\n",
            "[System\\\\CurrentControlSet\\\\Services\\\\RpcSs] 1700000000\n",
            "\"Start\"=dword:00000002\n\n",
            "[Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Run] 1700000000\n",
            "\"Winemenubuilder\"=\"C:\\\\windows\\\\system32\\\\winemenubuilder.exe -a -r\"\n",
            "\"KeepApp\"=\"C:\\\\keep.exe\"\n",
        );
        fs::write(dir.path.join("system.reg"), initial).unwrap();

        prune_desktop_services(&dir.path).unwrap();
        let patched = fs::read_to_string(dir.path.join("system.reg")).unwrap();

        // Spooler 已有 Start 被原地改为 4，winebus 新增 Start = 4。
        assert!(patched.contains(
            "[System\\\\CurrentControlSet\\\\Services\\\\Spooler] 1700000000\n\"Start\"=dword:00000004\n\"Type\"=dword:00000010\n"
        ));
        assert!(patched.contains(
            "[System\\\\CurrentControlSet\\\\Services\\\\winebus] 1700000000\n\"Type\"=dword:00000001\n\"Start\"=dword:00000004\n"
        ));
        // 未出现的服务（如 bits、http）不应新建空小节。
        assert!(!patched.contains("Services\\\\bits"));
        assert!(!patched.contains("Services\\\\http"));
        // MountMgr 与 RpcSs 保持原样。
        assert!(patched.contains(
            "[System\\\\CurrentControlSet\\\\Services\\\\MountMgr] 1700000000\n\"Start\"=dword:00000002\n"
        ));
        assert!(patched.contains(
            "[System\\\\CurrentControlSet\\\\Services\\\\RpcSs] 1700000000\n\"Start\"=dword:00000002\n"
        ));
        // winemenubuilder 被删除，Run 中其他项保留。
        assert!(!patched.to_ascii_lowercase().contains("winemenubuilder"));
        assert!(patched.contains("\"KeepApp\"=\"C:\\\\keep.exe\"\n"));
    }

    #[test]
    fn regedit_bytes_match_cli_and_android_vectors() {
        let entries = [
            ("Z", "@", RegistryValue::String("天\\\"".into())),
            ("A", "flags", RegistryValue::Dword(0x81ab)),
            (
                "Z",
                "two\"",
                RegistryValue::MultiSz(vec!["A".into(), "中".into()]),
            ),
            ("A", "empty", RegistryValue::MultiSz(vec![])),
        ]
        .map(|(key, name, value)| entry(key, name, value));

        let expected = concat!(
            "Windows Registry Editor Version 5.00\r\n\r\n[Z]\r\n",
            r#"@="天\\\"""#,
            "\r\n",
            r#""two\""=hex(7):41,00,00,00,2d,4e,00,00,00,00"#,
            "\r\n\r\n[A]\r\n",
            "\"flags\"=dword:000081ab\r\n\"empty\"=hex(7):00,00\r\n"
        );
        let text = render_regedit_text(&entries).unwrap();
        assert_eq!(text, expected);

        let bytes = encode_utf16le_bom(&text);
        assert_eq!(bytes[..2], [0xff, 0xfe]);
        assert_eq!(
            bytes[2..],
            expected
                .encode_utf16()
                .flat_map(u16::to_le_bytes)
                .collect::<Vec<_>>()
        );
    }

    #[test]
    fn render_regedit_text_rejects_invalid_characters() {
        let bad_path = [entry("HKCU\\Bad]Path", "k", RegistryValue::Dword(1))];
        assert_eq!(
            render_regedit_text(&bad_path).unwrap_err().kind(),
            io::ErrorKind::InvalidInput
        );

        let bad_name = [entry("HKCU\\Good", "bad\nname", RegistryValue::Dword(1))];
        assert_eq!(
            render_regedit_text(&bad_name).unwrap_err().kind(),
            io::ErrorKind::InvalidInput
        );

        let bad_value = [entry(
            "HKCU\\Good",
            "k",
            RegistryValue::String("line1\r\nline2".into()),
        )];
        assert_eq!(
            render_regedit_text(&bad_value).unwrap_err().kind(),
            io::ErrorKind::InvalidInput
        );
    }
}
