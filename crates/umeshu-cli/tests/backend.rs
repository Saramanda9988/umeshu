//! Exercise the public binary as an external desktop game manager would.
use serde_json::{Value, json};
use std::{
    fs,
    io::{BufRead, BufReader, Write},
    os::unix::fs::{PermissionsExt, symlink},
    path::{Path, PathBuf},
    process::{Command, Output, Stdio},
    sync::atomic::{AtomicU64, Ordering},
};
use umeshu_cli::{
    rpc::read_json,
    runner::{PrefixStore, update_live_fps},
};
use umeshu_launch::LaunchPlan;

static NEXT: AtomicU64 = AtomicU64::new(0);
struct Game {
    root: PathBuf,
    game: PathBuf,
}
impl Drop for Game {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.root);
    }
}
impl Game {
    fn new(machine: u16) -> Self {
        Self::new_in(machine, &std::env::temp_dir())
    }
    fn new_in(machine: u16, parent: &Path) -> Self {
        let root = parent.canonicalize().unwrap().join(format!(
            "umeshu-cli-test-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&root).unwrap();
        let game = root.join("game");
        fs::create_dir(&game).unwrap();
        let mut pe = [0u8; 256];
        pe[..2].copy_from_slice(b"MZ");
        pe[0x3c..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        pe[0x80..0x84].copy_from_slice(b"PE\0\0");
        pe[0x84..0x86].copy_from_slice(&machine.to_le_bytes());
        fs::write(game.join("novel.exe"), pe).unwrap();
        fs::write(root.join("caps.json"), "{}").unwrap();
        Self { root, game }
    }
    fn cmd(&self) -> Command {
        self.backend(Path::new(env!("CARGO_BIN_EXE_umeshu-backend")))
    }
    fn backend(&self, binary: &Path) -> Command {
        let mut cmd = Command::new(binary);
        cmd.current_dir(&self.root);
        for key in [
            "UMESHU_RUNTIME_DIR",
            "UMESHU_WINE",
            "UMESHU_MACOS_OPENGL",
            "WINELOADER",
            "WINESERVER",
        ] {
            cmd.env_remove(key);
        }
        cmd
    }
    fn output(&self, args: &[&str]) -> Output {
        self.cmd().args(args).output().unwrap()
    }
    fn json(&self, args: &[&str]) -> Value {
        self.run_json(self.cmd().args(args))
    }
    fn run_json(&self, command: &mut Command) -> Value {
        let out = command.output().unwrap();
        assert!(
            out.status.success(),
            "{command:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        serde_json::from_slice(&out.stdout).unwrap()
    }
    fn plan(&self) -> Value {
        self.json(&["plan", "--game-dir", "game", "--caps-file", "caps.json"])
    }
    fn save_plan(&self, p: &Value) {
        fs::write(self.root.join("plan.json"), serde_json::to_vec(p).unwrap()).unwrap();
    }
    fn script(&self, name: &str, script: &str) {
        let path = self.root.join(name);
        fs::write(&path, script).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o755)).unwrap();
    }
    fn install_tools(&self) {
        self.script(
            "wine",
            r#"#!/bin/sh
set -eu
case "$1" in
--version) echo wine-test; exit;;
esac
echo "$1" >> "$WINEPREFIX/calls"
echo "$1:${UMESHU_SHARED_DATA_MODE:-}:${UMESHU_GUEST32_MODE:-}" >> "$WINEPREFIX/guest-modes"
if test "$1" = wineboot; then
    test "${UMESHU_WINEBOOT_QUIET:-}" = 1
    test ! -e "$WINEPREFIX/.update-timestamp"
else
    test -z "${UMESHU_WINEBOOT_QUIET:-}"
fi
case "$1" in
wineboot)
    test "$2" = --init
    if test "${CHECK_FEX:-}" = yes; then
        test -s "$WINEPREFIX/drive_c/windows/system32/xtajit.dll"
        test -s "$WINEPREFIX/drive_c/windows/system32/xtajit64.dll"
    fi
    mkdir -p "$WINEPREFIX/drive_c/windows/syswow64" "$WINEPREFIX/drive_c/windows/fonts"
    touch "$WINEPREFIX/drive_c/windows/syswow64/kernel32.dll"
    touch "$WINEPREFIX/booted"
    ;;
regedit)
    test "$2" = /S
    test -s "$WINEPREFIX/umeshu-setup.reg"
    test -d "$WINEPREFIX/drive_c/users/${USER:-user}/AppData/Local/Temp"
    ;;
setup.exe) test -f "$WINEPREFIX/config";;
*) echo game-stdout; echo game-stderr >&2
   if test "${WAIT_FOR_STOP:-}" = yes; then exec sleep 8; fi
   exit "${GUEST_EXIT:-0}";;
esac
"#,
        );
        self.script(
            "wineserver",
            r#"#!/bin/sh
set -eu
echo "$1" >> "$WINEPREFIX/server-calls"
echo "$1:${UMESHU_SHARED_DATA_MODE:-}:${UMESHU_GUEST32_MODE:-}" >> "$WINEPREFIX/guest-modes"
test -z "${UMESHU_WINEBOOT_QUIET:-}"
if test "$1" = -w && test -f "$WINEPREFIX/booted"; then touch "$WINEPREFIX/system.reg"; fi
"#,
        );
    }
    fn install_bundled_tools(&self) -> PathBuf {
        self.install_tools();
        let runtime = self.root.join("runtime");
        fs::create_dir_all(runtime.join("wine/bin")).unwrap();
        fs::create_dir(runtime.join("wine/lib")).unwrap();
        for tool in ["wine", "wineserver"] {
            fs::rename(self.root.join(tool), runtime.join("wine/bin").join(tool)).unwrap();
        }
        runtime
    }
    fn install_macos_loader(&self) -> PathBuf {
        let runtime = self.install_bundled_tools();
        let contents = runtime.join("wine/lib/wine/aarch64-unix/wine.app/Contents");
        fs::create_dir_all(contents.join("MacOS")).unwrap();
        fs::copy(runtime.join("wine/bin/wine"), contents.join("MacOS/wine")).unwrap();
        contents
    }
    fn bundled_args<'a>(&self, verb: &'a str) -> Vec<&'a str> {
        vec![verb, "--game-dir", "game", "--prefix-root", "prefixes", "--runtime-dir", "runtime"]
    }
    fn run_args<'a>(&self, verb: &'a str) -> Vec<&'a str> {
        vec![
            verb,
            "--game-dir",
            "game",
            "--prefix-root",
            "prefixes",
            "--plan-file",
            "plan.json",
            "--wine",
            "./wine",
            "--wineserver",
            "./wineserver",
        ]
    }
    fn prefix(&self) -> PathBuf {
        self.root.join("prefixes/default")
    }
}

#[test]
fn detect_plan_validate_both_pe_architectures() {
    for (machine, arch) in [(0x14c, "x86"), (0x8664, "x64")] {
        let g = Game::new(machine);
        let facts = g.json(&["detect", "game"]);
        assert_eq!(facts["arch"], arch);
        fs::write(g.root.join("facts.json"), facts.to_string()).unwrap();
        let plan = g.json(&[
            "plan",
            "--game-dir",
            "game",
            "--facts-file",
            "facts.json",
            "--caps-file",
            "caps.json",
            "--settings-json",
            r#"{"extra_args":["two words"]}"#,
        ]);
        assert_eq!(plan["arch"], arch);
        assert_eq!(plan["executable"], "novel.exe");
        assert_eq!(plan["args"], json!(["two words"]));
        g.save_plan(&plan);
        assert_eq!(
            g.json(&["validate", "--plan-file", "plan.json"]),
            json!({"valid":true})
        );
    }
}

#[test]
fn overrides_merge_grouped_dlls_files_commands_and_presentation() {
    let g = Game::new(0x14c);
    let overrides = json!({"prefix_id":"romance","extra_args":["--new"],"env_overrides":{"K":"V","WINEDLLOVERRIDES":"a,b=d;c=n,b"},
        "dll_overrides":{"A":"b","C,d":"n"},"extra_stage_files":[{"asset_id":"file:/tmp/font","target_in_prefix":"font","mode":"copy","optional":true}],
        "extra_write_files":[{"target_in_prefix":"extra/ddraw.ini","contents":" MAXFPS = 60\r\n","overwrite":true}],
        "extra_pre_commands":[["setup.exe","--init"]],"scaling":"integer","touch_mode":"trackpad","fast_forward_mode":"toggle","frame_rate_cap":45});
    let path = g.root.join("overrides");
    let args = [
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--overrides-file",
        "overrides",
    ];
    fs::write(&path, overrides.to_string()).unwrap();
    let p = g.json(&args);
    assert_eq!(p["env"]["WINEDLLOVERRIDES"], "a=b;b=d;c=n;d=n");
    assert_eq!(p["env"]["K"], "V");
    assert_eq!(p["prefix_id"], "romance");
    assert_eq!(p["presentation"]["scaling"], "integer");
    assert_eq!(p["presentation"]["touch_mode"], "trackpad");
    assert_eq!(p["presentation"]["fast_forward_mode"], "toggle");
    assert_eq!(p["live_controls"]["initial_target_fps"], 45);
    assert_eq!(p["args"], json!(["--new"]));
    assert_eq!(p["stage_files"][0]["target_in_prefix"], "font");
    assert_eq!(
        p["write_files"].as_array().unwrap().last().unwrap()["contents"],
        " MAXFPS =45\r\n"
    );
    assert_eq!(p["pre_commands"], json!([["setup.exe", "--init"]]));
    for invalid in [
        json!({"prefix_id":"../outside"}),
        json!({"extra_write_files":[{"target_in_prefix":"../game/config","contents":"","overwrite":true}]}),
        json!({"schema_version":2}),
        json!({"frame_rate_cap":9}),
        json!({"dll_overrides":{"x":"oops"}}),
    ] {
        fs::write(&path, invalid.to_string()).unwrap();
        let out = g.output(&args);
        assert_eq!(out.status.code(), Some(1));
        assert!(out.stdout.is_empty());
        assert_eq!(
            serde_json::from_slice::<Value>(&out.stderr).unwrap()["error"]["code"],
            "runtime_error"
        );
    }
}

#[test]
fn bundled_discovery_ignores_path_and_honors_tool_and_directory_overrides() {
    // A parallel fork can inherit a copy's write handle and make exec fail with
    // ETXTBSY on Linux. Link the built binary within its own filesystem, even
    // when the system temporary directory is on a separate mount.
    let built = Path::new(env!("CARGO_BIN_EXE_umeshu-backend"));
    let g = Game::new_in(0x8664, built.parent().unwrap());
    g.install_tools();
    let bin = g.root.join("bin");
    fs::create_dir(&bin).unwrap();
    let backend = bin.join("umeshu-backend");
    fs::hard_link(built, &backend).unwrap();
    let info = || {
        let mut cmd = g.backend(&backend);
        cmd.env("PATH", &g.root).arg("info");
        cmd
    };
    let missing = g.run_json(&mut info());
    assert_eq!(missing["missing_components"], json!(["wine", "wineserver"]));
    let sibling = g.run_json(info().arg("--wine").arg("./wine"));
    assert_eq!(
        sibling["wineserver_binary"],
        json!(g.root.join("wineserver"))
    );
    let loader = g.run_json(info().env("WINELOADER", "./wine"));
    assert_eq!(loader["wine_version"], "wine-test");
    for dir in ["bin/runtime", "runtime"] {
        let tools = g.root.join(dir).join("wine/bin");
        fs::create_dir_all(&tools).unwrap();
        for name in ["wine64", "wineserver"] {
            g.script(
                &format!("{dir}/wine/bin/{name}"),
                "#!/bin/sh\necho bundled\n",
            );
        }
        let bundled = g.run_json(&mut info());
        assert_eq!(bundled["wine_binary"], json!(tools.join("wine64")));
        assert_eq!(
            bundled["wineserver_binary"],
            json!(tools.join("wineserver"))
        );
        assert_eq!(bundled["wine_version"], "bundled");
    }
    g.script("runtime/wine/bin/wine", "#!/bin/sh\necho preferred\n");
    assert_eq!(g.run_json(&mut info())["wine_version"], "preferred");
    let from_env = g.run_json(info().env("UMESHU_RUNTIME_DIR", "bin/runtime"));
    assert_eq!(
        from_env["wine_binary"],
        json!(bin.join("runtime/wine/bin/wine64"))
    );
    let explicit = g.run_json(
        info()
            .env("UMESHU_RUNTIME_DIR", "bin/runtime")
            .env("UMESHU_WINE", "./absent")
            .args(["--runtime-dir", "runtime", "--wine", "./wine"]),
    );
    assert_eq!(explicit["wine_version"], "wine-test");
    assert_eq!(
        explicit["wineserver_binary"],
        json!(g.root.join("runtime/wine/bin/wineserver"))
    );
    let tools = g.run_json(
        info()
            .env("UMESHU_WINE", "./wine")
            .env("WINELOADER", "./absent")
            .env("WINESERVER", "./wineserver"),
    );
    assert_eq!(tools["wine_version"], "wine-test");
    assert_eq!(tools["wineserver_binary"], json!(g.root.join("wineserver")));
}

