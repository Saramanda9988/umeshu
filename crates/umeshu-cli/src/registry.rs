//! Wine regedit serialization, matching Android PrefixManager.
use crate::Result;
use std::fmt::Write;
use umeshu_launch::{RegistryEntry, RegistryValue};

fn escape(value: &str) -> String {
    value.replace('\\', r"\\").replace('"', r#"\""#)
}
pub(crate) fn render(entries: &[RegistryEntry]) -> Result<String> {
    let mut groups: Vec<(&str, Vec<&RegistryEntry>)> = Vec::new();
    for entry in entries {
        if entry.path.contains(['\r', '\n', ']', '\0']) || entry.name.contains(['\r', '\n', '\0']) {
            return Err("invalid registry path or name".into());
        }
        if let Some((_, group)) = groups.iter_mut().find(|(k, _)| *k == entry.path) {
            group.push(entry);
        } else {
            groups.push((&entry.path, vec![entry]));
        }
    }
    let mut out = String::from("Windows Registry Editor Version 5.00\r\n");
    for (key, entries) in groups {
        write!(out, "\r\n[{key}]\r\n")?;
        for entry in entries {
            if entry.name == "@" {
                out.push('@');
            } else {
                write!(out, "\"{}\"", escape(&entry.name))?;
            }
            match &entry.value {
                RegistryValue::String(s) => {
                    if s.contains(['\r', '\n', '\0']) {
                        return Err("invalid registry string".into());
                    }
                    write!(out, "=\"{}\"", escape(s))?;
                }
                RegistryValue::Dword(n) => write!(out, "=dword:{n:08x}")?,
                RegistryValue::MultiSz(strings) => {
                    let mut payload = strings.join("\0");
                    if !strings.is_empty() {
                        payload.push('\0');
                    }
                    payload.push('\0');
                    out.push_str("=hex(7):");
                    for (i, byte) in payload
                        .encode_utf16()
                        .flat_map(u16::to_le_bytes)
                        .enumerate()
                    {
                        if i > 0 {
                            out.push(',');
                        }
                        write!(out, "{byte:02x}")?;
                    }
                }
            }
            out.push_str("\r\n");
        }
    }
    Ok(out)
}
pub(crate) fn encode(text: &str) -> Vec<u8> {
    std::iter::once(0xfeff)
        .chain(text.encode_utf16())
        .flat_map(u16::to_le_bytes)
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn regedit_bytes_match_android_group_order_escaping_and_terminators() {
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
        .map(|(key, name, value)| RegistryEntry {
            path: key.into(),
            name: name.into(),
            value,
        });
        let expected = concat!(
            "Windows Registry Editor Version 5.00\r\n\r\n[Z]\r\n",
            r#"@="天\\\"""#,
            "\r\n",
            r#""two\""=hex(7):41,00,00,00,2d,4e,00,00,00,00"#,
            "\r\n\r\n[A]\r\n",
            "\"flags\"=dword:000081ab\r\n\"empty\"=hex(7):00,00\r\n"
        );
        let bytes = encode(&render(&entries).unwrap());
        assert_eq!(bytes[..2], [0xff, 0xfe]);
        assert_eq!(
            bytes[2..],
            expected
                .encode_utf16()
                .flat_map(u16::to_le_bytes)
                .collect::<Vec<_>>()
        );
    }
}
