//! Wine regedit serialization, matching Android PrefixManager.
//!
//! Delegates to `umeshu-host` so desktop and Android share one implementation.

pub(crate) use umeshu_host::wine_registry::{
    encode_utf16le_bom as encode, render_regedit_text as render,
};

#[cfg(test)]
mod tests {
    use super::*;
    use umeshu_launch::{RegistryEntry, RegistryValue};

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
            ("A", "Version", RegistryValue::Delete),
            ("A", "@", RegistryValue::Delete),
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
            "\"flags\"=dword:000081ab\r\n\"empty\"=hex(7):00,00\r\n",
            "\"Version\"=-\r\n@=-\r\n"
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
