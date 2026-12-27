//! 游戏指纹识别、版本化事实对象与用户启动设置。
//!
//! 本 crate 将目录扫描得到的只读事实（[`GameFacts`]）与用户可编辑设置（[`GameSettings`]）
//! 明确拆分，并提供旧版 `LaunchProfile` JSON 的无损迁移能力（[`migrate_legacy_profile_json`]）。
//!
//! 只做纯计算与文件读取，不依赖 Android，可在桌面环境直接运行单元测试。

mod detect;
mod migrate;
mod types;

pub use detect::{
    build_facts_from_entries, detect_facts, parse_pe_arch, parse_pe_import_dlls,
    prefers_opengl_vulkan,
};
pub use migrate::migrate_legacy_profile_json;
pub use types::{
    AudioDriver, BundledConfigs, EngineKind, ExecutableArch, ExecutableCandidate, FastForwardMode,
    FontSmoothing, GameFacts, GameSettings, GraphicsOverride, GraphicsPath, MigratedProfile,
    Orientation, PROFILE_SCHEMA_VERSION, ProfileError, Resolution, ScalingMode, ScannedEntry,
    TextLocale, TouchMode, TriState, UpscalerMode, WindowMode,
};

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::path::PathBuf;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn fake_pe_header(machine: u16) -> Vec<u8> {
        let mut buf = vec![0u8; 0x100];
        buf[0..2].copy_from_slice(b"MZ");
        buf[0x3c..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        buf[0x80..0x84].copy_from_slice(b"PE\0\0");
        buf[0x84..0x86].copy_from_slice(&machine.to_le_bytes());
        buf
    }

    fn temp_test_dir(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .expect("system clock")
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "umeshu-profile-{tag}-{}-{nanos}",
            std::process::id()
        ));
        fs::create_dir_all(&dir).expect("create temp test dir");
        dir
    }

    #[test]
    fn upscaler_modes_round_trip_and_describe_the_filter() {
        assert_eq!(UpscalerMode::default(), UpscalerMode::Off);
        for (mode, name, raw, scale, radius, tiles) in [
            (UpscalerMode::Off, "off", 0, 1, 0, 0),
            (UpscalerMode::Fsr1, "fsr1", 1, 2, 2, 1),
            (UpscalerMode::Anime4kFast, "anime4k_fast", 2, 2, 6, 1),
        ] {
            let json = serde_json::to_value(mode).unwrap();
            assert_eq!(json, name);
            assert_eq!(serde_json::from_value::<UpscalerMode>(json).unwrap(), mode);
            assert_eq!(mode.as_str(), name);
            assert_eq!(mode.to_raw(), raw);
            assert_eq!(UpscalerMode::from_raw(raw), Some(mode));
            assert_eq!(mode.scale_factor(), scale);
            assert_eq!(mode.receptive_field_px(), radius);
            assert_eq!(mode.expand_radius_tiles(), tiles);
        }
        assert_eq!(UpscalerMode::from_raw(3), None);
        assert_eq!(UpscalerMode::from_raw(u32::MAX), None);
    }

    #[test]
    fn parses_pe32_and_pe64_headers() {
        assert_eq!(
            parse_pe_arch(&fake_pe_header(0x014c)),
            Some(ExecutableArch::X86)
        );
        assert_eq!(
            parse_pe_arch(&fake_pe_header(0x8664)),
            Some(ExecutableArch::X64)
        );
        assert_eq!(parse_pe_arch(&fake_pe_header(0xaa64)), None);
        assert_eq!(parse_pe_arch(b"not a pe"), None);
        assert_eq!(parse_pe_arch(&fake_pe_header(0x014c)[..0x20]), None);
    }

    #[test]
    fn text_locale_wire_names_and_codepages() {
        assert_eq!(TextLocale::JapaneseShiftJis.wine_lc_all(), "ja_JP.UTF-8");
        assert_eq!(TextLocale::JapaneseShiftJis.codepage(), 932);
        assert_eq!(
            serde_json::to_string(&TextLocale::JapaneseShiftJis).unwrap(),
            "\"ja_jp_sjis\""
        );

        assert_eq!(
            TextLocale::SimplifiedChineseGbk.wine_lc_all(),
            "zh_CN.UTF-8"
        );
        assert_eq!(TextLocale::SimplifiedChineseGbk.codepage(), 936);
        assert_eq!(
            serde_json::to_string(&TextLocale::SimplifiedChineseGbk).unwrap(),
            "\"zh_cn_gbk\""
        );

        assert_eq!(
            TextLocale::TraditionalChineseBig5.wine_lc_all(),
            "zh_TW.UTF-8"
        );
        assert_eq!(TextLocale::TraditionalChineseBig5.codepage(), 950);
        assert_eq!(
            serde_json::to_string(&TextLocale::TraditionalChineseBig5).unwrap(),
            "\"zh_tw_big5\""
        );

        assert_eq!(TextLocale::Utf8.wine_lc_all(), "en_US.UTF-8");
        assert_eq!(TextLocale::Utf8.codepage(), 65001);
        assert_eq!(serde_json::to_string(&TextLocale::Utf8).unwrap(), "\"utf8\"");
    }

    #[test]
    fn detects_kirikiri_cn_patch_and_separates_proxy_from_backend() {
        let entries = vec![
            ScannedEntry {
                rel_path: "game.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "game_chs.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "unins000.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "data.xp3".to_string(),
                pe_arch: None,
            },
            ScannedEntry {
                rel_path: "version.dll".to_string(),
                pe_arch: None,
            },
        ];

        let facts = build_facts_from_entries(&entries).expect("facts should resolve");
        assert_eq!(facts.schema_version, PROFILE_SCHEMA_VERSION);
        assert_eq!(facts.primary_executable, "game_chs.exe");
        assert_eq!(facts.executables.len(), 2);
        assert_eq!(facts.executables[0].rel_path, "game_chs.exe");
        assert_eq!(facts.executables[1].rel_path, "game.exe");
        assert_eq!(facts.arch, ExecutableArch::X86);
        assert_eq!(facts.engine, EngineKind::Kirikiri);
        assert_eq!(facts.detected_locale, TextLocale::SimplifiedChineseGbk);
        assert_eq!(facts.recommended_graphics, GraphicsPath::CncDdraw);
        // 仅包含根目录真实存在的代理 DLL，绝不自动注入 ddraw
        assert_eq!(facts.proxy_dlls, vec!["version"]);
    }

    #[test]
    fn detects_traditional_chinese_cues() {
        for (exe, extra) in [
            ("Game_CHT.exe", "data.xp3"),
            ("Game_TW.exe", "data.xp3"),
            ("Game_big5.exe", "data.xp3"),
            ("Game.exe", "patch_tchinese.xp3"),
        ] {
            let entries = vec![
                ScannedEntry {
                    rel_path: exe.to_string(),
                    pe_arch: Some(ExecutableArch::X86),
                },
                ScannedEntry {
                    rel_path: extra.to_string(),
                    pe_arch: None,
                },
            ];
            let facts = build_facts_from_entries(&entries).expect("facts should resolve");
            assert_eq!(
                facts.detected_locale,
                TextLocale::TraditionalChineseBig5,
                "failed for ({exe}, {extra})"
            );
        }
    }

    #[test]
    fn detects_simplified_chinese_from_gbk_only_executable_names() {
        for (exe, expected) in [
            ("黄昏时的境界线.exe", TextLocale::SimplifiedChineseGbk),
            ("时钟机关的Ley-line.exe", TextLocale::SimplifiedChineseGbk),
            ("bin/樱之诗.exe", TextLocale::SimplifiedChineseGbk),
            ("你的名字.exe", TextLocale::SimplifiedChineseGbk),
            ("黄昏時の境界線.exe", TextLocale::JapaneseShiftJis),
            ("白詰草話.exe", TextLocale::JapaneseShiftJis),
            ("装甲悪鬼村正.exe", TextLocale::JapaneseShiftJis),
            ("黃昏時的境界線.exe", TextLocale::JapaneseShiftJis),
            ("說謊.exe", TextLocale::JapaneseShiftJis),
            ("Game_chs.exe", TextLocale::SimplifiedChineseGbk),
            ("Game_cht.exe", TextLocale::TraditionalChineseBig5),
            ("黄昏时的境界线_cht.exe", TextLocale::TraditionalChineseBig5),
            ("时之あ.exe", TextLocale::JapaneseShiftJis),
        ] {
            let entries = vec![
                ScannedEntry {
                    rel_path: exe.to_string(),
                    pe_arch: Some(ExecutableArch::X86),
                },
                ScannedEntry {
                    rel_path: "data.xp3".to_string(),
                    pe_arch: None,
                },
            ];
            let facts = build_facts_from_entries(&entries).expect("facts should resolve");
            assert_eq!(facts.detected_locale, expected, "failed for {exe}");
        }

        // 目录级 cht/chs 线索在无 GBK 独有字时仍生效，在有 GBK 独有字时后于主程序名判定
        let gbk_exe_with_tc_dir = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "黄昏时的境界线.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "patch_tchinese.xp3".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(
            gbk_exe_with_tc_dir.detected_locale,
            TextLocale::SimplifiedChineseGbk
        );

        let kana_exe_with_sc_dir = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "黄昏時の境界線.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "patch_chs.xp3".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(
            kana_exe_with_sc_dir.detected_locale,
            TextLocale::SimplifiedChineseGbk
        );

        // 确认日文汉字不在 GBK 独有简体字集合内
        for jp_only in ["時", "線", "話", "詰", "黒", "亜", "桜"] {
            let facts = build_facts_from_entries(&[ScannedEntry {
                rel_path: format!("{jp_only}.exe"),
                pe_arch: Some(ExecutableArch::X86),
            }])
            .unwrap();
            assert_eq!(
                facts.detected_locale,
                TextLocale::JapaneseShiftJis,
                "false positive on {jp_only}"
            );
        }
    }

    #[test]
    fn detects_all_supported_engines_and_graphics_paths() {
        // Unity IL2CPP
        let unity_il2cpp = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "WitchTrial.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "UnityCrashHandler64.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "UnityPlayer.dll".to_string(),
                pe_arch: None,
            },
            ScannedEntry {
                rel_path: "GameAssembly.dll".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(unity_il2cpp.engine, EngineKind::UnityIl2Cpp);
        assert_eq!(unity_il2cpp.detected_locale, TextLocale::Utf8);
        assert_eq!(unity_il2cpp.recommended_graphics, GraphicsPath::DxvkVulkan);
        assert!(unity_il2cpp.proxy_dlls.is_empty());

        // Unity Mono
        let unity_mono = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "MonoGame.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "UnityPlayer.dll".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(unity_mono.engine, EngineKind::UnityMono);
        assert_eq!(unity_mono.detected_locale, TextLocale::Utf8);
        assert_eq!(unity_mono.recommended_graphics, GraphicsPath::DxvkVulkan);

        // SiglusEngine
        let siglus = build_facts_from_entries(&[ScannedEntry {
            rel_path: "SiglusEngine.exe".to_string(),
            pe_arch: Some(ExecutableArch::X86),
        }])
        .unwrap();
        assert_eq!(siglus.engine, EngineKind::SiglusEngine);
        assert_eq!(siglus.detected_locale, TextLocale::JapaneseShiftJis);
        assert_eq!(siglus.recommended_graphics, GraphicsPath::DxvkVulkan);

        // Artemis
        let artemis = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "Game.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "root.pfs".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(artemis.engine, EngineKind::Artemis);
        assert_eq!(artemis.recommended_graphics, GraphicsPath::DxvkVulkan);
        assert!(artemis.proxy_dlls.is_empty());

        // BGI
        let bgi = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "BGI.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "sysgrp.arc".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(bgi.engine, EngineKind::Bgi);
        assert_eq!(bgi.recommended_graphics, GraphicsPath::CncDdraw);

        // CatSystem2
        let cs2 = build_facts_from_entries(&[ScannedEntry {
            rel_path: "cs2.exe".to_string(),
            pe_arch: Some(ExecutableArch::X86),
        }])
        .unwrap();
        assert_eq!(cs2.engine, EngineKind::CatSystem2);
        assert_eq!(cs2.recommended_graphics, GraphicsPath::CncDdraw);
    }

    #[test]
    fn falls_back_to_excluded_exe_if_no_other_exists() {
        let facts = build_facts_from_entries(&[ScannedEntry {
            rel_path: "setup.exe".to_string(),
            pe_arch: Some(ExecutableArch::X86),
        }])
        .unwrap();
        assert_eq!(facts.primary_executable, "setup.exe");
        assert_eq!(facts.executables.len(), 1);
    }

    #[test]
    fn discovers_bundled_fonts_configs_and_disc_images_on_disk() {
        let dir = temp_test_dir("assets");
        fs::write(dir.join("game.exe"), fake_pe_header(0x014c)).unwrap();
        fs::write(dir.join("data.xp3"), b"").unwrap();
        fs::write(dir.join("ddraw.ini"), b"[ddraw]\nwindowed=true\n").unwrap();
        fs::write(dir.join("dxvk.conf"), b"dxgi.syncInterval = 0\n").unwrap();
        fs::write(dir.join("root.ttf"), b"").unwrap();
        fs::create_dir_all(dir.join("fonts")).unwrap();
        fs::write(dir.join("fonts/custom.otf"), b"").unwrap();
        fs::write(dir.join("fonts/collection.ttc"), b"").unwrap();
        fs::create_dir_all(dir.join("disc")).unwrap();
        fs::write(dir.join("disc/disk1.iso"), b"").unwrap();
        fs::write(dir.join("disc/disk1.cue"), b"").unwrap();

        let facts = detect_facts(&dir).expect("detect_facts should succeed");
        fs::remove_dir_all(&dir).unwrap();

        assert_eq!(
            facts.bundled_fonts,
            vec!["root.ttf", "fonts/collection.ttc", "fonts/custom.otf"]
        );
        assert!(facts.bundled_configs.has_ddraw_ini);
        assert!(facts.bundled_configs.has_dxvk_conf);
        assert_eq!(
            facts.bundled_configs.ddraw_ini_content.as_deref(),
            Some("[ddraw]\nwindowed=true\n")
        );
        assert_eq!(facts.disc_images, vec!["disc/disk1.cue", "disc/disk1.iso"]);
    }

    #[test]
    fn skips_oversized_ddraw_ini() {
        let dir = temp_test_dir("big-ini");
        fs::write(dir.join("game.exe"), fake_pe_header(0x014c)).unwrap();
        fs::write(dir.join("ddraw.ini"), vec![b'a'; 65 * 1024]).unwrap();

        let facts = detect_facts(&dir).unwrap();
        fs::remove_dir_all(&dir).unwrap();

        assert!(facts.bundled_configs.has_ddraw_ini);
        assert!(facts.bundled_configs.ddraw_ini_content.is_none());
    }

    #[test]
    fn migrates_legacy_launch_profile_json() {
        let legacy = r#"{
            "executable": "custom_chs.exe",
            "arch": "x86",
            "engine": "siglus",
            "locale": "zh_cn_gbk",
            "graphics": "dxvk_vulkan",
            "dll_overrides": [
                {"dll": "version", "mode": "native,builtin"},
                {"dll": "d3d9", "mode": "native,builtin"},
                {"dll": "d3d11", "mode": "native,builtin"},
                {"dll": "dxgi", "mode": "native,builtin"},
                {"dll": "ole32", "mode": "n"}
            ],
            "winedlloverrides": "version=n,b;d3d9=n,b;d3d11=n,b;dxgi=n,b;ole32=n;mscoree,mshtml,winemenubuilder.exe=d",
            "extra_args": ["--windowed"],
            "fex_tso_enabled": false,
            "busy_wait_throttle": false,
            "prefer_turnip_driver": true
        }"#;

        let migrated = migrate_legacy_profile_json(legacy).expect("migration should succeed");
        assert_eq!(migrated.facts.schema_version, PROFILE_SCHEMA_VERSION);
        assert_eq!(migrated.settings.schema_version, PROFILE_SCHEMA_VERSION);
        assert_eq!(migrated.facts.primary_executable, "custom_chs.exe");
        assert_eq!(migrated.facts.engine, EngineKind::SiglusEngine);
        assert_eq!(migrated.facts.detected_locale, TextLocale::SimplifiedChineseGbk);
        assert_eq!(migrated.facts.recommended_graphics, GraphicsPath::DxvkVulkan);
        assert_eq!(migrated.facts.proxy_dlls, vec!["version"]);

        assert_eq!(
            migrated.settings.executable.as_deref(),
            Some("custom_chs.exe")
        );
        assert_eq!(
            migrated.settings.text_locale,
            Some(TextLocale::SimplifiedChineseGbk)
        );
        assert_eq!(migrated.settings.extra_args, vec!["--windowed"]);
        assert_eq!(migrated.settings.fex_tso, TriState::Off);
        assert_eq!(migrated.settings.turnip, TriState::On);
        assert_eq!(migrated.settings.graphics_override, GraphicsOverride::Auto);
        // 仅保留非图形后端 DLL 覆盖
        assert_eq!(
            migrated.settings.dll_overrides.get("version").map(String::as_str),
            Some("n,b")
        );
        assert_eq!(
            migrated.settings.dll_overrides.get("ole32").map(String::as_str),
            Some("n")
        );
        assert!(!migrated.settings.dll_overrides.contains_key("d3d9"));
        assert!(!migrated.settings.dll_overrides.contains_key("d3d11"));
        assert!(!migrated.settings.dll_overrides.contains_key("dxgi"));
        assert!(!migrated.settings.dll_overrides.contains_key("mscoree"));
    }

    #[test]
    fn legacy_prefer_turnip_false_maps_to_auto() {
        let legacy = r#"{
            "executable": "game.exe",
            "arch": "x86",
            "engine": "artemis",
            "locale": "ja_jp_sjis",
            "graphics": "dxvk_vulkan",
            "fex_tso_enabled": false,
            "prefer_turnip_driver": false
        }"#;
        let migrated = migrate_legacy_profile_json(legacy).unwrap();
        assert_eq!(migrated.settings.turnip, TriState::Auto);
        assert_eq!(migrated.settings.fex_tso, TriState::Auto);
    }

    #[test]
    fn accepts_v1_migrated_and_rejects_future_schema_version() {
        let v1_json = serde_json::to_string(&MigratedProfile {
            facts: GameFacts {
                schema_version: PROFILE_SCHEMA_VERSION,
                primary_executable: "game.exe".to_string(),
                executables: vec![],
                arch: ExecutableArch::X86,
                engine: EngineKind::Kirikiri,
                detected_locale: TextLocale::JapaneseShiftJis,
                recommended_graphics: GraphicsPath::CncDdraw,
                proxy_dlls: vec![],
                bundled_fonts: vec![],
                bundled_configs: BundledConfigs::default(),
                missing_runtime_dlls: Vec::new(),
                disc_images: vec![],
            },
            settings: GameSettings::default(),
        })
        .unwrap();
        let parsed = migrate_legacy_profile_json(&v1_json).unwrap();
        assert_eq!(parsed.facts.primary_executable, "game.exe");

        let future = r#"{"schema_version": 99, "primary_executable": "game.exe"}"#;
        let err = migrate_legacy_profile_json(future).unwrap_err();
        assert!(matches!(err, ProfileError::UnsupportedSchemaVersion(99)));

        let nested_future = r#"{"facts": {"schema_version": 2, "primary_executable": "game.exe"}}"#;
        let err = migrate_legacy_profile_json(nested_future).unwrap_err();
        assert!(matches!(err, ProfileError::UnsupportedSchemaVersion(2)));

        let zero = r#"{"schema_version": 0, "primary_executable": "game.exe"}"#;
        let err = migrate_legacy_profile_json(zero).unwrap_err();
        assert!(matches!(err, ProfileError::UnsupportedSchemaVersion(0)));
    }

    #[test]
    fn scaling_modes_roundtrip_in_settings() {
        assert_eq!(GameSettings::default().scaling, ScalingMode::Fit);
        for (wire, mode) in [
            ("fit", ScalingMode::Fit),
            ("integer", ScalingMode::Integer),
            ("stretch", ScalingMode::Stretch),
            ("fill", ScalingMode::Fill),
        ] {
            let settings: GameSettings = serde_json::from_value(serde_json::json!({
                "scaling": wire, "windows_version": "win7"
            }))
            .unwrap();
            assert_eq!(settings.scaling, mode);
            let encoded = serde_json::to_value(settings).unwrap();
            assert_eq!(encoded["scaling"], wire);
            assert_eq!(encoded["windows_version"], "win7");
        }
    }

    #[test]
    fn settings_default_and_empty_json_roundtrip() {
        let empty: GameSettings = serde_json::from_str("{}").unwrap();
        assert_eq!(empty, GameSettings::default());
        assert_eq!(empty.schema_version, PROFILE_SCHEMA_VERSION);
        assert_eq!(
            serde_json::to_string(&AudioDriver::AAudio).unwrap(),
            "\"aaudio\""
        );
        assert_eq!(
            serde_json::to_string(&EngineKind::UnityIl2Cpp).unwrap(),
            "\"unity_il2cpp\""
        );
        assert_eq!(
            serde_json::to_string(&GraphicsPath::OpenGlVulkan).unwrap(),
            "\"opengl_vulkan\""
        );
        assert_eq!(
            serde_json::to_string(&GraphicsOverride::OpenGl).unwrap(),
            "\"opengl\""
        );
    }

    fn build_synthetic_pe_with_imports(pe64: bool, dll_names: &[&str]) -> Vec<u8> {
        let mut buf = vec![0u8; 0x800];
        buf[0..2].copy_from_slice(b"MZ");
        let pe_off = 0x80usize;
        buf[0x3c..0x40].copy_from_slice(&(pe_off as u32).to_le_bytes());
        buf[pe_off..pe_off + 4].copy_from_slice(b"PE\0\0");

        let machine: u16 = if pe64 { 0x8664 } else { 0x014c };
        let opt_size: u16 = if pe64 { 0xf0 } else { 0xe0 };
        let coff = pe_off + 4;
        buf[coff..coff + 2].copy_from_slice(&machine.to_le_bytes());
        buf[coff + 2..coff + 4].copy_from_slice(&1u16.to_le_bytes()); // 1 section
        buf[coff + 16..coff + 18].copy_from_slice(&opt_size.to_le_bytes());

        let opt = coff + 20;
        let opt_magic: u16 = if pe64 { 0x020b } else { 0x010b };
        buf[opt..opt + 2].copy_from_slice(&opt_magic.to_le_bytes());
        buf[opt + 60..opt + 64].copy_from_slice(&0x200u32.to_le_bytes()); // SizeOfHeaders
        let (rva_count_rel, data_dir_rel) = if pe64 { (108, 112) } else { (92, 96) };
        buf[opt + rva_count_rel..opt + rva_count_rel + 4].copy_from_slice(&16u32.to_le_bytes());

        let import_rva = 0x1000u32;
        let import_raw = 0x200usize;
        let desc_table_bytes = (dll_names.len() + 1) * 20;
        let imp_dir = opt + data_dir_rel + 8; // entry 1 = import table
        buf[imp_dir..imp_dir + 4].copy_from_slice(&import_rva.to_le_bytes());
        buf[imp_dir + 4..imp_dir + 8].copy_from_slice(&(desc_table_bytes as u32).to_le_bytes());

        // Section header `.rdata` mapping VA 0x1000 -> file offset 0x200 (size 0x600).
        let sec = opt + opt_size as usize;
        buf[sec..sec + 6].copy_from_slice(b".rdata");
        buf[sec + 8..sec + 12].copy_from_slice(&0x600u32.to_le_bytes()); // VirtualSize
        buf[sec + 12..sec + 16].copy_from_slice(&import_rva.to_le_bytes()); // VirtualAddress
        buf[sec + 16..sec + 20].copy_from_slice(&0x600u32.to_le_bytes()); // SizeOfRawData
        buf[sec + 20..sec + 24].copy_from_slice(&(import_raw as u32).to_le_bytes()); // PointerToRawData

        let mut str_cursor = import_raw + desc_table_bytes;
        for (i, name) in dll_names.iter().enumerate() {
            let name_rva = import_rva + (str_cursor - import_raw) as u32;
            let bytes = name.as_bytes();
            buf[str_cursor..str_cursor + bytes.len()].copy_from_slice(bytes);
            buf[str_cursor + bytes.len()] = 0;
            str_cursor += bytes.len() + 1;

            let desc_off = import_raw + i * 20;
            buf[desc_off + 12..desc_off + 16].copy_from_slice(&name_rva.to_le_bytes());
        }
        buf
    }

    #[test]
    fn pe_import_detection_recommends_opengl_vulkan_and_handles_malformed() {
        let pe32_gl = build_synthetic_pe_with_imports(false, &["KERNEL32.dll", "OPENGL32.dll"]);
        assert_eq!(
            parse_pe_import_dlls(&pe32_gl),
            vec!["kernel32.dll", "opengl32.dll"]
        );
        assert!(prefers_opengl_vulkan(&parse_pe_import_dlls(&pe32_gl)));

        let pe64_gl = build_synthetic_pe_with_imports(true, &["USER32.dll", "OPENGL32.DLL"]);
        assert_eq!(
            parse_pe_import_dlls(&pe64_gl),
            vec!["user32.dll", "opengl32.dll"]
        );
        assert!(prefers_opengl_vulkan(&parse_pe_import_dlls(&pe64_gl)));

        let pe64_mixed =
            build_synthetic_pe_with_imports(true, &["OPENGL32.dll", "d3d11.dll", "dxgi.dll"]);
        assert!(!prefers_opengl_vulkan(&parse_pe_import_dlls(&pe64_mixed)));

        // Malformed PEs never panic.
        assert!(parse_pe_import_dlls(&[]).is_empty());
        assert!(parse_pe_import_dlls(b"MZ").is_empty());
        let mut bogus = vec![0u8; 0x100];
        bogus[0..2].copy_from_slice(b"MZ");
        bogus[0x3c..0x40].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(parse_pe_import_dlls(&bogus).is_empty());

        // End-to-end detect_facts on temp dir recommends OpenGlVulkan for PE32+ OpenGL exe.
        let nonce = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir: PathBuf = std::env::temp_dir().join(format!("umeshu_gl_detect_{nonce}"));
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("gl_game.exe"), &pe64_gl).unwrap();
        let facts = detect_facts(&dir).unwrap();
        assert_eq!(facts.arch, ExecutableArch::X64);
        assert_eq!(facts.recommended_graphics, GraphicsPath::OpenGlVulkan);

        fs::write(dir.join("mixed_game.exe"), &pe64_mixed).unwrap();
        fs::remove_file(dir.join("gl_game.exe")).unwrap();
        let mixed_facts = detect_facts(&dir).unwrap();
        assert_eq!(mixed_facts.recommended_graphics, GraphicsPath::DxvkVulkan);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn runtime_imports_are_deduplicated_and_ignore_bundled_dlls() {
        let dir = temp_test_dir("runtime");
        let imports = [
            "MFC42.DLL",
            "mfc42u.dll",
            "mfc140.dll",
            "MFC140U.DLL",
            "mscoree.dll",
        ];
        for exe in ["Launcher.exe", "Game.exe"] {
            fs::write(
                dir.join(exe),
                build_synthetic_pe_with_imports(false, &imports),
            )
            .unwrap();
        }
        fs::write(dir.join("mFc42.Dll"), b"bundled").unwrap();
        let facts = detect_facts(&dir).unwrap();
        assert_eq!(
            facts.missing_runtime_dlls,
            ["mfc140.dll", "mfc140u.dll", "mfc42u.dll", "mscoree.dll"]
        );
        let mut old = serde_json::to_value(&facts).unwrap();
        old.as_object_mut().unwrap().remove("missing_runtime_dlls");
        let old: GameFacts = serde_json::from_value(old).unwrap();
        assert!(old.missing_runtime_dlls.is_empty());
        assert!(
            serde_json::to_value(old)
                .unwrap()
                .get("missing_runtime_dlls")
                .is_none()
        );
        fs::remove_dir_all(dir).unwrap();
    }

    fn version_block(name: &str, value: &[u8], children: &[u8]) -> Vec<u8> {
        let mut block = vec![0; 6];
        block[2..4].copy_from_slice(&(value.len() as u16).to_le_bytes());
        block.extend(name.encode_utf16().chain([0]).flat_map(u16::to_le_bytes));
        block.resize(block.len().next_multiple_of(4), 0);
        block.extend_from_slice(value);
        block.extend_from_slice(children);
        let len = block.len() as u16;
        block[..2].copy_from_slice(&len.to_le_bytes());
        block
    }

    #[test]
    fn version_translation_is_a_bounded_fallback_after_filename_cues() {
        let dir = temp_test_dir("version");
        let exe = dir.join("Game.exe");
        for (lang, expected) in [
            (0x0804u16, TextLocale::SimplifiedChineseGbk),
            (0x0404, TextLocale::TraditionalChineseBig5),
            (0x0c04, TextLocale::TraditionalChineseBig5),
            (0x0411, TextLocale::JapaneseShiftJis),
        ] {
            let mut pe = build_synthetic_pe_with_imports(false, &[]);
            let data_dir = 0x98 + 96;
            pe[data_dir + 8..data_dir + 16].fill(0); // No import table is required.
            pe[data_dir + 16..data_dir + 20].copy_from_slice(&0x1000u32.to_le_bytes());
            pe[data_dir + 20..data_dir + 24].copy_from_slice(&0x600u32.to_le_bytes());
            for (offset, id, child) in [
                (0usize, 16u32, 0x80000020u32),
                (32, 1, 0x80000040),
                (64, 1, 96),
            ] {
                let base = 0x200 + offset;
                pe[base + 14] = 1;
                pe[base + 16..base + 20].copy_from_slice(&id.to_le_bytes());
                pe[base + 20..base + 24].copy_from_slice(&child.to_le_bytes());
            }
            let translation = version_block(
                "Translation",
                &[lang as u8, (lang >> 8) as u8, 0xb0, 4],
                &[],
            );
            let var = version_block("VarFileInfo", &[], &translation);
            let root = version_block("VS_VERSION_INFO", &[0; 52], &var);
            pe[0x260..0x264].copy_from_slice(&0x1100u32.to_le_bytes());
            pe[0x264..0x268].copy_from_slice(&(root.len() as u32).to_le_bytes());
            pe[0x300..0x300 + root.len()].copy_from_slice(&root);
            fs::write(&exe, &pe).unwrap();
            fs::File::options()
                .write(true)
                .open(&exe)
                .unwrap()
                .set_len(2 << 30)
                .unwrap();
            assert_eq!(detect_facts(&dir).unwrap().detected_locale, expected);
        }
        fs::write(dir.join("patch_cht.xp3"), b"").unwrap();
        assert_eq!(
            detect_facts(&dir).unwrap().detected_locale,
            TextLocale::TraditionalChineseBig5
        );
        fs::write(dir.join("UnityPlayer.dll"), b"").unwrap();
        assert_eq!(
            detect_facts(&dir).unwrap().detected_locale,
            TextLocale::Utf8
        );
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn detects_d3d_companions_d2d_plugins_and_batch_fallback() {
        let dir = temp_test_dir("dxvk");
        fs::write(dir.join("Start.BAT"), b"@echo off").unwrap();
        let batch = detect_facts(&dir).unwrap();
        assert_eq!(batch.primary_executable, "Start.BAT");
        assert_eq!(batch.executables[0].arch, None);
        fs::write(dir.join("Launcher_chs.exe"), fake_pe_header(0x14c)).unwrap();
        for dll in [
            "d3d8.dll",
            "D3D9.dll",
            "d3d10_1.dll",
            "d3d11.dll",
            "dxgi.dll",
        ] {
            fs::write(
                dir.join("Game.exe"),
                build_synthetic_pe_with_imports(false, &[dll]),
            )
            .unwrap();
            let facts = detect_facts(&dir).unwrap();
            assert_eq!(facts.primary_executable, "Launcher_chs.exe");
            assert_eq!(facts.executables.last().unwrap().rel_path, "Start.BAT");
            assert_eq!(facts.recommended_graphics, GraphicsPath::DxvkVulkan);
        }
        fs::write(dir.join("ddraw.ini"), b"").unwrap();
        assert_eq!(
            detect_facts(&dir).unwrap().recommended_graphics,
            GraphicsPath::CncDdraw
        );
        fs::write(dir.join("data.xp3"), b"").unwrap();
        let plugin = dir.join("plugin/render");
        fs::create_dir_all(&plugin).unwrap();
        let marker = plugin.join("DrawDeviceD2D.DLL");
        fs::write(&marker, b"").unwrap();
        assert_eq!(
            detect_facts(&dir).unwrap().recommended_graphics,
            GraphicsPath::DxvkVulkan
        );
        fs::remove_file(marker).unwrap();
        fs::write(
            plugin.join("renderer.tpm"),
            build_synthetic_pe_with_imports(false, &["D2D1.dll"]),
        )
        .unwrap();
        assert_eq!(
            detect_facts(&dir).unwrap().recommended_graphics,
            GraphicsPath::DxvkVulkan
        );
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn mixed_arch_launcher_detects_companion_ddraw_and_opengl_games() {
        let pe64_launcher = build_synthetic_pe_with_imports(true, &["KERNEL32.dll", "USER32.dll"]);
        let pe32_ddraw = build_synthetic_pe_with_imports(false, &["KERNEL32.dll", "DDRAW.dll"]);
        let pe32_gl = build_synthetic_pe_with_imports(false, &["KERNEL32.dll", "OPENGL32.dll"]);

        // 1. x64 汉化启动器 + x86 DirectDraw 游戏（无 ddraw.ini）
        let dir_ddraw = temp_test_dir("mixed-ddraw");
        fs::write(dir_ddraw.join("Launcher_chs.exe"), &pe64_launcher).unwrap();
        fs::write(dir_ddraw.join("Game.exe"), &pe32_ddraw).unwrap();
        let facts_ddraw = detect_facts(&dir_ddraw).unwrap();
        let _ = fs::remove_dir_all(&dir_ddraw);
        assert_eq!(facts_ddraw.primary_executable, "Launcher_chs.exe");
        assert_eq!(facts_ddraw.arch, ExecutableArch::X64);
        assert_eq!(facts_ddraw.recommended_graphics, GraphicsPath::CncDdraw);

        // 2. x64 启动器 + 随包 ddraw.ini
        let facts_ini = build_facts_from_entries(&[
            ScannedEntry {
                rel_path: "Launcher_chs.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "Game.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "ddraw.ini".to_string(),
                pe_arch: None,
            },
        ])
        .unwrap();
        assert_eq!(facts_ini.arch, ExecutableArch::X64);
        assert_eq!(facts_ini.recommended_graphics, GraphicsPath::CncDdraw);

        // 3. x64 汉化启动器 + x86 OpenGL 游戏
        let dir_gl = temp_test_dir("mixed-gl");
        fs::write(dir_gl.join("Launcher_chs.exe"), &pe64_launcher).unwrap();
        fs::write(dir_gl.join("Game.exe"), &pe32_gl).unwrap();
        let facts_gl = detect_facts(&dir_gl).unwrap();
        let _ = fs::remove_dir_all(&dir_gl);
        assert_eq!(facts_gl.primary_executable, "Launcher_chs.exe");
        assert_eq!(facts_gl.arch, ExecutableArch::X64);
        assert_eq!(facts_gl.recommended_graphics, GraphicsPath::OpenGlVulkan);
    }

    #[test]
    fn bgi_d3d9_prefers_dxvk_and_excludes_installer_helpers() {
        let dir = temp_test_dir("bgi-d3d9");
        let pe_d3d9 = build_synthetic_pe_with_imports(false, &["KERNEL32.dll", "d3d9.dll"]);
        let pe_wrapper = build_synthetic_pe_with_imports(false, &["KERNEL32.dll", "USER32.dll"]);

        fs::write(dir.join("BGIForInstalling.exe"), &pe_d3d9).unwrap();
        fs::write(dir.join("BHVC.exe"), &pe_wrapper).unwrap();
        fs::write(dir.join("UnInstaller.exe"), &pe_wrapper).unwrap();
        fs::write(dir.join("蒼の彼方のフォーリズムPerfect Edition.exe"), &pe_d3d9).unwrap();
        fs::write(dir.join("苍蓝彼端的四重奏 完备版.exe"), &pe_wrapper).unwrap();
        fs::write(dir.join("sysgrp.arc"), b"").unwrap();
        fs::write(dir.join("system.arc"), b"").unwrap();

        let facts = detect_facts(&dir).unwrap();
        let _ = fs::remove_dir_all(&dir);

        assert_eq!(facts.engine, EngineKind::Bgi);
        assert_eq!(facts.primary_executable, "苍蓝彼端的四重奏 完备版.exe");
        assert_eq!(facts.executables.len(), 2);
        assert_eq!(facts.recommended_graphics, GraphicsPath::DxvkVulkan);
    }
}