#[test]
fn bundled_prepare_wires_vulkan_and_stages_fex_before_wineboot() {
    let g = Game::new(0x8664);
    let runtime = g.install_bundled_tools();
    for file in [
        "moltenvk/MoltenVK_icd.json",
        "moltenvk/libMoltenVK.dylib",
        "display/umeshu_display_layer.json",
        "display/libumeshu_display_vk_layer.dylib",
        "fex/libwow64fex.dll",
        "fex/libarm64ecfex.dll",
    ] {
        let path = runtime.join(file);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, file).unwrap();
    }
    let mut caps = g.json(&["caps", "--runtime-dir", "runtime"]);
    // Exercise the Apple Silicon plan on any CI architecture.
    caps["host_arch"] = json!("aarch64");
    caps["system_fonts"] = json!([]);
    fs::write(g.root.join("caps.json"), caps.to_string()).unwrap();
    let mut plan = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--settings-json",
        r#"{"graphics_override":"dxvk","upscaler":"fsr1","frame_rate_cap":45}"#,
    ]);
    assert_eq!(plan["env"]["FEX_TSOENABLED"], "1");
    assert_eq!(plan["env"]["UMESHU_MOLTENVK"], "1");
    assert_eq!(plan["env"]["VK_INSTANCE_LAYERS"], "VK_LAYER_UMESHU_display");
    plan["env"]["CHECK_FEX"] = json!("yes");
    g.save_plan(&plan);
    let args = [
        "prepare",
        "--runtime-dir",
        "runtime",
        "--game-dir",
        "game",
        "--prefix-root",
        "prefixes",
        "--plan-file",
        "plan.json",
    ];
    let excluded = [
        "DISPLAY",
        "WAYLAND_DISPLAY",
        "XAUTHORITY",
        "XDG_RUNTIME_DIR",
        "XDG_DATA_DIRS",
        "DBUS_SESSION_BUS_ADDRESS",
        "PULSE_SERVER",
    ];
    let report = g.run_json(
        g.cmd()
            .args(args)
            .envs(excluded.map(|key| (key, "unused")))
            .env("DYLD_FALLBACK_LIBRARY_PATH", "/extra/lib"),
    );
    let env = &report["env"];
    for key in excluded {
        assert!(env.get(key).is_none(), "{key} was forwarded");
    }
    for key in ["VK_ICD_FILENAMES", "VK_DRIVER_FILES"] {
        assert_eq!(env[key], json!(runtime.join("moltenvk/MoltenVK_icd.json")));
    }
    assert_eq!(env["VK_LAYER_PATH"], json!(runtime.join("display")));
    let paths: Vec<_> =
        std::env::split_paths(env["DYLD_FALLBACK_LIBRARY_PATH"].as_str().unwrap()).collect();
    assert_eq!(
        paths,
        [
            runtime.join("wine/lib"),
            runtime.join("moltenvk"),
            runtime.join("display"),
            PathBuf::from("/extra/lib")
        ]
    );
    let system = g.prefix().join("drive_c/windows/system32");
    assert_eq!(
        fs::read_to_string(system.join("xtajit.dll")).unwrap(),
        "fex/libwow64fex.dll"
    );
    assert_eq!(
        fs::read_to_string(system.join("xtajit64.dll")).unwrap(),
        "fex/libarm64ecfex.dll"
    );
    let conf = fs::read_to_string(g.prefix().join("dxvk.conf")).unwrap();
    assert!(conf.contains("d3d9.maxFrameRate = 45\n"));
    assert!(conf.contains("dxgi.maxFrameRate = 45\n"));

    plan["env"]["VK_DRIVER_FILES"] = json!("/custom.json");
    plan["env"]["VK_ICD_FILENAMES"] = json!("/custom-icd.json");
    plan["env"]
        .as_object_mut()
        .unwrap()
        .remove("VK_INSTANCE_LAYERS");
    g.save_plan(&plan);
    let dry = g.run_json(g.cmd().args(args).arg("--dry-run"));
    assert_eq!(dry["env"]["VK_DRIVER_FILES"], "/custom.json");
    assert_eq!(dry["env"]["VK_ICD_FILENAMES"], "/custom-icd.json");
    assert!(dry["env"].get("VK_LAYER_PATH").is_none());
}

#[test]
fn macos_host_prepares_vulkan_for_saved_cpu_and_metal_plans_without_losing_user_layers() {
    let g = Game::new(0x8664);
    g.install_tools();
    let root = g.root.join("runtime");
    for file in [
        "moltenvk/MoltenVK_icd.json",
        "moltenvk/libMoltenVK.dylib",
        "moltenvk/libvulkan.1.dylib",
        "display/umeshu_display_layer.json",
        "display/libumeshu_display_vk_layer.dylib",
    ] {
        let path = root.join(file);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, "").unwrap();
    }
    let mut plan = g.plan();
    plan["env"]["UMESHU_MACOS_PRESENT"] = json!("host");
    plan["env"]["UMESHU_HOST_SOCKET"] = json!("/private/session");
    plan["env"]["VK_INSTANCE_LAYERS"] = json!("VK_LAYER_other");
    plan["env"]["VK_LAYER_PATH"] = json!("/custom");
    let mut args = g.run_args("prepare");
    args.extend(["--dry-run", "--runtime-dir", "runtime"]);
    for (graphics, backend) in [("gdi_dirty_surface", "cpu"), ("dxmt_metal", "metal")] {
        plan["graphics"] = json!(graphics);
        plan["surface_backend"] = json!(backend);
        g.save_plan(&plan);
        let env = &g.json(&args)["env"];
        assert_eq!(env["VK_INSTANCE_LAYERS"], "VK_LAYER_UMESHU_display:VK_LAYER_other");
        assert_eq!(env["VK_LAYER_PATH"], format!("{}/display:/custom", root.display()));
        assert_eq!(env["VK_ICD_FILENAMES"], json!(root.join("moltenvk/MoltenVK_icd.json")));
        assert_eq!(env["UMESHU_VULKAN_LIBRARY"], json!(root.join("moltenvk/libvulkan.1.dylib")));
    }
}

#[test]
fn macos_opengl_keeps_host_socket_and_respects_explicit_wine_windows() {
    let g = Game::new(0x8664);
    g.install_tools();
    let mut plan = g.plan();
    plan["graphics"] = json!("opengl_vulkan");
    plan["env"]["UMESHU_MACOS_PRESENT"] = json!("host");
    plan["env"]["UMESHU_HOST_SOCKET"] = json!("/private/session");
    g.save_plan(&plan);
    let mut args = g.run_args("launch");
    args.push("--dry-run");
    let env = &g.json(&args)["env"];
    assert_eq!(env["UMESHU_MACOS_PRESENT"], "host");
    assert_eq!(env["UMESHU_HOST_SOCKET"], "/private/session");
    args.pop();
    args.extend(["--diagnostic-events", "--log-dir", "logs"]);
    let out = g.output(&args);
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    let events: Vec<Value> = serde_json::Deserializer::from_slice(&out.stdout)
        .into_iter().map(Result::unwrap).collect();
    assert_eq!(events[0]["presentation"], "host");
    assert!(events[0].get("presentation_reason").is_none());
    assert!(events.last().unwrap()["diagnostics"]["primary_id"].is_null());

    plan["env"]["UMESHU_MACOS_PRESENT"] = json!("wine");
    plan["env"].as_object_mut().unwrap().remove("UMESHU_HOST_SOCKET");
    g.save_plan(&plan);
    let mut args = g.run_args("launch");
    args.push("--dry-run");
    let env = &g.json(&args)["env"];
    assert_eq!(env["UMESHU_MACOS_PRESENT"], "wine");
    assert!(env.get("UMESHU_HOST_SOCKET").is_none());
}

#[test]
fn macos_winemetalgl_resolves_per_bundle_for_gdi_and_opengl_launches() {
    for machine in [0x14c, 0x8664] {
        let g = Game::new(machine);
        let runtime = g.install_bundled_tools();
        let library = runtime.join("winemetalgl/libwinemetalgl.dylib");
        let mut args = g.bundled_args("launch");
        args.extend(["--plan-file", "plan.json", "--dry-run"]);
        let mut plan = g.plan();
        plan["env"]["UMESHU_MACOS_PRESENT"] = json!("host");
        plan["env"]["UMESHU_HOST_SOCKET"] = json!("/private/session");
        g.save_plan(&plan);

        // Legacy bundles retain Apple OpenGL. A stale parent library cannot
        // select a module outside the active runtime.
        let parent = |selector: &str| {
            let mut cmd = g.cmd();
            cmd.args(&args)
                .env("UMESHU_WMGL_LIBRARY", "/outside/lib.dylib")
                .env("WINEMETALGL_CRASH_HANDLER", "1")
                .env("UMESHU_MACOS_OPENGL", selector);
            cmd
        };
        let env = &g.json(&args)["env"];
        assert_eq!(env["UMESHU_MACOS_OPENGL"], "apple");
        assert!(env.get("UMESHU_WMGL_LIBRARY").is_none());
        let out = parent("winemetalgl").output().unwrap();
        assert!(!out.status.success());
        assert!(String::from_utf8_lossy(&out.stderr).contains("libwinemetalgl.dylib"));

        fs::create_dir(library.parent().unwrap()).unwrap();
        fs::write(&library, b"core").unwrap();
        for mode in ["gdi_dirty_surface", "opengl_vulkan"] {
            plan["graphics"] = json!(mode);
            g.save_plan(&plan);
            let env = &g.json(&args)["env"];
            assert_eq!(env["UMESHU_MACOS_OPENGL"], "winemetalgl");
            assert_eq!(env["UMESHU_WMGL_LIBRARY"], json!(library));
            assert_eq!(env["WINEMETALGL_CRASH_HANDLER"], "0");
        }
        let apple = g.run_json(&mut parent("apple"));
        assert!(apple["env"].get("UMESHU_WMGL_LIBRARY").is_none());
        assert!(apple["env"].get("WINEMETALGL_CRASH_HANDLER").is_none());
        plan["env"]["UMESHU_MACOS_OPENGL"] = json!("winemetalgl");
        g.save_plan(&plan);
        let forced = g.run_json(&mut parent("apple"));
        assert_eq!(forced["env"]["UMESHU_WMGL_LIBRARY"], json!(library));
        assert_eq!(forced["env"]["WINEMETALGL_CRASH_HANDLER"], "0");
        plan["env"]["UMESHU_MACOS_OPENGL"] = json!("apple");
        g.save_plan(&plan);
        let apple = g.run_json(&mut parent("winemetalgl"));
        assert!(apple["env"].get("UMESHU_WMGL_LIBRARY").is_none());

        plan["env"]
            .as_object_mut()
            .unwrap()
            .remove("UMESHU_MACOS_OPENGL");
        plan["env"]["UMESHU_MACOS_PRESENT"] = json!("wine");
        g.save_plan(&plan);
        assert!(g.json(&args)["env"].get("UMESHU_WMGL_LIBRARY").is_none());
        assert!(!parent("winemetalgl").output().unwrap().status.success());
        assert!(!g.prefix().exists());
    }
}

