//! 引擎识别与封包签名。名称规则仅依赖目录摘要，字节规则仅查看有界样本。

use crate::{EngineKind, EngineKind::*, VersionInfo};
use std::collections::{BTreeSet, HashSet};

type Model = (EngineKind, Option<&'static str>);

// 精确匹配文件名，避免将安装包或名称以引擎名结尾的其他程序当作引擎。
const PROGRAMS: &[(&str, Model)] = &[
    ("siglusengine.exe", (SiglusEngine, None)),
    ("krkrz.exe", (Kirikiri, Some("kirikiri_z"))),
    ("krkr2.exe", (Kirikiri, Some("kirikiri_2"))),
    ("krkr.exe", (Kirikiri, Some("kirikiri_2"))),
    ("kirikiri.exe", (Kirikiri, None)),
    ("cs2.exe", (CatSystem2, None)),
    ("bgi.exe", (Bgi, None)),
    ("reallive.exe", (RealLive, Some("real_live"))),
    ("avg32.exe", (RealLive, Some("avg32"))),
    ("yuris.exe", (YuRis, None)),
    ("system35.exe", (AliceSoft, Some("alicesoft_sys3"))),
    ("system39.exe", (AliceSoft, Some("alicesoft_sys3"))),
    ("system40.exe", (AliceSoft, Some("alicesoft_sys4"))),
    ("system50.exe", (AliceSoft, Some("alicesoft_sys5"))),
    ("livemaker.exe", (LiveMaker, None)),
    ("advhd.exe", (AdvHd, None)),
    ("malie.exe", (Malie, None)),
    ("nscripter.exe", (Nscripter, None)),
    ("onscripter.exe", (Nscripter, None)),
    ("ponscripter.exe", (Nscripter, None)),
    ("lucasystem.exe", (LucaSystem, None)),
    ("cmvs32.exe", (Cmvs, None)),
    ("cmvs64.exe", (Cmvs, None)),
    ("rpg_rt.exe", (RpgMaker, Some("rpg_maker_2000"))),
    ("tyranobuilder.exe", (Tyrano, None)),
    ("tyranoscript.exe", (Tyrano, None)),
];

fn program(name: &str) -> Option<Model> {
    PROGRAMS
        .iter()
        .find_map(|&(exe, model)| (exe == name).then_some(model))
}

/// 启发式排序使用的引擎主程序名称。
pub(crate) fn is_engine_program(name: &str) -> bool {
    program(name).is_some()
}

fn from_version(info: &VersionInfo) -> Option<Model> {
    let fields = [
        &info.product_name,
        &info.file_description,
        &info.original_filename,
    ];
    let names: Vec<_> = fields
        .into_iter()
        .flatten()
        .map(|s| {
            s.to_ascii_lowercase()
                .replace([' ', '(', ')', '-', '_'], "")
        })
        .collect();
    let contains = |tag: &str| names.iter().any(|s| s.contains(tag));
    for (tag, kind, version) in [
        ("kirikiriz", Kirikiri, Some("kirikiri_z")),
        ("krkrz", Kirikiri, Some("kirikiri_z")),
        ("吉里吉里z", Kirikiri, Some("kirikiri_z")),
        ("krkr2", Kirikiri, Some("kirikiri_2")),
        ("kirikiri2", Kirikiri, Some("kirikiri_2")),
        ("吉里吉里2", Kirikiri, Some("kirikiri_2")),
        ("siglusengine", SiglusEngine, None),
        ("livemaker", LiveMaker, None),
        ("reallive", RealLive, Some("real_live")),
        ("avg32", RealLive, Some("avg32")),
        ("lucasystem", LucaSystem, None),
        ("rpgmaker2003", RpgMaker, Some("rpg_maker_2003")),
        ("rpgツクール2003", RpgMaker, Some("rpg_maker_2003")),
        ("catsystem2", CatSystem2, None),
        ("cyberworkscsystem", CSystem, None),
        ("ethornell", Bgi, None),
        ("tyranoscript", Tyrano, None),
        ("tyranobuilder", Tyrano, None),
        ("godotengine", Godot, None),
    ] {
        if contains(tag) {
            return Some((kind, version));
        }
    }
    if info
        .company_name
        .as_deref()
        .is_some_and(|company| company.to_ascii_lowercase().contains("cyberworks"))
        && names
            .iter()
            .any(|name| matches!(name.as_str(), "csystem" | "csystem.exe"))
    {
        return Some((CSystem, None));
    }
    info.original_filename
        .as_ref()
        .and_then(|name| program(&name.to_ascii_lowercase()))
        .or_else(|| (contains("kirikiri") || contains("吉里吉里")).then_some((Kirikiri, None)))
}

fn basename(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

fn extension(name: &str) -> &str {
    name.rsplit_once('.').map_or("", |(_, ext)| ext)
}

struct Names<'a> {
    files: HashSet<&'a str>,
    extensions: HashSet<&'a str>,
    paths: &'a [String],
}

impl<'a> Names<'a> {
    fn new(paths: &'a [String]) -> Self {
        let files: HashSet<_> = paths.iter().map(|s| basename(s)).collect();
        let extensions = files.iter().map(|s| extension(s)).collect();
        Self {
            files,
            extensions,
            paths,
        }
    }

    fn has(&self, name: &str) -> bool {
        self.files.contains(name)
    }

    fn any(&self, names: &[&str]) -> bool {
        names.iter().any(|name| self.has(name))
    }

    fn ext(&self, ext: &str) -> bool {
        self.extensions.contains(ext)
    }

    fn directory(&self, name: &str) -> bool {
        self.paths
            .iter()
            .any(|p| p.split('/').rev().skip(1).any(|dir| dir == name))
    }

    fn nexas(&self) -> bool {
        self.any(&["config.pac", "script.pac", "grp.pac", "update.pac"])
    }

    fn luca(&self) -> bool {
        self.any(&["lucasystem.exe", "lucasystem.dll", "lucasystem.ini"])
            || self.directory("lucasystem")
    }

    fn by_layout(&self, memory_only: bool) -> Model {
        let has = |name| self.has(name);
        let ext = |name| self.ext(name);
        let path = |name: &str| self.paths.iter().any(|p| p == name);
        if ext("xp3") {
            (Kirikiri, None)
        } else if ext("pfs") {
            (Artemis, None)
        } else if has("sysgrp.arc") {
            (Bgi, None)
        } else if has("gameexe.ini") && (has("seen.txt") || ext("g00") || ext("nwa") || ext("ovk"))
        {
            (RealLive, Some("real_live"))
        } else if self.any(&["ysbin.ypf", "yscfg.ybn"]) || (memory_only && ext("ypf")) {
            (YuRis, None)
        } else if ext("ain") || has("sys42vm.dll") {
            (AliceSoft, Some("alicesoft_sys4"))
        } else if ext("ald") {
            (AliceSoft, Some("alicesoft_sys3"))
        } else if has("alicestart.ini") {
            (AliceSoft, None)
        } else if has("pal.dll")
            && (ext("pac") || ext("pgd") || self.any(&["script.src", "text.dat"]))
        {
            (Softpal, None)
        } else if has("live.dll")
            || ext("galx")
            || (ext("gal") && (ext("dat") || ext("ext")))
            || self
                .files
                .iter()
                .filter_map(|s| s.strip_suffix(".ext"))
                .any(|stem| self.has(&format!("{stem}.dat")))
        {
            (LiveMaker, None)
        } else if ext("hcb")
            && self.any(&["graph.bin", "voice.bin", "bgm.bin", "se.bin", "image.bin"])
        {
            (Favorite, None)
        } else if self.any(&["advhd.ini", "rio.ini"])
            || (has("rio.arc")
                && (has("chip.arc") || has("pna.arc") || ext("pna") || self.directory("pna")))
        {
            (AdvHd, None)
        } else if has("malie.ini") {
            (Malie, None)
        } else if ext("eri") && ext("mio") {
            (EntisGls, None)
        } else if self.any(&["nscript.dat", "arc.nsa", "arc.sar"]) {
            (Nscripter, None)
        } else if has("resident.dll") && (ext("gyu") || ext("rld")) {
            (ExHibit, None)
        } else if (path("files/script.pak") && path("files/cg.pak")) || (self.luca() && ext("pak"))
        {
            (LucaSystem, None)
        } else if self.directory("renpy") || (memory_only && ext("rpa")) {
            (RenPy, None)
        } else if path("js/rmmz_core.js") || path("www/js/rmmz_core.js") {
            (RpgMaker, Some("rpg_maker_mz"))
        } else if path("www/js/rpg_core.js") || path("js/rpg_core.js") {
            (RpgMaker, Some("rpg_maker_mv"))
        } else if self.directory("tyrano")
            || has("tyrano.ks")
            || (path("resources/app.asar") && self.files.iter().any(|s| s.contains("tyrano")))
        {
            (Tyrano, None)
        } else if self.paths.iter().any(|p| {
            let Some(dir) = p.strip_suffix("chakracore.dll") else {
                return false;
            };
            (dir.is_empty() || dir.ends_with('/'))
                && ["csystem.exe", "csystem.dll"]
                    .iter()
                    .any(|file| path(&format!("{dir}{file}")))
        }) {
            (CSystem, None)
        } else if memory_only {
            // 目录摘要缺少字节样本，仅接受引擎专用扩展名。共享扩展名仍需额外证据。
            [
                ("rgss3a", (RpgMaker, Some("rpg_maker_vx_ace"))),
                ("rgss2a", (RpgMaker, Some("rpg_maker_vx"))),
                ("rgssad", (RpgMaker, Some("rpg_maker_xp"))),
                ("cpz", (Cmvs, None)),
                ("mjo", (Majiro, None)),
                ("npa", (Nitroplus, None)),
                ("afa", (AliceSoft, None)),
            ]
            .into_iter()
            .find_map(|(suffix, model)| ext(suffix).then_some(model))
            .unwrap_or((GenericWindows, None))
        } else {
            (GenericWindows, None)
        }
    }
}

/// 合并程序、目录和封包证据后的识别结果。
pub(crate) struct Evidence {
    /// 唯一的主引擎。
    pub(crate) engine: EngineKind,
    /// 与主引擎匹配的版本。
    pub(crate) version: Option<String>,
    /// 所有匹配的封包格式。
    pub(crate) formats: BTreeSet<String>,
}

impl Evidence {
    // 程序标识优先于封包。其他引擎的封包仅贡献格式，避免版本串混用。
    fn record(&mut self, kind: EngineKind, version: Option<String>, tag: &str) {
        self.formats.insert(tag.to_owned());
        if self.engine == GenericWindows {
            self.engine = kind;
        }
        if self.engine == kind && self.version.is_none() {
            self.version = version;
        }
    }
}

/// 输入为小写相对文件名。纯内存调用方省略 PE 信息和封包样本。
pub(crate) fn identify(
    paths: &[String],
    primary: &str,
    info: Option<&VersionInfo>,
    samples: Option<&[Sample]>,
) -> Evidence {
    let names = Names::new(paths);
    let strong = if names.has("unityplayer.dll") {
        Some((
            if names.has("gameassembly.dll") {
                UnityIl2Cpp
            } else {
                UnityMono
            },
            None,
        ))
    } else {
        info.and_then(from_version)
            .or_else(|| program(basename(&primary.to_ascii_lowercase())))
            .or_else(|| {
                PROGRAMS
                    .iter()
                    .find_map(|&(name, model)| names.has(name).then_some(model))
            })
    };
    let (engine, version) = strong.unwrap_or((GenericWindows, None));
    let mut evidence = Evidence {
        engine,
        version: version.map(str::to_owned),
        formats: BTreeSet::new(),
    };
    for sample in samples.unwrap_or_default() {
        inspect(&names, sample, &mut evidence);
    }
    if evidence.engine == GenericWindows {
        let (kind, version) = names.by_layout(samples.is_none());
        evidence.engine = kind;
        evidence.version = version.map(str::to_owned);
    }
    // XP3 及无固定头部的传统封包可以从专用名称识别。
    for (present, tag) in [
        (names.ext("xp3"), "xp3"),
        (names.ext("ald") && evidence.engine == AliceSoft, "ald"),
        (names.has("arc.nsa"), "nsa"),
        (names.has("arc.sar"), "sar"),
        (samples.is_none() && names.ext("ypf"), "ypf"),
    ] {
        if present {
            evidence.formats.insert(tag.into());
        }
    }
    evidence
}

/// 每个样本最多包含文件开头和末尾各 64 字节。
pub(crate) struct Sample {
    /// 小写相对文件名。
    pub(crate) name: String,
    /// 文件头部样本。
    pub(crate) head: Vec<u8>,
    /// 文件尾部样本。
    pub(crate) tail: Vec<u8>,
}

/// 识别签名需要读取的区域。
#[derive(Clone, Copy)]
pub(crate) enum Region {
    /// 仅头部。
    Head,
    /// 仅尾部。
    Tail,
    /// 头部和尾部。
    Both,
}

const MAX_SAMPLES: usize = 32;

/// 同类文件按名称排序，各扩展名轮流取样，避免大量通用 .bin 挤占全部名额。
pub(crate) fn sample_plan(paths: &[String]) -> Vec<(usize, Region)> {
    use std::collections::BTreeMap;
    let mut groups = BTreeMap::new();
    for (index, path) in paths.iter().enumerate() {
        let name = basename(path);
        let ext = extension(name);
        let region = match ext {
            "pack" | "exe" => Region::Tail,
            "dat" | "ext" => Region::Both,
            "xp3" | "pfs" | "arc" | "int" | "ypf" | "mjo" | "afa" | "alk" | "lib" | "pac"
            | "noa" | "npa" | "pak" | "bin" | "cpz" | "rpa" | "rgssad" | "rgss2a" | "rgss3a"
            | "pck" | "cpk" | "afs" => Region::Head,
            _ => continue,
        };
        let (_, files) = groups
            .entry(ext)
            .or_insert_with(|| (region, BTreeSet::new()));
        let priority = !matches!(
            name,
            "ysbin.ypf" | "script.pac" | "config.pac" | "sysgrp.arc" | "script.pak"
        );
        files.insert((priority, path, index));
        if files.len() > MAX_SAMPLES {
            files.pop_last();
        }
    }
    let mut plan = Vec::new();
    while plan.len() < MAX_SAMPLES {
        let before = plan.len();
        for (region, files) in groups.values_mut() {
            if let Some((_, _, index)) = files.pop_first() {
                plan.push((index, *region));
                if plan.len() == MAX_SAMPLES {
                    break;
                }
            }
        }
        if plan.len() == before {
            break;
        }
    }
    plan
}

// 固定头部签名。与 GARbro 和 arc_unpacker 一致，旧 BGI 签名含四个空格。
struct Signature {
    ext: &'static str,
    magic: &'static [u8],
    kind: EngineKind,
    version: Option<&'static str>,
    tag: &'static str,
}

const fn signature(
    ext: &'static str,
    magic: &'static [u8],
    kind: EngineKind,
    version: Option<&'static str>,
    tag: &'static str,
) -> Signature {
    Signature {
        ext,
        magic,
        kind,
        version,
        tag,
    }
}

#[rustfmt::skip]
const SIGNATURES: &[Signature] = &[
    signature("xp3", b"XP3\r\n \n\x1a\x8bg\x01", Kirikiri, None, "xp3"),
    signature("arc", b"PackFile    ", Bgi, Some("bgi_v1"), "buriko_v1"),
    signature("arc", b"BURIKO ARC20", Bgi, Some("bgi_arc20"), "buriko_arc20"),
    signature("int", b"KIF\0", CatSystem2, None, "kif_int"),
    signature("arc", b"MajiroArcV1.000\0", Majiro, Some("majiro_1"), "majiro_arc_v1"),
    signature("arc", b"MajiroArcV2.000\0", Majiro, Some("majiro_2"), "majiro_arc_v2"),
    signature("arc", b"MajiroArcV3.000\0", Majiro, Some("majiro_3"), "majiro_arc_v3"),
    signature("mjo", b"MajiroObjX1.000", Majiro, None, "majiro_obj"),
    signature("mjo", b"MajiroObjV1.000", Majiro, None, "majiro_obj"),
    signature("alk", b"ALK0", AliceSoft, Some("alicesoft_sys3"), "alk"),
    signature("lib", b"LIBP", Malie, None, "malie_libp"),
    signature("lib", b"LIBU", Malie, None, "malie_libu"),
    signature("noa", b"Entis\x1a\0\0", EntisGls, None, "entis_noa"),
    signature("npa", b"NPA\x01\0\0\0", Nitroplus, None, "npa"),
    signature("bin", b"ESC-ARC1", Escude, Some("escude_arc1"), "esc_arc1"),
    signature("bin", b"ESC-ARC2", Escude, Some("escude_arc2"), "esc_arc2"),
    signature("rgssad", b"RGSSAD\0", RpgMaker, Some("rpg_maker_xp"), "rgssad"),
    signature("rgss2a", b"RGSSAD\0", RpgMaker, Some("rpg_maker_vx"), "rgss2a"),
    signature("rgss3a", b"RGSSAD\0", RpgMaker, Some("rpg_maker_vx_ace"), "rgss3a"),
    signature("pck", b"GDPC", Godot, None, "gdpc"),
];

fn contains(bytes: &[u8], magic: &[u8]) -> bool {
    bytes.windows(magic.len()).any(|window| window == magic)
}

fn number(bytes: &[u8], start: usize) -> Option<u32> {
    Some(u32::from_le_bytes(
        bytes.get(start..start + 4)?.try_into().ok()?,
    ))
}

fn live_maker(head: &[u8], tail: &[u8]) -> bool {
    let vf = |bytes: &[u8]| bytes.starts_with(b"vf") && matches!(number(bytes, 2), Some(100..=102));
    vf(head)
        || head.starts_with(b"vff\0")
        || head.starts_with(b"LiveMaker")
        || contains(tail, b"LiveMaker")
        || tail.windows(6).any(vf)
}

fn inspect(names: &Names<'_>, sample: &Sample, result: &mut Evidence) {
    let ext = extension(&sample.name);
    let head = sample.head.as_slice();
    let tail = sample.tail.as_slice();
    if let Some(sig) = SIGNATURES
        .iter()
        .find(|sig| sig.ext == ext && head.starts_with(sig.magic))
    {
        result.record(sig.kind, sig.version.map(str::to_owned), sig.tag);
        return;
    }
    match ext {
        "pfs" if let [b'p', b'f', digit @ b'0'..=b'9', ..] = head => {
            result.record(Artemis, None, &format!("pfs_v{}", char::from(*digit)));
        }
        "ypf" if head.starts_with(b"YPF\0") && head.len() >= 8 => {
            let version = number(head, 4).filter(|v| (100..=9999).contains(v));
            result.record(YuRis, version.map(|v| format!("yuris_{v}")), "ypf");
        }
        "pack" => {
            for v in ["1.0", "2.0", "3.0", "3.1"] {
                if contains(tail, format!("FilePackVer{v}").as_bytes()) {
                    result.record(Qlie, Some(format!("qlie_{v}")), &format!("qlie_pack_v{v}"));
                    break;
                }
            }
        }
        "afa" if head.starts_with(b"AFAH") && head.get(8..16) == Some(b"AlicArch") => {
            if let Some(v @ 1..=3) = number(head, 16) {
                result.record(
                    AliceSoft,
                    Some(format!("alicesoft_afa{v}")),
                    &format!("afa{v}"),
                );
            } else {
                result.record(AliceSoft, None, "afa");
            }
        }
        "dat" | "ext" | "exe" if live_maker(head, tail) => {
            result.record(LiveMaker, None, "livemaker_vf");
        }
        "pac" if head.starts_with(b"PAC\0") && names.nexas() => {
            result.record(Nexas, None, "nexas_pac");
        }
        "pak"
            if head.starts_with(b"PAK ")
                && (names.luca()
                    || contains(head, b"LucaSystem")
                    || result.engine == LucaSystem
                    || sample.name == "files/script.pak"
                    || sample.name == "files/cg.pak") =>
        {
            result.record(LucaSystem, None, "luca_pak");
        }
        "cpz" if let [b'C', b'P', b'Z', digit @ b'1'..=b'7', ..] = head => {
            let v = char::from(*digit);
            result.record(Cmvs, Some(format!("cmvs_cpz{v}")), &format!("cpz{v}"));
        }
        "rpa" => {
            for v in ["2.0", "3.0", "3.2", "4.0"] {
                if head.starts_with(format!("RPA-{v} ").as_bytes()) {
                    result.record(RenPy, Some(format!("renpy_{v}")), &format!("rpa_{v}"));
                    break;
                }
            }
        }
        "cpk" if head.starts_with(b"CPK ") => {
            result.formats.insert("cri_cpk".into());
        }
        "afs" if head.starts_with(b"AFS\0") => {
            result.formats.insert("cri_afs".into());
        }
        _ => {}
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn csystem_metadata_requires_corroboration() {
        let mut info = VersionInfo {
            product_name: Some("CSystem".into()),
            ..Default::default()
        };
        assert_eq!(from_version(&info), None);
        info.company_name = Some("Cyberworks".into());
        assert_eq!(from_version(&info), Some((CSystem, None)));
        info.product_name = Some("CatSystem2".into());
        assert_eq!(from_version(&info), Some((CatSystem2, None)));
        assert_eq!(
            serde_json::to_string(&CSystem).unwrap(),
            format!("\"{}\"", CSystem.as_str())
        );
    }

    #[test]
    fn sampling_is_bounded_and_independent_of_directory_order() {
        let mut paths: Vec<_> = (0..90).map(|i| format!("{i}.bin")).collect();
        paths.extend(["data.ypf".into(), "game.exe".into(), "other.txt".into()]);
        let selected = |paths: &[String]| {
            sample_plan(paths)
                .into_iter()
                .map(|(i, _)| paths[i].clone())
                .collect::<Vec<_>>()
        };
        let plan = selected(&paths);
        assert_eq!(plan.len(), 32);
        assert!(plan.iter().any(|name| name == "data.ypf"));
        assert!(!plan.iter().any(|name| name == "other.txt"));
        paths.reverse();
        assert_eq!(plan, selected(&paths));
    }
}
