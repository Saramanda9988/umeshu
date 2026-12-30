//! Read the PE RT_VERSION tree without loading icons, overlays or game archives.

use super::{TextLocale, read_pe_directory};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

fn word(bytes: &[u8], offset: usize) -> Option<u16> {
    Some(u16::from_le_bytes(
        bytes.get(offset..offset + 2)?.try_into().ok()?,
    ))
}

fn dword(bytes: &[u8], offset: usize) -> Option<u32> {
    Some(u32::from_le_bytes(
        bytes.get(offset..offset + 4)?.try_into().ok()?,
    ))
}

/// 从 PE 的 RT_VERSION 资源中读取的可选元数据。
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct VersionInfo {
    /// Translation 中首个受支持的区域。
    pub locale: Option<TextLocale>,
    /// 产品名称。
    pub product_name: Option<String>,
    /// 公司名称。
    pub company_name: Option<String>,
    /// 原始可执行文件名。
    pub original_filename: Option<String>,
    /// 文件说明。
    pub file_description: Option<String>,
    /// 文件版本字符串，保留厂商的版本格式。
    pub file_version: Option<String>,
}

/// 有界读取首个 PE 版本资源。各字段采用语言表中首个有效的非空值。
#[must_use]
pub fn read_pe_version_info(path: &Path) -> Option<VersionInfo> {
    let mut file = File::open(path).ok()?;
    let layout = read_pe_directory(&mut file, 2)?;
    let mut read_resource = |offset: u32, bytes: &mut [u8]| -> Option<()> {
        let end = offset.checked_add(bytes.len() as u32)?;
        if end > layout.directory_size {
            return None;
        }
        let rva = layout.directory_rva.checked_add(offset)?;
        let start = layout.rva_to_offset(rva)?;
        if layout.rva_to_offset(rva.checked_add(bytes.len() as u32 - 1)?)?
            != start + bytes.len() as u64 - 1
        {
            return None;
        }
        file.seek(SeekFrom::Start(start)).ok()?;
        file.read_exact(bytes).ok()
    };
    let mut offset = 0;
    for depth in 0..3 {
        let mut dir = [0; 16];
        read_resource(offset, &mut dir)?;
        let count = u32::from(word(&dir, 12)?) + u32::from(word(&dir, 14)?);
        let mut target = None;
        for i in 0..count.min(512) {
            let mut entry = [0; 8];
            read_resource(offset.checked_add(16 + i * 8)?, &mut entry)?;
            let next = dword(&entry, 4)?;
            if (depth != 0 || dword(&entry, 0)? == 16) && (next >> 31 != 0) == (depth < 2) {
                target = Some(next & 0x7fff_ffff);
                break;
            }
        }
        offset = target?;
    }
    let mut data = [0; 16];
    read_resource(offset, &mut data)?;
    let size = dword(&data, 4)?;
    if !(6..=65535).contains(&size) {
        return None;
    }
    let mut bytes = vec![0; size as usize];
    read_resource(
        dword(&data, 0)?.checked_sub(layout.directory_rva)?,
        &mut bytes,
    )?;
    parse_version_info(&bytes)
}

fn parse_version_info(bytes: &[u8]) -> Option<VersionInfo> {
    let root = Block::parse(bytes)?;
    if !root.named("VS_VERSION_INFO") {
        return None;
    }
    let mut info = VersionInfo::default();
    for group in root.children() {
        if group.named("VarFileInfo") && info.locale.is_none() {
            info.locale = group
                .children()
                .filter(|item| item.named("Translation") && !item.text)
                .flat_map(|item| item.value.chunks_exact(4))
                .take(512)
                .find_map(|pair| match word(pair, 0)? {
                    0x0804 => Some(TextLocale::SimplifiedChineseGbk),
                    0x0404 | 0x0c04 => Some(TextLocale::TraditionalChineseBig5),
                    0x0411 => Some(TextLocale::JapaneseShiftJis),
                    _ => None,
                });
        } else if group.named("StringFileInfo") {
            for table in group.children() {
                for field in table.children().filter(|field| field.text) {
                    let slot = if field.named("ProductName") {
                        &mut info.product_name
                    } else if field.named("CompanyName") {
                        &mut info.company_name
                    } else if field.named("OriginalFilename") {
                        &mut info.original_filename
                    } else if field.named("FileDescription") {
                        &mut info.file_description
                    } else if field.named("FileVersion") {
                        &mut info.file_version
                    } else {
                        continue;
                    };
                    if slot.is_none() {
                        *slot = field.string_value();
                    }
                }
            }
        }
    }
    Some(info)
}

struct Block<'a> {
    key: &'a [u8],
    value: &'a [u8],
    children: &'a [u8],
    length: usize,
    text: bool,
}

impl<'a> Block<'a> {
    fn parse(bytes: &'a [u8]) -> Option<Self> {
        let length = usize::from(word(bytes, 0)?);
        let bytes = bytes.get(..length)?;
        let key_len = bytes.get(6..)?.chunks_exact(2).position(|c| c == [0, 0])? * 2;
        let start = (8 + key_len).next_multiple_of(4);
        let units = usize::from(word(bytes, 2)?);
        let text = word(bytes, 4)? == 1;
        let end = start + if text { units * 2 } else { units };
        Some(Self {
            text,
            key: &bytes[6..6 + key_len],
            value: bytes.get(start..end)?,
            children: bytes.get(end.next_multiple_of(4)..).unwrap_or_default(),
            length,
        })
    }

    fn named(&self, name: &str) -> bool {
        self.key
            .iter()
            .copied()
            .eq(name.encode_utf16().flat_map(u16::to_le_bytes))
    }

    fn children(&self) -> impl Iterator<Item = Self> + 'a {
        let mut rest = self.children;
        std::iter::from_fn(move || {
            let child = Self::parse(rest)?;
            rest = rest
                .get(child.length.next_multiple_of(4)..)
                .unwrap_or_default();
            Some(child)
        })
        .take(512)
    }

    fn string_value(&self) -> Option<String> {
        let units = self
            .value
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .take_while(|&unit| unit != 0);
        let value = char::decode_utf16(units)
            .collect::<Result<String, _>>()
            .ok()?;
        let trimmed = value.trim();
        (!trimmed.is_empty()).then(|| trimmed.to_owned())
    }
}