#[test]
fn macos_winemetalgl_rejects_invalid_selections_and_external_modules() {
    let g = Game::new(0x8664);
    let runtime = g.install_bundled_tools();
    let library = runtime.join("winemetalgl/libwinemetalgl.dylib");
    fs::create_dir(library.parent().unwrap()).unwrap();
    let mut args = g.bundled_args("prepare");
    args.extend(["--plan-file", "plan.json", "--dry-run"]);
    let mut plan = g.plan();
    plan["env"]["UMESHU_MACOS_PRESENT"] = json!("host");
    plan["env"]["UMESHU_HOST_SOCKET"] = json!("/private/session");
    for section in ["env", "prefix_env_paths"] {
        for key in ["UMESHU_WMGL_LIBRARY", "WINEMETALGL_CRASH_HANDLER"] {
            let mut supplied = plan.clone();
            supplied[section][key] = json!("override");
            g.save_plan(&supplied);
            let out = g.output(&args);
            assert!(!out.status.success(), "{section} {key}");
            assert!(String::from_utf8_lossy(&out.stderr).contains(key));
        }
    }
    g.save_plan(&plan);
    let out = g
        .cmd()
        .args(&args)
        .env("UMESHU_MACOS_OPENGL", "unknown")
        .output()
        .unwrap();
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("UMESHU_MACOS_OPENGL"));
    fs::write(&library, b"").unwrap();
    assert!(!g.output(&args).status.success());
    fs::remove_file(&library).unwrap();
    symlink(g.game.join("novel.exe"), library).unwrap();
    let out = g.output(&args);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("escapes"));
    assert!(!g.prefix().exists());
}

#[test]
fn bundled_midi_discovers_soundfonts_and_respects_overrides() {
    let g = Game::new(0x14c);
    let mut plan = g.plan();
    g.save_plan(&plan);
    let mut args = g.run_args("prepare");
    args.extend(["--dry-run", "--runtime-dir", "runtime"]);
    let report = || {
        g.run_json(
            g.cmd()
                .args(&args)
                .env_remove("UMESHU_MIDI_SOUNDFONT")
                .env("DYLD_FALLBACK_LIBRARY_PATH", "/extra/lib"),
        )
    };
    let midi = g.root.join("runtime/midi");
    let bank = midi.join("TimGM6mb.sf2");
    let fallback = midi.join("soundfont.sf2");
    assert_eq!(report()["env"]["DYLD_FALLBACK_LIBRARY_PATH"], "/extra/lib");
    fs::create_dir_all(&bank).unwrap();
    fs::write(midi.join("libumeshu_midi.dylib"), b"library").unwrap();
    let dry = report();
    let paths: Vec<_> =
        std::env::split_paths(dry["env"]["DYLD_FALLBACK_LIBRARY_PATH"].as_str().unwrap()).collect();
    assert_eq!(paths, [midi, PathBuf::from("/extra/lib")]);
    assert!(dry["env"].get("UMESHU_MIDI_SOUNDFONT").is_none());
    fs::write(&fallback, b"fallback").unwrap();
    assert_eq!(report()["env"]["UMESHU_MIDI_SOUNDFONT"], json!(fallback));
    fs::remove_dir(&bank).unwrap();
    fs::write(&bank, b"default").unwrap();
    assert_eq!(report()["env"]["UMESHU_MIDI_SOUNDFONT"], json!(bank));
    let mut custom = g.cmd();
    custom
        .args(&args)
        .env("UMESHU_MIDI_SOUNDFONT", "/parent.sf2");
    assert_eq!(
        g.run_json(&mut custom)["env"]["UMESHU_MIDI_SOUNDFONT"],
        "/parent.sf2"
    );
    plan["env"]["UMESHU_MIDI_SOUNDFONT"] = json!("/custom.sf2");
    g.save_plan(&plan);
    assert_eq!(
        g.run_json(&mut custom)["env"]["UMESHU_MIDI_SOUNDFONT"],
        "/custom.sf2"
    );
}

#[test]
fn probe_respects_overrides_and_complete_component_sets() {
    let g = Game::new(0x8664);
    g.install_tools();
    let info = g.json(&["info", "--wine", "./wine", "--wineserver", "./wineserver"]);
    assert_eq!(info["backend_id"], "umeshu");
    assert_eq!(info["ready"], true);
    assert_eq!(info["wine_version"], "wine-test");
    assert_eq!(info["protocol_version"], 1);
    assert_eq!(info["supported_guest_archs"], json!(["x86", "x64"]));
    let absent = g.json(&["info", "--wine", "./absent", "--wineserver", "./wineserver"]);
    assert_eq!(absent["missing_components"], json!(["wine"]));
    for file in [
        "ddraw.dll",
        "dxvk/x32/d3d9.dll",
        "dxvk/x32/d3d11.dll",
        "dxvk/x32/dxgi.dll",
        "dxvk/x32-native/dxgi.dll",
        "dxvk/x32-native/d3d11.dll",
        "dxvk/x32-native/d3d10core.dll",
        "dxvk/x32-native/d3d10.dll",
        "dxvk/x32-native/d3d10_1.dll",
        "dxvk/x32-native/d3d9.dll",
        "dxvk/x32-native/d3d8.dll",
        "libwine_dxvk_native.so",
        "wine/lib/wine/i386-windows/dxvk_native.dll",
        "libdxvk_d3d9.so",
        "dxvk/x64/d3d9.dll",
        "dxvk/x64/d3d11.dll",
        "dxvk/x64/dxgi.dll",
        "dxvk/arm64ec/d3d9.dll",
        "dxvk/arm64ec/d3d11.dll",
        "dxvk/arm64ec/dxgi.dll",
        "libwine_winevulkan.so",
        "fex/libwow64fex.dll",
        "moltenvk/MoltenVK_icd.json",
        "display/libumeshu_display_vk_layer.dylib",
    ] {
        let path = g.root.join("assets").join(file);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, b"dll").unwrap();
    }
    let c = g.json(&["caps", "--runtime-dir", "assets"]);
    let a = &c["available_components"];
    assert_eq!(a["cnc_ddraw"], true);
    assert_eq!(a["dxvk_x86"], true);
    assert_eq!(a["dxvk_x86_native"], true);
    assert_eq!(a["dxvk_x86_native_d3d8"], false);
    assert_eq!(a["dxvk_x86_native_d3d9"], true);
    let info_args = [
        "info",
        "--runtime-dir",
        "assets",
        "--wine",
        "./wine",
        "--wineserver",
        "./wineserver",
    ];
    assert_eq!(
        g.json(&info_args)["missing_components"],
        json!(["aarch64-windows", "i386-windows"])
    );
    for arch in ["aarch64-windows", "i386-windows"] {
        let dir = g.root.join("assets/wine/lib/wine").join(arch);
        fs::create_dir_all(&dir).unwrap();
        for dll in [
            "ntdll.dll",
            "kernel32.dll",
            "evr.dll",
            "dxva2.dll",
            "winegstreamer.dll",
        ] {
            fs::write(dir.join(dll), b"module").unwrap();
        }
    }
    assert_eq!(g.json(&info_args)["ready"], true);
    fs::write(
        g.root.join("assets/wine/lib/wine/i386-windows/evr.dll"),
        b"",
    )
    .unwrap();
    assert_eq!(
        g.json(&info_args)["missing_components"],
        json!(["i386-windows"])
    );
    assert_eq!(a["dxvk_x64"], true);
    assert_eq!(a["dxvk_arm64ec"], false);
    let root = g.root.join("assets/dxvk/arm64ec");
    for name in umeshu_launch::graphics::required_pe_dlls() {
        fs::write(root.join(name), arm64ec_image(name)).unwrap();
    }
    let available = || {
        g.json(&["caps", "--runtime-dir", "assets"])["available_components"]["dxvk_arm64ec"].clone()
    };
    assert_eq!(available(), true);
    fs::write(root.join("d3d8.dll"), b"x64").unwrap();
    assert_eq!(available(), false);
    for name in ["d3d8.dll", "d3d10.dll", "d3d10_1.dll", "d3d10core.dll"] {
        fs::remove_file(root.join(name)).unwrap();
    }
    assert_eq!(available(), true);
    for offset in [0x1af, 0x320, 0x324] {
        let mut invalid = arm64ec_image("dxgi");
        invalid[offset] = 0;
        fs::write(root.join("dxgi.dll"), invalid).unwrap();
        assert_eq!(available(), false);
    }
    assert_eq!(a["wine_vulkan"], true);
    assert_eq!(a["fex_wow64"], true);
    assert_eq!(a["fex_arm64ec"], false);
    assert_eq!(a["moltenvk"], false);
    assert_eq!(a["display_vk_layer"], false);
    assert!(c["page_size"].as_u64().unwrap().is_power_of_two());
    assert_eq!(c["platform"], "macos");
}

#[test]
fn dxmt_probe_rejects_bridge_only_and_incomplete_native_sets() {
    let g = Game::new(0x14c);
    let stage = |name: &str| {
        let path = g.root.join("runtime").join(name);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, name).unwrap();
    };
    for dll in umeshu_launch::graphics::dxmt::required_pe_dlls() {
        stage(&format!("dxmt/x32-native/{dll}"));
    }
    stage("wine/lib/wine/i386-windows/dxmt_native.dll");
    stage("wine/lib/wine/aarch64-unix/dxmt_native.so");
    stage("dxmt/libwine_dxmt_native.dylib");
    let check = |expected: bool| {
        let caps = g.json(&["caps", "--runtime-dir", "runtime"]);
        for key in ["dxmt_x86_native", "dxmt_x86_native_d3d8", "dxmt_x86_native_d3d9"] {
            assert_eq!(caps["available_components"][key], expected, "{key}");
        }
    };
    check(false);
    let modules = ["winemetal", "dxgi", "d3d11", "d3d10core", "d3d8", "d3d9"];
    for dll in modules {
        stage(&format!("dxmt/{dll}.dylib"));
    }
    check(true);
    for dll in modules {
        let name = format!("dxmt/{dll}.dylib");
        fs::write(g.root.join("runtime").join(&name), []).unwrap();
        check(false);
        stage(&name);
    }
    fs::remove_file(g.root.join("runtime/dxmt/x32-native/d3d8.dll")).unwrap();
    check(false);
}

// One executable section with a load config, CHPE metadata and an EC code map.
fn arm64ec_image(name: &str) -> Vec<u8> {
    let mut image = vec![0u8; 0x600];
    image[..2].copy_from_slice(b"MZ");
    image[60] = 0x80;
    image[0x80..0x84].copy_from_slice(b"PE\0\0");
    image[0x84..0x86].copy_from_slice(&0xaa64_u16.to_le_bytes());
    image[0x86] = 1;
    image[0x94] = 0xf0;
    image[0x97] = 0x20;
    image[0x98..0x9a].copy_from_slice(&0x20b_u16.to_le_bytes());
    image[0xb0..0xb8].copy_from_slice(&0x180000000_u64.to_le_bytes());
    image[0x104] = 16;
    image[0x158..0x15c].copy_from_slice(&0x1000_u32.to_le_bytes());
    image[0x15c] = 208;
    image[0x194..0x198].copy_from_slice(&0x1000_u32.to_le_bytes());
    image[0x198..0x19c].copy_from_slice(&0x400_u32.to_le_bytes());
    image[0x19c..0x1a0].copy_from_slice(&0x200_u32.to_le_bytes());
    image[0x1af] = 0x20;
    image[0x200] = 208;
    image[0x2c8..0x2d0].copy_from_slice(&0x180001100_u64.to_le_bytes());
    image[0x300] = 1;
    image[0x304..0x308].copy_from_slice(&0x1120_u32.to_le_bytes());
    image[0x308] = 1;
    image[0x320..0x324].copy_from_slice(&0x1201_u32.to_le_bytes());
    image[0x324] = 4;
    image.extend_from_slice(name.as_bytes());
    image
}

