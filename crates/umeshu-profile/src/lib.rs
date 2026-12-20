//! 游戏指纹识别、版本化事实对象与用户启动设置。
//!
//! 本 crate 将目录扫描得到的只读事实（[`GameFacts`]）与用户可编辑设置（[`GameSettings`]）
//! 明确拆分，并提供旧版 `LaunchProfile` JSON 的无损迁移能力（[`migrate_legacy_profile_json`]）。
//!
//! 只做纯计算与文件读取，不依赖 Android，可在桌面环境直接运行单元测试。

mod detect;
mod migrate;
mod types;

pub use detect::{build_facts_from_entries, detect_facts, parse_pe_arch};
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
    }
}
