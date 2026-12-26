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

/// Follow numeric RT_VERSION, name and language entries to a bounded version block.
pub(super) fn read_locale(path: &Path) -> Option<TextLocale> {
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
    let root = Block::parse(&bytes)?;
    let var = root.named("VS_VERSION_INFO")?.child("VarFileInfo")?;
    let translation = var.child("Translation")?;
    translation
        .value
        .chunks_exact(4)
        .find_map(|pair| match word(pair, 0)? {
            0x0804 => Some(TextLocale::SimplifiedChineseGbk),
            0x0404 | 0x0c04 => Some(TextLocale::TraditionalChineseBig5),
            0x0411 => Some(TextLocale::JapaneseShiftJis),
            _ => None,
        })
}

struct Block<'a> {
    key: &'a [u8],
    value: &'a [u8],
    children: &'a [u8],
    length: usize,
}

impl<'a> Block<'a> {
    fn parse(bytes: &'a [u8]) -> Option<Self> {
        let length = usize::from(word(bytes, 0)?);
        let bytes = bytes.get(..length)?;
        let key_len = bytes.get(6..)?.chunks_exact(2).position(|c| c == [0, 0])? * 2;
        let start = (8 + key_len).next_multiple_of(4);
        let units = usize::from(word(bytes, 2)?);
        let end = start
            + if word(bytes, 4)? == 1 {
                units * 2
            } else {
                units
            };
        Some(Self {
            key: &bytes[6..6 + key_len],
            value: bytes.get(start..end)?,
            children: bytes.get(end.next_multiple_of(4)..).unwrap_or_default(),
            length,
        })
    }

    fn named(self, name: &str) -> Option<Self> {
        self.key
            .iter()
            .copied()
            .eq(name.encode_utf16().flat_map(u16::to_le_bytes))
            .then_some(self)
    }

    fn child(&self, name: &str) -> Option<Self> {
        let mut rest = self.children;
        while !rest.is_empty() {
            let child = Self::parse(rest)?;
            let len = child.length;
            if let Some(found) = child.named(name) {
                return Some(found);
            }
            rest = rest.get(len.next_multiple_of(4)..)?;
        }
        None
    }
}