#[test]
fn macos_dxmt_probe_plan_and_prepare_native_arm64ec_and_x64() {
    for (machine, variant, bridge) in [
        (0x14c, "x32-native", "dxmt_native"),
        (0x8664, "arm64ec", "winemetal"),
        (0x8664, "x64", "winemetal"),
    ] {
        let g = Game::new(machine);
        g.install_tools();
        let root = g.root.join("runtime");
        let stage = |file: &str| {
            let path = root.join(file);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            if file.starts_with("dxmt/arm64ec/") {
                fs::write(path, arm64ec_image(file)).unwrap();
            } else {
                fs::write(path, file).unwrap();
            }
        };
        for dir in ["x32-native", "x32", "x64", "arm64ec"] {
            for name in [
                "dxgi",
                "d3d11",
                "d3d9",
                "d3d8",
                "d3d10core",
                "d3d10",
                "d3d10_1",
            ] {
                stage(&format!("dxmt/{dir}/{name}.dll"));
            }
            if dir != "x32-native" {
                stage(&format!("dxmt/{dir}/winemetal.dll"));
            }
        }
        stage("dxmt/x32-native/dxmt_native.dll");
        for file in [
            "moltenvk/MoltenVK_icd.json",
            "moltenvk/libMoltenVK.dylib",
            "moltenvk/libvulkan.1.dylib",
            "display/umeshu_display_layer.json",
            "display/libumeshu_display_vk_layer.dylib",
        ] {
            stage(file);
        }
        let probe = || g.json(&["caps", "--runtime-dir", "runtime"]);
        let before = probe();
        assert_eq!(before["available_components"]["dxmt_x86_native"], false);
        assert_eq!(before["available_components"]["dxmt_x64"], false);
        stage("dxmt/libwine_dxmt_native.dylib");
        stage("dxmt/winemetal.so");
        for dll in ["winemetal", "dxgi", "d3d11", "d3d10core", "d3d8", "d3d9"] {
            stage(&format!("dxmt/{dll}.dylib"));
        }
        // Original, monolithic installs still work without a shared compiler.
        assert_eq!(probe()["available_components"]["dxmt_winemetal"], true);
        fs::write(
            g.root.join("manifest.json"),
            r#"{"components":["dxmt","dxmt-airconv"]}"#,
        )
        .unwrap();
        for truncated in [false, true] {
            if truncated {
                fs::write(root.join("dxmt/libdxmt_airconv.dylib"), b"").unwrap();
            }
            let missing = probe();
            for name in [
                "dxmt_x86_native",
                "dxmt_arm64ec",
                "dxmt_x64",
                "dxmt_winemetal",
            ] {
                assert_eq!(missing["available_components"][name], false, "{name}");
            }
        }
        stage("dxmt/libdxmt_airconv.dylib");
        if variant == "x64" {
            for dir in ["arm64ec", "x32", "x32-native"] {
                fs::remove_dir_all(root.join("dxmt").join(dir)).unwrap();
            }
        }
        let mut caps = probe();
        for key in [
            "dxmt_x86",
            "dxmt_x86_native",
            "dxmt_x86_native_d3d8",
            "dxmt_x86_native_d3d9",
            "dxmt_x64",
            "dxmt_arm64ec",
            "dxmt_winemetal",
        ] {
            let available = variant != "x64" || matches!(key, "dxmt_x64" | "dxmt_winemetal");
            assert_eq!(caps["available_components"][key], available, "{key}");
        }
        caps["system_fonts"] = json!([]);
        caps["host_arch"] = json!("aarch64");
        fs::write(g.root.join("caps.json"), caps.to_string()).unwrap();
        let mut facts = g.json(&["detect", "game"]);
        facts["recommended_graphics"] = json!("dxvk_vulkan");
        fs::write(g.root.join("facts.json"), facts.to_string()).unwrap();
        let plan = g.json(&[
            "plan",
            "--game-dir",
            "game",
            "--facts-file",
            "facts.json",
            "--caps-file",
            "caps.json",
            "--settings-json",
            r#"{"frame_rate_cap":45,"dxmt_conf_overrides":{"d3d9.maxFrameRate":"30"}}"#,
        ]);
        assert_eq!(plan["graphics"], "dxmt_metal");
        assert_eq!(plan["surface_backend"], "metal");
        g.save_plan(&plan);
        let mut args = g.run_args("prepare");
        args.extend(["--runtime-dir", "runtime"]);
        let report = g.json(&args);
        let env = &report["env"];
        let native = machine == 0x14c;
        assert_eq!(env["UMESHU_DXMT_NATIVE"] == "1", native);
        assert_eq!(env["UMESHU_DXMT_NATIVE_BACKEND"] == "dxmt", variant != "x64");
        assert_eq!(env["WINEDLLPATH"], json!(g.prefix().join("umeshu-overrides")));
        let pe_dir = if native { "i386-windows" } else { "aarch64-windows" };
        assert_eq!(
            fs::read(g.prefix().join(format!("umeshu-overrides/{pe_dir}/{bridge}.dll"))).unwrap(),
            fs::read(root.join(format!("dxmt/{variant}/{bridge}.dll"))).unwrap()
        );
        assert_eq!(env["UMESHU_DXMT_NATIVE_DIR"], json!(root.join("dxmt")));
        assert!(
            std::env::split_paths(env["DYLD_FALLBACK_LIBRARY_PATH"].as_str().unwrap())
                .any(|d| d == root.join("dxmt"))
        );
        assert_eq!(env["DXMT_LOG_PATH"], "none");
        assert_eq!(env["DXMT_LOG_LEVEL"], "warn");
        for key in [
            "VK_ICD_FILENAMES",
            "VK_DRIVER_FILES",
            "UMESHU_MOLTENVK",
            "UMESHU_VULKAN_LIBRARY",
            "VK_LAYER_PATH",
            "VK_INSTANCE_LAYERS",
        ] {
            assert!(env.get(key).is_none(), "{key}");
        }
        for (key, path) in [
            ("DXMT_CONFIG_FILE", "dxmt.conf"),
            ("DXMT_SHADER_CACHE_PATH", "dxmt-cache"),
        ] {
            let unix = g.prefix().join(path).display().to_string();
            let expected = if native {
                unix
            } else {
                format!("Z:{}", unix.replace('/', "\\"))
            };
            assert_eq!(env[key], expected);
        }
        let overrides = g.prefix().join("umeshu-overrides");
        for dll in [
            "d3d8",
            "d3d9",
            "d3d10",
            "d3d10_1",
            "d3d10core",
            "d3d11",
            "dxgi",
            bridge,
        ] {
            assert_eq!(
                fs::read(overrides.join(format!("{dll}.dll"))).unwrap(),
                fs::read(root.join(format!("dxmt/{variant}/{dll}.dll"))).unwrap()
            );
        }
        assert!(
            overrides
                .join(format!("aarch64-unix/{bridge}.so"))
                .is_file()
        );
        assert!(g.prefix().join("dxmt-cache").is_dir());
        let conf = fs::read_to_string(g.prefix().join("dxmt.conf")).unwrap();
        assert!(conf.starts_with("# umeshu-managed-v1\n"));
        assert!(conf.contains("d3d9.maxFrameRate = 30\n"));
        assert!(conf.contains("d3d11.preferredMaxFrameRate = 45\n"));
        assert!(!g.game.join("dxmt.conf").exists());
    }
}

#[test]
fn plan_stages_all_x32_native_dxvk_proxies_and_overrides_on_arm64() {
    let g = Game::new(0x14c);
    fs::write(
        g.root.join("arm64-caps.json"),
        json!({
            "platform": "android",
            "host_arch": "aarch64",
            "available_components": {
                "dxvk_x86": true,
                "dxvk_x86_native": true
            }
        })
        .to_string(),
    )
    .unwrap();
    let plan = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "arm64-caps.json",
        "--settings-json",
        r#"{"graphics_override":"dxvk"}"#,
    ]);
    assert_eq!(plan["env"]["DXVK_WSI_DRIVER"], "Umeshu");
    let overrides = plan["env"]["WINEDLLOVERRIDES"].as_str().unwrap();
    for (dll, expected) in [
        ("d3d8", "n,b"),
        ("d3d9", "n,b"),
        ("d3d10core", "n,b"),
        ("d3d10", "n,b"),
        ("d3d10_1", "n,b"),
        ("d3d11", "n"),
        ("dxgi", "n"),
    ] {
        assert!(
            overrides
                .split(';')
                .any(|entry| entry == format!("{dll}={expected}")),
            "expected {dll}={expected} in {overrides}"
        );
    }
    let staged = plan["stage_files"].as_array().unwrap();
    for (dll, optional) in [
        ("dxgi.dll", false),
        ("d3d11.dll", false),
        ("d3d10core.dll", true),
        ("d3d10.dll", true),
        ("d3d10_1.dll", true),
        ("d3d9.dll", true),
        ("d3d8.dll", true),
    ] {
        assert!(staged.iter().any(|s| {
            s["asset_id"] == format!("dxvk/x32-native/{dll}")
                && s["target_in_prefix"] == format!("drive_c/windows/syswow64/{dll}")
                && s["optional"] == optional
        }));
    }
    assert!(!staged.iter().any(|s| {
        s["asset_id"]
            .as_str()
            .is_some_and(|id| id.starts_with("dxvk/x32/"))
    }));
}

#[test]
fn dxvk_paths_match_the_consumer_and_share_a_prefix_cache() {
    let g = Game::new(0x14c);
    g.install_tools();
    let mut plan = g.plan();
    plan["write_files"] = json!([{"target_in_prefix":"dxvk.conf","contents":"","overwrite":true}]);
    plan["prefix_env_paths"] = json!({
        "DXVK_CONFIG_FILE": "dxvk.conf",
        "DXVK_STATE_CACHE_PATH": "dxvk-cache",
        "DXVK_SHADER_CACHE_PATH": "dxvk-cache",
        "MESA_SHADER_CACHE_DIR": "mesa-cache"
    });
    let mut args = g.run_args("launch");
    args.push("--dry-run");
    for native in [false, true] {
        if native {
            plan["env"]["DXVK_WSI_DRIVER"] = json!("Umeshu");
        }
        g.save_plan(&plan);
        let env = &g.json(&args)["env"];
        for key in [
            "DXVK_CONFIG_FILE",
            "DXVK_STATE_CACHE_PATH",
            "DXVK_SHADER_CACHE_PATH",
        ] {
            let target = g
                .prefix()
                .join(plan["prefix_env_paths"][key].as_str().unwrap());
            let unix = target.to_str().unwrap();
            let expected = if native {
                unix.to_owned()
            } else {
                format!("Z:{}", unix.replace('/', "\\"))
            };
            assert_eq!(env[key], expected);
        }
        assert_eq!(
            env["MESA_SHADER_CACHE_DIR"],
            g.prefix().join("mesa-cache").to_str().unwrap()
        );
        assert!(!g.prefix().exists());
    }
    g.json(&g.run_args("prepare"));
    assert!(g.prefix().join("dxvk-cache").is_dir());
    assert!(g.prefix().join("dxvk.conf").is_file());
}

#[test]
fn dry_run_and_preparation_share_file_actions_and_registry_stamps() {
    let g = Game::new(0x14c);
    g.install_tools();
    fs::write(g.game.join("custom.ttf"), b"font").unwrap();
    let mut p = g.plan();
    p["write_files"] = json!([{"target_in_prefix":"config","contents":"first","overwrite":false}]);
    p["prefix_env_paths"] = json!({"CACHE_DIR":"cache","CONFIG_PATH":"config"});
    p["pre_commands"] = json!([["setup.exe"]]);
    p["registry"] = json!([{"path":"HKEY_CURRENT_USER\\Software\\Umeshu","name":"@","value":{"type":"string","value":"界"}}]);
    let assets = g.root.join("runtime");
    for (rel, target) in [
        ("ddraw.dll", "ddraw.dll"),
        ("dxvk/x32/d3d9.dll", "x32.dll"),
        ("dxvk/x64/dxgi.dll", "x64.dll"),
        ("fex/libwow64fex.dll", "translator.dll"),
    ] {
        fs::create_dir_all(assets.join(rel).parent().unwrap()).unwrap();
        fs::write(assets.join(rel), rel).unwrap();
        let id = if rel == "ddraw.dll" {
            "cnc-ddraw/ddraw.dll"
        } else {
            rel
        };
        p["stage_files"]
            .as_array_mut()
            .unwrap()
            .push(json!({"asset_id":id,"target_in_prefix":target,"mode":"copy"}));
    }
    p["stage_files"].as_array_mut().unwrap().push(json!({"asset_id":format!("system_font:{}",g.game.join("custom.ttf").display()),"target_in_prefix":"system.ttf","mode":"symlink_or_copy"}));
    p["stage_files"].as_array_mut().unwrap().push(json!({"asset_id":"dxvk/x64/optional.dll","target_in_prefix":"optional.dll","mode":"copy","optional":true}));
    g.save_plan(&p);
    let mut args = g.run_args("launch");
    args.extend(["--dry-run", "--runtime-dir", "runtime"]);
    let report = g.json(&args);
    assert_eq!(
        report["command"][1],
        g.game.join("novel.exe").to_str().unwrap()
    );
    assert_eq!(report["working_dir"], g.game.to_str().unwrap());
    assert_eq!(report["env"]["WINEPREFIX"], g.prefix().to_str().unwrap());
    assert_eq!(
        report["env"]["CACHE_DIR"],
        g.prefix().join("cache").to_str().unwrap()
    );
    assert!(
        report["registry_reg_preview"]
            .as_str()
            .unwrap()
            .contains("@=\"界\"\r\n")
    );
    assert_eq!(
        report["stage_actions"].as_array().unwrap().last().unwrap()["source"],
        Value::Null
    );
    assert_eq!(report["write_actions"][0]["contents"], "first");
    assert!(!g.root.join("prefixes").exists());
    let mut args = g.run_args("prepare");
    args.extend(["--runtime-dir", "runtime"]);
    g.json(&args);
    assert_eq!(
        fs::read_to_string(g.prefix().join("x32.dll")).unwrap(),
        "dxvk/x32/d3d9.dll"
    );
    assert!(g.prefix().join("cache").is_dir());
    assert!(g.prefix().join("system.ttf").is_symlink());
    assert!(g.prefix().join("system.reg").is_file());
    let game_font = fs::read_dir(g.prefix().join("drive_c/windows/fonts"))
        .unwrap()
        .next()
        .unwrap()
        .unwrap()
        .path();
    assert!(game_font.is_symlink());
    assert_eq!(fs::read(&game_font).unwrap(), b"font");
    fs::write(g.prefix().join("config"), b"preserved").unwrap();
    g.json(&args);
    assert_eq!(fs::read(g.prefix().join("config")).unwrap(), b"preserved");
    p["font_stamp_key"] = json!("new stamp");
    p["stage_files"]
        .as_array_mut()
        .unwrap()
        .retain(|s| !s["asset_id"].as_str().unwrap().starts_with("game_font:"));
    g.save_plan(&p);
    g.json(&args);
    assert!(!game_font.exists());
    let calls = fs::read_to_string(g.prefix().join("calls")).unwrap();
    assert_eq!(calls.lines().filter(|s| *s == "wineboot").count(), 1);
    assert_eq!(calls.lines().filter(|s| *s == "regedit").count(), 2);
    assert_eq!(calls.lines().filter(|s| *s == "setup.exe").count(), 3);
    // Each prepare stops Wine before the disc update and again after setup.exe.
    assert_eq!(
        fs::read_to_string(g.prefix().join("server-calls")).unwrap(),
        "-p60\n-k\n-w\n-k\n-w\n".repeat(3)
    );
    assert_eq!(fs::read_dir(&g.game).unwrap().count(), 2);
    assert_eq!(fs::read(g.game.join("custom.ttf")).unwrap(), b"font");
}

#[test]
fn prepare_waits_for_wineserver_before_removing_stale_disc() {
    let g = Game::new(0x14c);
    g.install_tools();
    let mut plan = g.plan();
    plan["stage_files"] = json!([]);
    plan["disc_image"] = Value::Null;
    g.save_plan(&plan);

    let prefix = g.prefix();
    let drive = prefix.join("dosdevices/d:");
    let hive = prefix.join("system.reg");
    fs::create_dir_all(prefix.join("dosdevices")).unwrap();
    symlink("../.umeshu-discs/old", &drive).unwrap();
    let retained = "[Software\\\\Wine\\\\Drives] 123\n\"e:\"=\"network\"\n";
    fs::write(&hive, format!("{retained}\"d:\"=\"cdrom\"\n")).unwrap();
    g.script(
        "wineserver",
        r#"#!/bin/sh
set -eu
echo "$1" >> "$WINEPREFIX/calls"
if test "$1" = -w; then
    test -L "$WINEPREFIX/dosdevices/d:"
    grep -Fxq '"d:"="cdrom"' "$WINEPREFIX/system.reg"
fi
"#,
    );

    g.json(&g.run_args("prepare"));
    assert_eq!(
        fs::read_to_string(prefix.join("calls")).unwrap(),
        "-p60\nwineboot\nregedit\n-k\n-w\n"
    );
    assert!(!drive.is_symlink());
    assert_eq!(fs::read_to_string(hive).unwrap(), retained);
}

#[test]
fn prepare_cleans_up_after_wineserver_start_failure() {
    let g = Game::new(0x14c);
    g.install_tools();
    let mut plan = g.plan();
    plan["stage_files"] = json!([]);
    g.save_plan(&plan);
    g.script(
        "wineserver",
        r#"#!/bin/sh
echo "$1" >> "$WINEPREFIX/server-calls"
test "$1" != -p60
"#,
    );

    assert_eq!(g.output(&g.run_args("prepare")).status.code(), Some(1));
    assert_eq!(
        fs::read_to_string(g.prefix().join("server-calls")).unwrap(),
        "-p60\n-k\n-w\n"
    );
}

#[test]
fn existing_prefix_repairs_user_dirs_before_registry_import_and_preserves_files() {
    let g = Game::new(0x14c);
    g.install_tools();
    let mut plan = g.plan();
    plan["stage_files"] = json!([]);
    g.save_plan(&plan);
    let prepare = || g.run_json(g.cmd().args(g.run_args("prepare")).env("USER", "Guest"));
    prepare();
    assert!(g.prefix().join(".umeshu-prefix-v2").is_file());
    let home = g.prefix().join("drive_c/users/Guest");
    let temp = home.join("AppData/Local/Temp");
    let save = home.join("Documents/save");
    let collection = g.prefix().join("drive_c/windows/system32/drivers/gm.dls");
    fs::remove_dir(&temp).unwrap();
    fs::write(&save, b"saved game").unwrap();
    fs::write(&collection, b"custom bank").unwrap();
    plan["font_stamp_key"] = json!("new stamp");
    g.save_plan(&plan);
    prepare();
    assert!(temp.is_dir());
    assert_eq!(fs::read(save).unwrap(), b"saved game");
    assert_eq!(fs::read(collection).unwrap(), b"custom bank");
    let calls = fs::read_to_string(g.prefix().join("calls")).unwrap();
    assert_eq!(calls, "wineboot\nregedit\nregedit\n");
}

#[test]
fn reject_symlink_traversal_overlapping_roots_and_env_redirection() {
    let g = Game::new(0x8664);
    g.install_tools();
    let mut p = g.plan();
    fs::create_dir_all(g.prefix()).unwrap();
    symlink(&g.game, g.prefix().join("redirect")).unwrap();
    p["write_files"] =
        json!([{"target_in_prefix":"redirect/marker","contents":"escape","overwrite":true}]);
    g.save_plan(&p);
    assert_eq!(g.output(&g.run_args("prepare")).status.code(), Some(1));
    p["write_files"] = json!([]);
    p["env"]["WINEPREFIX"] = json!(g.game);
    g.save_plan(&p);
    assert_eq!(g.output(&g.run_args("launch")).status.code(), Some(1));
    p["env"].as_object_mut().unwrap().remove("WINEPREFIX");
    p["stage_files"] =
        json!([{"asset_id":"game_font:../wine","target_in_prefix":"font","mode":"copy"}]);
    g.save_plan(&p);
    assert_eq!(g.output(&g.run_args("prepare")).status.code(), Some(1));
    p["stage_files"] = json!([]);
    g.save_plan(&p);
    assert_eq!(
        g.output(&[
            "launch",
            "--game-dir",
            "game",
            "--plan-file",
            "plan.json",
            "--prefix-root",
            "game/prefixes",
            "--dry-run"
        ])
        .status
        .code(),
        Some(1)
    );
    let mut args = g.run_args("launch");
    args.extend(["--log-dir", "game/logs"]);
    assert_eq!(g.output(&args).status.code(), Some(1));
    assert_eq!(fs::read_dir(&g.game).unwrap().count(), 1);
}

#[test]
fn prefix_inventory_saves_reset_and_delete_do_not_follow_links() {
    let g = Game::new(0x8664);
    let store = PrefixStore::new(&g.root.join("prefixes")).unwrap();
    assert!(store.list_prefixes().unwrap().is_empty());
    let p = store.reset_prefix("novel").unwrap().dir;
    let user = p.join("drive_c/users/wine");
    fs::create_dir_all(user.join("AppData/LocalLow")).unwrap();
    fs::create_dir(user.join("Saved Games")).unwrap();
    symlink(&g.game, user.join("Documents")).unwrap();
    fs::write(p.join("system.reg"), b"registry").unwrap();
    fs::write(p.join(".umeshu-prefix-v2"), b"2\n").unwrap();
    let info = store.get_prefix("novel").unwrap();
    assert!(info.initialized);
    assert_eq!(info.size_bytes, 10);
    assert_eq!(
        info.save_dirs,
        vec![user.join("AppData/LocalLow"), user.join("Saved Games")]
    );
    assert_eq!(store.list_prefixes().unwrap()[0].prefix_id, "novel");
    for id in ["..", ".", "a/b", "../game", "a\\b", ""] {
        assert!(store.delete_prefix(id).is_err());
    }
    symlink(&g.game, p.parent().unwrap().join("outside")).unwrap();
    assert!(store.reset_prefix("outside").is_err());
    assert!(store.delete_prefix("outside").is_err());
    let reset = store.reset_prefix("novel").unwrap();
    assert!(!reset.initialized);
    assert_eq!(fs::read_dir(p).unwrap().count(), 0);
    store.delete_prefix("novel").unwrap();
    assert!(store.list_prefixes().unwrap().is_empty());
    assert!(g.game.join("novel.exe").exists());
}

fn fps_plan(g: &Game) -> Value {
    let mut p = g.plan();
    p["live_controls"] =
        json!({"initial_target_fps":60,"supports_live_fps":true,"target_fps_file":"controls/fps"});
    p
}

#[test]
fn live_fps_normalizes_values_and_atomically_replaces_a_leaf_link() {
    let g = Game::new(0x8664);
    let p: LaunchPlan = serde_json::from_value(fps_plan(&g)).unwrap();
    let control = g.prefix().join("controls/fps");
    fs::create_dir_all(control.parent().unwrap()).unwrap();
    let source = g.game.join("old");
    fs::write(&source, b"original").unwrap();
    symlink(&source, &control).unwrap();
    for (request, expected) in [(-3, 0), (0, 0), (3, 15), (46, 46), (130, 120)] {
        assert_eq!(update_live_fps(&g.prefix(), &p, request).unwrap(), expected);
        assert_eq!(
            fs::read_to_string(&control).unwrap(),
            format!("{expected}\n")
        );
    }
    assert!(!control.is_symlink());
    assert_eq!(fs::read(source).unwrap(), b"original");
    assert_eq!(fs::read_dir(control.parent().unwrap()).unwrap().count(), 1);
}

#[test]
fn rpc_recovers_from_errors_and_dispatches_all_manager_methods() {
    let g = Game::new(0x14c);
    g.install_tools();
    let p = fps_plan(&g);
    fs::create_dir_all(g.prefix()).unwrap();
    let mut child = g
        .cmd()
        .args([
            "serve",
            "--prefix-root",
            "prefixes",
            "--wine",
            "./wine",
            "--wineserver",
            "./wineserver",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    fs::create_dir(g.game.join("Save")).unwrap();
    let calls = [
        ("info", json!({})),
        ("caps", json!({})),
        ("schema", json!({})),
        ("detect", json!({"game_dir":"game"})),
        (
            "plan",
            json!({"game_dir":"game","caps":{},"settings":{"prefix_id":"rpc"},"overrides":{"extra_args":["A"]}}),
        ),
        ("validate", json!({"plan":p})),
        ("live.set_fps", json!({"plan":p,"fps":4})),
        ("prefix.list", json!({})),
        ("prefix.info", json!({"id":"default"})),
        ("prefix.saves", json!({"prefix_id":"default"})),
        (
            "prefix.saves",
            json!({"prefix_id":"default","game_dir":"game"}),
        ),
        ("prefix.reset", json!({"id":"default"})),
        ("prefix.delete", json!({"id":"default"})),
        ("other", json!({})),
    ];
    let mut input = child.stdin.take().unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    writeln!(input, "malformed").unwrap();
    let malformed: Value = serde_json::from_str(&lines.next().unwrap().unwrap()).unwrap();
    assert_eq!(malformed["id"], Value::Null);
    assert_eq!(malformed["error"]["code"], "parse_error");
    for (i, (method, params)) in calls.into_iter().enumerate() {
        writeln!(input, "{}", json!({"id":i,"method":method,"params":params})).unwrap();
        let reply: Value = serde_json::from_str(&lines.next().unwrap().unwrap()).unwrap();
        assert_eq!(reply["id"], i);
        match method {
            "other" => assert_eq!(reply["error"]["code"], "method_not_found"),
            "plan" => assert_eq!(reply["ok"]["prefix_id"], "rpc"),
            "live.set_fps" => assert_eq!(reply["ok"]["fps"], 15),
            "prefix.saves" if params.get("game_dir").is_some() => {
                assert_eq!(reply["ok"], json!([g.game.join("Save")]))
            }
            "prefix.saves" => assert_eq!(reply["ok"], json!([])),
            _ => assert!(reply.get("ok").is_some(), "{reply}"),
        }
    }
    drop(input);
    assert!(child.wait().unwrap().success());
}

#[test]
fn launch_controls_are_flushed_and_reports_capture_stop_and_guest_output() {
    let g = Game::new(0x8664);
    g.install_tools();
    let mut p = fps_plan(&g);
    p["env"]["WAIT_FOR_STOP"] = json!("yes");
    p["prefix_env_paths"]["DXVK_SHADER_CACHE_PATH"] = json!("dxvk-cache");
    // The manager prepared this prefix earlier and no longer has the staging media.
    p["stage_files"] = json!([{"asset_id":"dxvk/x32/d3d9.dll","target_in_prefix":"drive_c/windows/syswow64/d3d9.dll","mode":"copy"}]);
    let staged = g.prefix().join("drive_c/windows/syswow64/d3d9.dll");
    fs::create_dir_all(staged.parent().unwrap()).unwrap();
    fs::write(staged, b"staged DLL").unwrap();
    g.save_plan(&p);
    let mut args = g.run_args("launch");
    args.extend(["--skip-prepare", "--log-dir", "logs"]);
    let mut child = g
        .cmd()
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut input = child.stdin.take().unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    let mut next = || serde_json::from_str::<Value>(&lines.next().unwrap().unwrap()).unwrap();
    let preparing = next();
    assert_eq!(preparing["event"], "preparing");
    assert_eq!(
        preparing["live_controls"],
        json!({"supports_live_fps":true,"initial_target_fps":60})
    );
    assert_eq!(next()["event"], "launched");
    assert!(g.prefix().join("dxvk-cache").is_dir());
    assert!(
        PrefixStore::new(&g.root.join("prefixes"))
            .unwrap()
            .delete_prefix("default")
            .is_err()
    );
    writeln!(input, "{}", json!({"cmd":"set_fps","fps":45})).unwrap();
    assert_eq!(next(), json!({"event":"fps_updated","fps":45}));
    assert_eq!(
        fs::read_to_string(g.prefix().join("controls/fps")).unwrap(),
        "45\n"
    );
    writeln!(input, "{}", json!({"cmd":"set_fps","fps":0})).unwrap();
    assert_eq!(next(), json!({"event":"fps_updated","fps":0}));
    assert_eq!(
        fs::read_to_string(g.prefix().join("controls/fps")).unwrap(),
        "0\n"
    );
    writeln!(input, "{}", json!({"cmd":"stop"})).unwrap();
    let exit = next();
    assert_eq!(exit["event"], "exited");
    assert_eq!(exit["stopped"], true);
    assert!(child.wait().unwrap().success());
    let session: Value = read_json(Path::new(exit["report"].as_str().unwrap())).unwrap();
    assert_eq!(session["abnormal"], false);
    assert!(
        fs::read_to_string(g.prefix().join("server-calls"))
            .unwrap()
            .contains("-k\n")
    );
}

#[test]
fn process_failures_and_usage_errors_have_distinct_exit_status() {
    let g = Game::new(0x8664);
    g.install_tools();
    let mut p = g.plan();
    p["env"]["GUEST_EXIT"] = json!("7");
    g.save_plan(&p);
    let mut args = g.run_args("launch");
    args.extend(["--log-dir", "logs"]);
    let out = g.output(&args);
    assert_eq!(out.status.code(), Some(1));
    let events = String::from_utf8(out.stdout)
        .unwrap()
        .lines()
        .map(|s| serde_json::from_str::<Value>(s).unwrap())
        .collect::<Vec<_>>();
    assert_eq!(events.len(), 3);
    assert_eq!(events[2]["exit_code"], 7);
    assert_eq!(events[2]["diagnostics"]["events"][0]["code"], "host.process.exit");
    assert_eq!(events[2]["diagnostics"]["events"][0]["native_code"]["value"], 7);
    let report: Value = read_json(&g.root.join("logs/session-report.json")).unwrap();
    assert_eq!(report["abnormal"], true);
    assert_eq!(
        fs::read_to_string(g.root.join("logs/stdout.log")).unwrap(),
        "game-stdout\n"
    );
    assert_eq!(
        fs::read_to_string(g.root.join("logs/stderr.log")).unwrap(),
        "game-stderr\n"
    );
    for args in [
        vec!["missing"],
        vec!["launch"],
        vec!["prefix", "delete", "--prefix-root", "prefixes"],
        vec!["schema", "--dry-run"],
    ] {
        let out = g.output(&args);
        assert_eq!(out.status.code(), Some(2));
        assert_eq!(
            serde_json::from_slice::<Value>(&out.stderr).unwrap()["error"]["code"],
            "usage_error"
        );
    }
}

#[test]
fn diagnostics_survive_secondary_cleanup_and_report_failures() {
    let g = Game::new(0x8664);
    g.install_tools();
    g.save_plan(&g.plan());
    g.json(&g.run_args("prepare"));
    g.script("wineserver",r#"#!/bin/sh
if test "$1" = "-p2"; then exit 5; fi
if test "$1" = "-w"; then exit 6; fi
exit 0
"#);
    fs::create_dir_all(g.root.join("logs/session-report.json")).unwrap();
    let mut args = g.run_args("launch");
    args.extend(["--skip-prepare", "--log-dir", "logs", "--diagnostic-events"]);
    let out = g.output(&args);
    assert!(!out.status.success());
    let events: Vec<Value> = String::from_utf8(out.stdout).unwrap().lines()
        .map(|s| serde_json::from_str(s).unwrap()).collect();
    let exit = events.last().unwrap();
    assert_eq!(exit["event"], "exited");
    assert_eq!(exit["report_saved"], false);
    assert_eq!(events.first().unwrap()["session_id"], exit["session_id"]);
    let d = &exit["diagnostics"];
    let records = d["events"].as_array().unwrap();
    assert_eq!(records.iter().find(|e| e["id"] == d["primary_id"]).unwrap()["code"], "host.wineserver.failed");
    assert!(records.iter().any(|e| e["code"]=="host.wineserver.stop_failed"));
    assert!(records.iter().any(|e| e["code"]=="host.report.write_failed"));
    assert_eq!(events.iter().filter(|e| e["event"]=="diagnostic").count(), records.len());
    assert_eq!(serde_json::from_slice::<Value>(&out.stderr).unwrap()["error"]["diagnostics"], *d);
}

#[test]
fn early_launch_error_preserves_plan_field_without_starting_the_game() {
    let g = Game::new(0x8664);
    g.install_tools();
    let mut plan = g.plan();
    plan["schema_version"] = json!(12345);
    g.save_plan(&plan);
    let out = g.output(&g.run_args("launch"));
    assert!(!out.status.success());
    assert!(out.stdout.is_empty());
    let reply: Value = serde_json::from_slice(&out.stderr).unwrap();
    assert_eq!(reply["error"]["code"], "runtime_error");
    let event = &reply["error"]["diagnostics"]["events"][0];
    assert_eq!(event["code"],"plan.schema_version");
    assert_eq!(event["details"]["version"],12345);
}

#[test]
fn nonzero_launcher_hands_off_without_killing_its_game() {
    let g = Game::new(0x8664);
    g.script(
        "wine",
        r#"#!/bin/sh
if test "$1" = --version; then echo wine-test; exit; fi
(sleep 0.3; touch "$WINEPREFIX/done") &
exit 7
"#,
    );
    g.script(
        "wineserver",
        r#"#!/bin/sh
case "$1" in
-k) test -f "$WINEPREFIX/done" || touch "$WINEPREFIX/killed-early";;
-w) for i in 1 2 3 4 5 6 7 8 9 10; do
        test -f "$WINEPREFIX/done" && exit 0
        sleep 0.1
    done
    exit 1;;
esac
"#,
    );
    fs::create_dir_all(g.prefix()).unwrap();
    g.save_plan(&fps_plan(&g));
    let mut args = g.run_args("launch");
    args.extend(["--skip-prepare", "--log-dir", "logs"]);
    let out = g.output(&args);
    assert!(!g.prefix().join("killed-early").exists());
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let report: Value = read_json(&g.root.join("logs/session-report.json")).unwrap();
    assert_eq!(report["exit_code"], 7);
    assert_eq!(report["abnormal"], false);
    assert_eq!(report["handed_off"], true);
}

#[test]
fn launch_waits_for_wineserver_session_after_entry_launcher_exits_cleanly() {
    let g = Game::new(0x8664);
    g.script(
        "wine",
        r#"#!/bin/sh
set -eu
case "$1" in
--version) echo wine-test; exit;;
esac
echo "$1" >> "$WINEPREFIX/calls"
# Simulate a launcher that spawns the real game inside the prefix and exits 0 immediately.
touch "$WINEPREFIX/launcher-exited"
exit 0
"#,
    );
    g.script(
        "wineserver",
        r#"#!/bin/sh
set -eu
echo "$1" >> "$WINEPREFIX/server-calls"
if test "$1" = -k; then
    touch "$WINEPREFIX/session-done"
fi
if test "$1" = -w && test -f "$WINEPREFIX/launcher-exited" && test ! -f "$WINEPREFIX/session-done"; then
    while test ! -f "$WINEPREFIX/session-done"; do
        sleep 0.05
    done
fi
"#,
    );
    let p = fps_plan(&g);
    fs::create_dir_all(g.prefix()).unwrap();
    g.save_plan(&p);

    // 1. Launcher exits 0; session stays alive, accepts live set_fps, and exits cleanly once child finishes.
    let mut args = g.run_args("launch");
    args.extend(["--skip-prepare", "--log-dir", "logs-handoff"]);
    let mut child = g
        .cmd()
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut input = child.stdin.take().unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    let mut next = || serde_json::from_str::<Value>(&lines.next().unwrap().unwrap()).unwrap();
    assert_eq!(next()["event"], "preparing");
    assert_eq!(next()["event"], "launched");

    // Wait for entry launcher to finish and enter wineserver -w phase.
    for _ in 0..100 {
        if g.prefix().join("launcher-exited").is_file() {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    assert!(g.prefix().join("launcher-exited").is_file());
    // wineserver -k must NOT have been called while the child game session is still running.
    let server_calls_during = fs::read_to_string(g.prefix().join("server-calls")).unwrap();
    assert!(!server_calls_during.contains("-k\n"), "{server_calls_during}");
    assert!(server_calls_during.contains("-p2\n"), "{server_calls_during}");

    // Live FPS control still works after the entry launcher has exited.
    writeln!(input, "{}", json!({"cmd":"set_fps","fps":30})).unwrap();
    assert_eq!(next(), json!({"event":"fps_updated","fps":30}));
    assert_eq!(
        fs::read_to_string(g.prefix().join("controls/fps")).unwrap(),
        "30\n"
    );

    // Signal that the spawned game process has finished.
    fs::write(g.prefix().join("session-done"), b"done").unwrap();
    let exit = next();
    assert_eq!(exit["event"], "exited");
    assert_eq!(exit["stopped"], false);
    assert_eq!(exit["abnormal"], false);
    assert_eq!(exit["exit_code"], 0);
    assert!(child.wait().unwrap().success());

    // 2. Sending stop while waiting on wineserver -w terminates the session and runs wineserver -k.
    fs::remove_file(g.prefix().join("session-done")).unwrap();
    fs::remove_file(g.prefix().join("launcher-exited")).unwrap();
    fs::remove_file(g.prefix().join("server-calls")).unwrap();
    let mut args = g.run_args("launch");
    args.extend(["--skip-prepare", "--log-dir", "logs-stop-phase2"]);
    let mut child = g
        .cmd()
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut input = child.stdin.take().unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    let mut next = || serde_json::from_str::<Value>(&lines.next().unwrap().unwrap()).unwrap();
    assert_eq!(next()["event"], "preparing");
    assert_eq!(next()["event"], "launched");
    for _ in 0..100 {
        if g.prefix().join("launcher-exited").is_file() {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    writeln!(input, "{}", json!({"cmd":"stop"})).unwrap();
    let exit = next();
    assert_eq!(exit["event"], "exited");
    assert_eq!(exit["stopped"], true);
    assert_eq!(exit["abnormal"], false);
    assert!(child.wait().unwrap().success());
    let server_calls_after = fs::read_to_string(g.prefix().join("server-calls")).unwrap();
    assert!(server_calls_after.contains("-k\n"), "{server_calls_after}");
}

#[test]
fn prepares_detected_disc_and_launches_explicit_batch_with_raised_soft_limit() {
    let g = Game::new(0x14c);
    g.install_tools();
    fs::write(g.game.join("Start Game.BAT"), b"@echo off").unwrap();
    // One primary volume, terminator, and an empty root directory.
    let mut iso = vec![0; 19 * 2048];
    for (sector, kind) in [(16, 1), (17, 255)] {
        let base = sector * 2048;
        iso[base] = kind;
        iso[base + 1..base + 6].copy_from_slice(b"CD001");
        iso[base + 6] = 1;
    }
    let descriptor = &mut iso[16 * 2048..17 * 2048];
    descriptor[128..132].copy_from_slice(&[0, 8, 8, 0]);
    descriptor[156] = 34;
    descriptor[158..162].copy_from_slice(&18u32.to_le_bytes());
    descriptor[166..170].copy_from_slice(&2048u32.to_le_bytes());
    descriptor[181] = 2;
    descriptor[188] = 1;
    fs::write(g.game.join("Disc.ISO"), &iso).unwrap();
    let mut p = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--settings-json",
        r#"{"executable":"Start Game.BAT","extra_args":["two words","last"]}"#,
    ]);
    assert_eq!(p["disc_image"], "Disc.ISO");
    p["stage_files"] = json!([]);
    g.save_plan(&p);
    let mut args = g.run_args("launch");
    args.push("--dry-run");
    let report = g.json(&args);
    let batch = format!(
        "Z:{}",
        g.game
            .join("Start Game.BAT")
            .display()
            .to_string()
            .replace('/', "\\")
    );
    assert_eq!(
        &report["command"].as_array().unwrap()[1..],
        &["cmd.exe", "/c", "@", &batch, "two words", "last"]
    );
    assert!(!g.prefix().exists());
    g.json(&g.run_args("prepare"));
    assert!(g.prefix().join("dosdevices/d:").is_dir());
    assert!(
        fs::read_to_string(g.prefix().join("system.reg"))
            .unwrap()
            .contains("\"d:\"=\"cdrom\"")
    );
    assert_eq!(fs::read(g.game.join("Disc.ISO")).unwrap(), iso);
    let drive = g.prefix().join("dosdevices/d:");
    let cache = drive.canonicalize().unwrap();
    let external = g.root.join("external.iso");
    fs::write(&external, iso).unwrap();
    let mut explicit = g.run_args("prepare");
    explicit.extend(["--disc-image", external.to_str().unwrap(), "--dry-run"]);
    assert_eq!(g.json(&explicit)["disc_image"], external.to_str().unwrap());

    g.script("wine", "#!/bin/sh\ncase \"$1\" in --version) echo wine-test;; cmd.exe) ulimit -Sn > \"$WINEPREFIX/soft\"; ulimit -Hn > \"$WINEPREFIX/hard\";; esac\n");
    let mut args = g.run_args("launch");
    args.push("--skip-prepare");
    let out = Command::new("sh")
        .current_dir(&g.root)
        .args([
            "-c",
            "ulimit -Sn 256 && exec \"$@\"",
            "launch",
            env!("CARGO_BIN_EXE_umeshu-backend"),
        ])
        .args(args)
        .output()
        .unwrap();
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let soft = fs::read_to_string(g.prefix().join("soft")).unwrap();
    let hard = fs::read_to_string(g.prefix().join("hard")).unwrap();
    assert_eq!(
        soft.trim().parse::<u64>().unwrap(),
        hard.trim().parse::<u64>().unwrap_or(u64::MAX).min(8192)
    );
    assert!(!drive.is_symlink());
    p["disc_image"] = Value::Null;
    g.save_plan(&p);
    g.json(&g.run_args("prepare"));
    assert!(!drive.is_symlink());
    assert!(cache.is_dir());
    symlink(&g.game, &drive).unwrap();
    g.json(&g.run_args("prepare"));
    assert_eq!(fs::read_link(drive).unwrap(), g.game);
    // Removing a prefix containing read-only cached directories must still succeed.
    PrefixStore::new(&g.root.join("prefixes"))
        .unwrap()
        .delete_prefix("default")
        .unwrap();
}

const GUEST_MARKER: &str = "runtime/wine/.umeshu-guest-experimental";

fn assert_modes(report: &Value, shared: Option<&str>, guest: Option<&str>) {
    assert_eq!(report["env"]["UMESHU_SHARED_DATA_MODE"].as_str(), shared);
    assert_eq!(report["env"]["UMESHU_GUEST32_MODE"].as_str(), guest);
}

#[test]
fn macos_guest_modes_follow_the_selected_loader() {
    let g = Game::new(0x14c);
    let app = g.install_macos_loader();
    let loader = app.join("MacOS/wine");
    let profile = app.join("embedded.provisionprofile");
    let plan = |extra: &[&str]| {
        let mut args = vec!["plan", "--game-dir", "game", "--caps-file", "caps.json", "--runtime-dir", "runtime"];
        args.extend(extra);
        g.json(&args)
    };
    let explicit = r#"{"env_overrides":{"UMESHU_SHARED_DATA_MODE":"relocated","UMESHU_GUEST32_MODE":"window"}}"#;
    for (marked, signed) in [(false, false), (false, true), (true, true), (true, false)] {
        if marked {
            fs::write(g.root.join(GUEST_MARKER), "experimental").unwrap();
        }
        if signed {
            fs::write(&profile, "profile").unwrap();
        } else if profile.exists() {
            fs::remove_file(&profile).unwrap();
        }
        let expected = marked && !signed;
        let check = |v: &Value| assert_modes(v, expected.then_some("relocated"), expected.then_some("window"));
        check(&plan(&[]));
        assert_modes(&plan(&["--settings-json", explicit]), Some("relocated"), Some("window"));
        g.save_plan(&g.plan());
        for verb in ["prepare", "launch"] {
            let mut args = g.bundled_args(verb);
            args.extend(["--plan-file", "plan.json", "--dry-run"]);
            check(&g.json(&args));
        }
        for wine in ["runtime/wine/bin/wine", loader.to_str().unwrap()] {
            let args = ["launch", "--game-dir", "game", "--prefix-root", "prefixes", "--dry-run",
                "--plan-file", "plan.json", "--wine", wine, "--wineserver", "runtime/wine/bin/wineserver"];
            check(&g.json(&args));
        }
    }
    let partial = r#"{"env_overrides":{"UMESHU_GUEST32_MODE":"identity"}}"#;
    assert_modes(&plan(&["--settings-json", partial]), Some("relocated"), Some("identity"));

    // An Android plan without Turnip must stay unchanged even during a desktop dry run.
    fs::write(g.root.join("caps.json"), r#"{"platform":"android","host_arch":"aarch64"}"#).unwrap();
    assert_modes(&plan(&[]), None, None);
    let mut args = g.bundled_args("launch");
    args.extend(["--dry-run", "--caps-file", "caps.json"]);
    assert_modes(&g.json(&args), None, None);

    // The experiment marker alone also exists on Android.
    fs::write(g.root.join("caps.json"), "{}").unwrap();
    fs::remove_file(loader).unwrap();
    assert_modes(&plan(&[]), None, None);
}

#[test]
fn release_guest_modes_match_across_wineboot_and_game() {
    for arch in [0x14c, 0x8664] {
        let g = Game::new(arch);
        g.install_macos_loader();
        fs::write(g.root.join("runtime/wine/.umeshu-guest-relocated"), "relocated\n").unwrap();
        let saved = g.plan();
        assert_modes(&saved, None, None);
        g.save_plan(&saved);
        let overrides = r#"{"prefix_id":"custom","env_overrides":{"UMESHU_SHARED_DATA_MODE":"fixed","UMESHU_GUEST32_MODE":"identity"}}"#;
        fs::write(g.root.join("custom.json"), overrides).unwrap();
        let from_file = ["--plan-file", "plan.json"];
        let fresh = ["--caps-file", "caps.json", "--settings-json", r#"{"prefix_id":"fresh"}"#];
        let custom = ["--plan-file", "plan.json", "--overrides-file", "custom.json"];
        for (prefix, shared, guest, extra) in [
            ("default", "relocated", "window", &from_file[..]),
            ("fresh", "relocated", "window", &fresh),
            ("custom", "fixed", "identity", &custom),
        ] {
            let prepare = prefix == "default";
            let mut args = g.bundled_args(if prepare { "prepare" } else { "launch" });
            args.extend(extra);
            let report = if prepare {
                g.json(&args)
            } else {
                args.extend(["--log-dir", prefix]);
                let out = g.output(&args);
                assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
                let session: Value = read_json(&g.root.join(prefix).join("session-report.json")).unwrap();
                session["plan"].clone()
            };
            assert_modes(&report, Some(shared), Some(guest));
            let log = fs::read_to_string(g.root.join("prefixes").join(prefix).join("guest-modes")).unwrap();
            for op in ["-p60", "wineboot"] {
                assert!(log.contains(&format!("{op}:{shared}:{guest}\n")), "{log}");
            }
            if !prepare {
                let exe = g.game.join("novel.exe");
                assert!(log.contains(&format!("{}:{shared}:{guest}\n", exe.display())), "{log}");
            }
        }
    }
}

#[test]
fn incomplete_wow64_prefix_is_retried_before_launch() {
    for machine in [0x14c, 0x8664] {
        let g = Game::new(machine);
        g.install_tools();
        g.script("wine", r#"#!/bin/sh
echo "$1" >> "$WINEPREFIX/calls"
if test "$1" = wineboot; then touch "$WINEPREFIX/booted"; fi
"#);
        let mut plan = g.plan();
        if machine == 0x8664 {
            plan["stage_files"] = json!([{"asset_id":"fex/libwow64fex.dll",
                "target_in_prefix":"drive_c/windows/system32/xtajit.dll", "mode":"copy", "optional":true}]);
        }
        g.save_plan(&plan);
        let kernel = g.prefix().join("drive_c/windows/syswow64/kernel32.dll");
        let stamp = g.prefix().join(".umeshu-prefix-v2");
        let calls = || fs::read_to_string(g.prefix().join("calls")).unwrap();
        for verb in ["prepare", "launch"] {
            let out = g.output(&g.run_args(verb));
            assert_eq!(out.status.code(), Some(1));
            let err: Value = serde_json::from_slice(&out.stderr).unwrap();
            assert!(err["error"]["message"].as_str().unwrap().contains("syswow64/kernel32.dll"), "{err}");
            assert!(g.prefix().join("system.reg").is_file());
            assert!(!kernel.exists() && !stamp.exists());
            assert!(!g.prefix().join(".umeshu-fonts-v3").exists());
            assert!(!g.prefix().join(".update-timestamp").exists());
            let server = fs::read_to_string(g.prefix().join("server-calls")).unwrap();
            assert!(server.ends_with("-k\n-w\n"));
            assert!(!calls().contains("novel.exe"));
        }
        g.install_tools();
        g.json(&g.run_args("prepare"));
        assert!(kernel.is_file() && stamp.is_file());
        let before = calls();
        g.json(&g.run_args("prepare"));
        assert_eq!(calls(), before);
    }
}

#[test]
fn wine_updates_are_disabled_for_migrated_and_reused_prefixes() {
    let g = Game::new(0x14c);
    g.install_tools();
    g.save_plan(&g.plan());
    let update = g.prefix().join(".update-timestamp");
    let boot_count = || fs::read_to_string(g.prefix().join("calls")).unwrap()
        .lines().filter(|call| *call == "wineboot").count();
    let check = || assert_eq!(fs::read_to_string(&update).unwrap(), "disable\n");
    g.json(&g.run_args("prepare"));
    check();
    for skip in [false, true] {
        fs::write(&update, "123456\n").unwrap();
        let mut args = g.run_args("launch");
        if skip {
            args.push("--skip-prepare");
        }
        assert!(g.output(&args).status.success());
        check();
        assert!(g.output(&args).status.success());
        assert_eq!(boot_count(), 1);
    }
    // Resetting a managed prefix must still allow an explicit wineboot.
    fs::remove_file(g.prefix().join(".umeshu-prefix-v2")).unwrap();
    g.json(&g.run_args("prepare"));
    check();
    assert_eq!(boot_count(), 2);
}

#[test]
fn display_cli_params_resolve_plan_consistently_and_preserve_headless_defaults() {
    let g = Game::new(0x14c);
    g.install_tools();

    // Headless defaults stay deterministic when no display flags are supplied.
    let default_caps = g.json(&["caps"]);
    assert_eq!(default_caps["display"]["width_px"], 0);
    assert_eq!(default_caps["display"]["height_px"], 0);
    assert_eq!(default_caps["display"]["refresh_mhz"], 0);
    let default_plan = g.plan();
    assert_eq!(
        default_plan["display"],
        json!({"virtual_width": 1920, "virtual_height": 1080, "max_refresh_mhz": 60000})
    );

    // Explicit host display caps flow through caps, plan, and launch session reports.
    let retina_caps = g.json(&[
        "caps",
        "--display-width",
        "3024",
        "--display-height",
        "1964",
        "--display-refresh-mhz",
        "120000",
        "--display-density-dpi",
        "144",
    ]);
    assert_eq!(
        retina_caps["display"],
        json!({"width_px": 3024, "height_px": 1964, "refresh_mhz": 120000, "density_dpi": 144})
    );

    let retina_plan = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--display-width",
        "3024",
        "--display-height",
        "1964",
        "--display-refresh-mhz",
        "120000",
    ]);
    assert_eq!(
        retina_plan["display"],
        json!({"virtual_width": 3024, "virtual_height": 1964, "max_refresh_mhz": 120000})
    );

    let portrait_plan = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--display-width",
        "1440",
        "--display-height",
        "2560",
        "--display-refresh-mhz",
        "144000",
    ]);
    assert_eq!(
        portrait_plan["display"],
        json!({"virtual_width": 2560, "virtual_height": 1440, "max_refresh_mhz": 144000})
    );

    let small_plan = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--display-width",
        "1440",
        "--display-height",
        "900",
        "--display-refresh-mhz",
        "75000",
    ]);
    assert_eq!(
        small_plan["display"],
        json!({"virtual_width": 1920, "virtual_height": 1080, "max_refresh_mhz": 75000})
    );

    let explicit_virtual = g.json(&[
        "plan",
        "--game-dir",
        "game",
        "--caps-file",
        "caps.json",
        "--display-width",
        "3024",
        "--display-height",
        "1964",
        "--display-refresh-mhz",
        "120000",
        "--settings-json",
        r#"{"virtual_desktop":{"width":1280,"height":720}}"#,
    ]);
    assert_eq!(
        explicit_virtual["display"],
        json!({"virtual_width": 1280, "virtual_height": 720, "max_refresh_mhz": 120000})
    );

    let launch_out = g.output(&[
        "launch",
        "--game-dir",
        "game",
        "--prefix-root",
        "prefixes",
        "--caps-file",
        "caps.json",
        "--wine",
        "./wine",
        "--wineserver",
        "./wineserver",
        "--log-dir",
        "logs-display",
        "--display-width",
        "3024",
        "--display-height",
        "1964",
        "--display-refresh-mhz",
        "120000",
        "--display-density-dpi",
        "144",
    ]);
    assert!(
        launch_out.status.success(),
        "{}",
        String::from_utf8_lossy(&launch_out.stderr)
    );
    let session: Value = read_json(&g.root.join("logs-display/session-report.json")).unwrap();
    assert_eq!(
        session["plan"]["display"],
        json!({"virtual_width": 3024, "virtual_height": 1964, "max_refresh_mhz": 120000})
    );

    // Invalid display flag combinations fail cleanly as usage errors.
    g.save_plan(&default_plan);
    for invalid in [
        &["plan", "--game-dir", "game", "--display-width", "1920"][..],
        &[
            "plan",
            "--game-dir",
            "game",
            "--display-width",
            "0",
            "--display-height",
            "1080",
        ][..],
        &[
            "plan",
            "--game-dir",
            "game",
            "--display-refresh-mhz",
            "0",
        ][..],
        &[
            "launch",
            "--game-dir",
            "game",
            "--prefix-root",
            "prefixes",
            "--plan-file",
            "plan.json",
            "--display-width",
            "3024",
            "--display-height",
            "1964",
        ][..],
    ] {
        let out = g.output(invalid);
        assert_eq!(out.status.code(), Some(2), "{invalid:?}");
    }
}

fn template_fixture() -> (Game, PathBuf) {
    let game = Game::new(0x14c);
    let wine = game.install_bundled_tools().join("wine");
    for file in [
        "share/wine/wine.inf",
        "lib/wine/i386-windows/kernel32.dll",
        "lib/wine/aarch64-windows/kernel32.dll",
        "lib/wine/i386-windows/user32.dll",
    ] {
        let path = wine.join(file);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, file).unwrap();
    }
    game.save_plan(&game.plan());
    (game, wine)
}

#[test]
fn bundled_prefix_is_private_relocatable_and_repairs_only_damaged_hives() {
    let (g, wine) = template_fixture();
    let tpl = wine.join("prefix-template");
    fs::create_dir(&tpl).unwrap();
    fs::write(
        tpl.join("template.json"),
        r#"{"schema_version":1,"arch":"arm64","wow64":true,"platform":"macos"}"#,
    )
    .unwrap();
    for name in ["user.reg", "system.reg", "userdef.reg"] {
        fs::write(tpl.join(name), "WINE REGISTRY Version 2\n\n#arch=win64\n\n[Test] 0\n\"User\"=\"__UMESHU_WINE_USER__\"\n").unwrap();
    }
    let mut args = g.bundled_args("prepare");
    args.extend(["--plan-file", "plan.json"]);
    let prepare = || {
        g.run_json(
            g.cmd()
                .args(&args)
                .env("HOME", &g.root)
                .env("USER", "TestUser"),
        )
    };
    prepare();
    let prefix = g.prefix();
    let system = prefix.join("system.reg");
    let dll = prefix.join("drive_c/windows/syswow64/user32.dll");
    assert!(!dll.is_symlink());
    assert!(fs::read_to_string(&system).unwrap().contains("TestUser"));
    assert!(!prefix.join("calls").exists() && !prefix.join("server-calls").exists());
    assert_eq!(
        fs::read_to_string(prefix.join(".update-timestamp")).unwrap(),
        "disable\n"
    );
    fs::write(&dll, "private replacement").unwrap();
    let current = fs::read_to_string(&system).unwrap() + "\n[Private] 0\n\"UserValue\"=\"keep\"\n";
    fs::write(&system, current).unwrap();
    fs::write(prefix.join("user.reg"), "damaged").unwrap();
    fs::remove_file(prefix.join("userdef.reg")).unwrap();
    prepare();
    assert!(fs::read_to_string(&system).unwrap().contains("UserValue"));
    assert_eq!(fs::read_to_string(&dll).unwrap(), "private replacement");
    assert_ne!(
        fs::read_to_string(wine.join("lib/wine/i386-windows/user32.dll")).unwrap(),
        "private replacement"
    );
    assert_eq!(
        fs::read_to_string(prefix.join("user.reg.umeshu-backup-1")).unwrap(),
        "damaged"
    );
    assert!(umeshu_host::prefix_ops::valid_template(&prefix, None));
    assert!(
        fs::read_to_string(tpl.join("system.reg"))
            .unwrap()
            .contains("__UMESHU_WINE_USER__")
    );
    // A runtime gain of Mac Japanese NLS must repair the existing prefix
    // even when the Wine version and wine.inf were not modified.
    let nls = wine.join("share/wine/nls");
    fs::create_dir(&nls).unwrap();
    fs::write(nls.join("c_10001.nls"), "Mac Japanese").unwrap();
    let save = prefix.join("drive_c/users/TestUser/Saved Games/save.dat");
    fs::write(&save, "keep").unwrap();
    prepare();
    for dir in ["system32", "syswow64"] {
        let installed = prefix.join("drive_c/windows").join(dir).join("c_10001.nls");
        assert_eq!(fs::read_to_string(installed).unwrap(), "Mac Japanese");
    }
    assert_eq!(fs::read_to_string(save).unwrap(), "keep");
    assert!(fs::read_to_string(&system).unwrap().contains("UserValue"));
    assert_eq!(fs::read_to_string(&dll).unwrap(), "private replacement");
    assert!(!prefix.join("calls").exists() && !prefix.join("server-calls").exists());
    assert!(!g.root.join("Library/Caches").exists());
}

#[test]
fn missing_or_incompatible_template_boots_once_per_wine_revision() {
    let (g, wine) = template_fixture();
    let tpl = wine.join("prefix-template");
    fs::create_dir(&tpl).unwrap();
    fs::write(
        tpl.join("template.json"),
        r#"{"schema_version":1,"arch":"arm64","wow64":true,"platform":"android"}"#,
    )
    .unwrap();
    for name in ["user.reg", "system.reg", "userdef.reg"] {
        fs::write(tpl.join(name), "WINE REGISTRY Version 2\n\n#arch=win64\n").unwrap();
    }
    g.script(
        "runtime/wine/bin/wine",
        r#"#!/bin/sh
set -eu
test "$1" = wineboot && test "$2" = --init
test "$UMESHU_WINEBOOT_QUIET" = 1
test ! -e "$WINEPREFIX/.update-timestamp"
echo boot >> "$HOME/boot-count"
for file in user.reg system.reg userdef.reg; do
    printf 'WINE REGISTRY Version 2\n\n#arch=win64\n' > "$WINEPREFIX/$file"
done
touch "$WINEPREFIX/drive_c/windows/syswow64/kernel32.dll"
"#,
    );
    let prepare = |id: &str| {
        let mut plan = g.plan();
        plan["prefix_id"] = json!(id);
        g.save_plan(&plan);
        let mut args = g.bundled_args("prepare");
        args.extend(["--plan-file", "plan.json"]);
        g.run_json(g.cmd().args(&args).env("HOME", &g.root))
    };
    prepare("a");
    prepare("b");
    assert_eq!(
        fs::read_to_string(g.root.join("boot-count")).unwrap(),
        "boot\n"
    );
    fs::write(wine.join("share/wine/wine.inf"), "revision two").unwrap();
    prepare("c");
    assert_eq!(
        fs::read_to_string(g.root.join("boot-count")).unwrap(),
        "boot\nboot\n"
    );
    assert_eq!(
        PrefixStore::new(&g.root.join("prefixes"))
            .unwrap()
            .list_prefixes()
            .unwrap()
            .len(),
        3
    );
}
