//! Resolve, prepare and supervise a desktop Wine launch.
pub use crate::paths::{resolve_inside_dir, resolve_target_in_prefix};
pub use crate::store::{PrefixInfo, PrefixStore, discover_save_dirs};
use crate::{
    Result,
    paths::{location, reject_link, write_atomic},
    probe::{DXMT_BRIDGE, DXMT_UNIX, Runtime},
    registry,
    store::{PrefixLock, lock_prefix},
};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::{
    collections::BTreeMap,
    env,
    fs::{self, File},
    io,
    os::unix::process::{CommandExt, ExitStatusExt},
    path::{Path, PathBuf},
    process::{Child, Command, ExitStatus, Stdio},
    sync::mpsc::{Receiver, RecvTimeoutError},
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};
use umeshu_host::{diagnostic_wire::DiagnosticReceiver, diagnostics, prefix_ops};
use umeshu_launch::{LaunchPlan, StageMode, SurfaceBackendKind, validate_plan};

/// Filesystem locations and runtime used by one launch or preparation.
pub struct Executor<'a> {
    /// Imported game directory, read only to the executor.
    pub game_dir: &'a Path,
    /// Parent directory containing managed Wine prefixes.
    pub prefix_root: &'a Path,
    /// Selected Wine tools and asset tree.
    pub runtime: &'a Runtime,
    /// Session output directory, or a fresh directory inside the prefix.
    pub log_dir: Option<&'a Path>,
}

/// One resolved stage declaration.
#[derive(Clone, Serialize)]
pub struct StageAction {
    /// Asset declaration from the plan.
    pub asset_id: String,
    /// Existing source file, absent for a missing optional asset.
    pub source: Option<PathBuf>,
    /// Absolute destination inside the prefix.
    pub target: PathBuf,
    /// Requested staging mechanism.
    pub mode: StageMode,
    /// Whether a missing asset can be skipped.
    pub optional: bool,
}
/// One resolved configuration-file declaration.
#[derive(Clone, Serialize)]
pub struct WriteAction {
    /// Absolute destination inside the prefix.
    pub target: PathBuf,
    /// Complete UTF-8 file content.
    pub contents: String,
    /// Replace an existing file when true.
    pub overwrite: bool,
}
/// Complete preflight result; constructing this report performs no writes or Wine calls.
#[derive(Clone, Serialize)]
pub struct DryRunReport {
    /// Loader, absolute executable, and each individual argument.
    pub command: Vec<String>,
    /// Resolved read-only CD-ROM image for the preparation phase.
    pub disc_image: Option<PathBuf>,
    /// Game process working directory.
    pub working_dir: PathBuf,
    /// Managed Wine prefix.
    pub prefix_dir: PathBuf,
    /// Effective environment passed to Wine.
    pub env: BTreeMap<String, String>,
    /// Resolved stage declarations, including optional missing assets.
    pub stage_actions: Vec<StageAction>,
    /// Resolved generated files.
    pub write_actions: Vec<WriteAction>,
    /// Text of the UTF-16LE registry import before encoding.
    pub registry_reg_preview: String,
    /// Commands to execute with Wine after the prefix is configured.
    pub pre_commands: Vec<Vec<String>>,
}

fn asset(id: &str, game: &Path, runtime: &Runtime) -> Result<Option<PathBuf>> {
    let p = if let Some(rel) = id.strip_prefix("game_font:") {
        resolve_inside_dir(game, rel)?
    } else if let Some(path) = id
        .strip_prefix("system_font:")
        .or_else(|| id.strip_prefix("file:"))
    {
        std::path::absolute(path)?
    } else {
        let Some(dir) = runtime.runtime_dir.as_ref() else {
            return Ok(None);
        };
        let alternatives = match id {
            "dxmt/dxmt_native.so" => DXMT_UNIX,
            "dxmt/x32-native/dxmt_native.dll" => DXMT_BRIDGE,
            _ => &[],
        };
        if let Some(path) = alternatives.iter().find(|path| dir.join(path).is_file()) {
            resolve_inside_dir(dir, path)?
        } else if id == "cnc-ddraw/ddraw.dll" && dir.join("ddraw.dll").is_file() {
            resolve_inside_dir(dir, "ddraw.dll")?
        } else if id == "cnc-ddraw/ddraw.dll"
            || id == "dxmt/winemetal.so"
            || [
                "dxvk/x32/",
                "dxvk/x64/",
                "dxvk/arm64ec/",
                "fex/",
                "dxmt/x32/",
                "dxmt/x32-native/",
                "dxmt/x64/",
                "dxmt/arm64ec/",
            ]
            .iter()
            .any(|s| id.starts_with(s))
        {
            resolve_inside_dir(dir, id)?
        } else {
            return Ok(None);
        }
    };
    Ok(p.is_file().then_some(p))
}

const WMGL_LIBRARY: &str = "UMESHU_WMGL_LIBRARY";
const WMGL_CRASH_HANDLER: &str = "WINEMETALGL_CRASH_HANDLER";
const MACOS_OPENGL: &str = "UMESHU_MACOS_OPENGL";

/// Resolve from the current bundle even for saved GDI plans. Launchers can
/// start a GL child long after the initial executable has been classified.
fn configure_macos_opengl(vars: &mut BTreeMap<String, String>, runtime: &Runtime) -> Result<()> {
    let host = vars
        .get("UMESHU_MACOS_PRESENT")
        .is_some_and(|v| v == "host")
        && vars
            .get("UMESHU_HOST_SOCKET")
            .is_some_and(|v| !v.is_empty());
    let requested = match vars.get(MACOS_OPENGL) {
        Some(v) => Some(v.clone()),
        None => match env::var(MACOS_OPENGL) {
            Ok(v) => Some(v),
            Err(env::VarError::NotPresent) => None,
            Err(env::VarError::NotUnicode(_)) => return Err("invalid UMESHU_MACOS_OPENGL".into()),
        },
    };
    match requested.as_deref() {
        Some("apple") => {}
        Some("winemetalgl") if !host => {
            return Err("WineMetalGL requires macOS host presentation and a host socket".into());
        }
        None | Some("winemetalgl") => {
            if !host {
                return Ok(());
            }
            let library = runtime
                .runtime_dir
                .as_deref()
                .map(|root| resolve_inside_dir(root, "winemetalgl/libwinemetalgl.dylib"))
                .transpose()?;
            if let Some(path) = library.filter(|p| p.is_file()) {
                if path.metadata()?.len() == 0 {
                    return Err("WineMetalGL library is empty".into());
                }
                vars.insert(
                    WMGL_LIBRARY.into(),
                    path.to_str().ok_or("invalid WineMetalGL path")?.into(),
                );
                vars.insert(WMGL_CRASH_HANDLER.into(), "0".into());
                vars.insert(MACOS_OPENGL.into(), "winemetalgl".into());
                return Ok(());
            }
            if requested.is_some() {
                return Err(
                    "WineMetalGL requested but runtime/winemetalgl/libwinemetalgl.dylib is missing"
                        .into(),
                );
            }
        }
        _ => return Err("UMESHU_MACOS_OPENGL must be apple or winemetalgl".into()),
    }
    vars.insert(MACOS_OPENGL.into(), "apple".into());
    Ok(())
}

/// Construct the child environment from desktop session variables and the plan.
pub fn build_desktop_env(
    prefix: &Path,
    plan: &LaunchPlan,
    runtime: &Runtime,
) -> Result<BTreeMap<String, String>> {
    let mut vars = BTreeMap::new();
    const SOUNDFONT: &str = "UMESHU_MIDI_SOUNDFONT";
    for key in [
        "HOME", "USER", "LOGNAME", "PATH", "TMPDIR", "LANG", SOUNDFONT,
    ] {
        if let Ok(value) = env::var(key) {
            vars.insert(key.to_owned(), value);
        }
    }
    for key in [
        "WINEPREFIX",
        "WINELOADER",
        "WINESERVER",
        WMGL_LIBRARY,
        WMGL_CRASH_HANDLER,
    ] {
        if plan.env.contains_key(key) || plan.prefix_env_paths.contains_key(key) {
            return Err(format!("executor owns {key}").into());
        }
    }
    vars.insert("WINEPREFIX".into(), location(prefix)?.display().to_string());
    for (key, path, fallback) in [
        ("WINELOADER", &runtime.wine, "wine"),
        ("WINESERVER", &runtime.wineserver, "wineserver"),
    ] {
        vars.insert(
            key.into(),
            path.as_deref()
                .unwrap_or(Path::new(fallback))
                .display()
                .to_string(),
        );
    }
    let native_dxvk = plan.arch == umeshu_profile::ExecutableArch::X86
        && plan.env.get("DXVK_WSI_DRIVER").is_some_and(|v| v == "Umeshu");
    let native_dxmt = plan.env.get("UMESHU_DXMT_NATIVE").is_some_and(|v| v == "1");
    for (key, rel) in &plan.prefix_env_paths {
        let target = resolve_target_in_prefix(prefix, rel)?;
        reject_link(&target)?;
        let dxvk_path = matches!(
            key.as_str(),
            "DXVK_CONFIG_FILE" | "DXVK_STATE_CACHE_PATH" | "DXVK_SHADER_CACHE_PATH"
        );
        let dxmt_path = matches!(key.as_str(), "DXMT_CONFIG_FILE" | "DXMT_SHADER_CACHE_PATH");
        let value = if (dxvk_path && !native_dxvk) || (dxmt_path && !native_dxmt) {
            windows_path(&target)
        } else {
            target.display().to_string()
        };
        vars.insert(key.clone(), value);
    }
    if plan
        .stage_files
        .iter()
        .any(|stage| stage.target_in_prefix.starts_with("umeshu-overrides/"))
    {
        let overrides = resolve_target_in_prefix(prefix, "umeshu-overrides")?;
        reject_link(&overrides)?;
        vars.entry("WINEDLLPATH".into())
            .or_insert_with(|| overrides.display().to_string());
    }
    vars.extend(plan.env.clone());
    configure_macos_opengl(&mut vars, runtime)?;
    if let Some(root) = &runtime.runtime_dir {
        let root = std::path::absolute(root)?;
        let dxmt = root.join("dxmt");
        if dxmt.is_dir() {
            vars.entry("UMESHU_DXMT_NATIVE_DIR".into())
                .or_insert_with(|| dxmt.display().to_string());
        }
        let icd = root.join("moltenvk/MoltenVK_icd.json");
        let display = root.join("display");
        // Previously saved plans may predate support for Vulkan in a GDI session.
        let host_vulkan = vars
            .get("UMESHU_MACOS_PRESENT")
            .is_some_and(|v| v == "host")
            && icd.is_file()
            && root.join("moltenvk/libMoltenVK.dylib").is_file()
            && display.join("umeshu_display_layer.json").is_file()
            && display.join("libumeshu_display_vk_layer.dylib").is_file();
        if host_vulkan {
            vars.entry("UMESHU_MOLTENVK".into())
                .or_insert_with(|| "1".into());
            vars.entry("UMESHU_DISPLAY_UPSCALER".into())
                .or_insert_with(|| plan.presentation.upscaler.as_str().into());
            vars.entry("UMESHU_DISPLAY_DEDUP".into())
                .or_insert_with(|| "1".into());
            for (key, value) in [
                ("VK_INSTANCE_LAYERS", "VK_LAYER_UMESHU_display".to_string()),
                ("VK_LAYER_PATH", display.display().to_string()),
            ] {
                let current = vars.entry(key.into()).or_default();
                if !current.split(':').any(|entry| entry == value) {
                    if !current.is_empty() {
                        current.insert(0, ':');
                    }
                    current.insert_str(0, &value);
                }
            }
        }
        let vulkan = host_vulkan || plan.surface_backend == SurfaceBackendKind::Vulkan;
        if vulkan && icd.is_file() {
            for key in ["VK_ICD_FILENAMES", "VK_DRIVER_FILES"] {
                vars.entry(key.into())
                    .or_insert_with(|| icd.display().to_string());
            }
        }
        let vk_loader = root.join("moltenvk/libvulkan.1.dylib");
        if vulkan && vk_loader.is_file() {
            vars.entry("UMESHU_VULKAN_LIBRARY".into())
                .or_insert_with(|| vk_loader.display().to_string());
        }
        if vulkan
            && vars.contains_key("VK_INSTANCE_LAYERS")
            && display.join("umeshu_display_layer.json").is_file()
        {
            vars.entry("VK_LAYER_PATH".into())
                .or_insert_with(|| display.display().to_string());
        }
        if !vars.contains_key(SOUNDFONT)
            && let Some(bank) = ["midi/TimGM6mb.sf2", "midi/soundfont.sf2"]
                .into_iter()
                .map(|name| root.join(name))
                .find(|path| path.is_file())
        {
            vars.insert(SOUNDFONT.into(), bank.display().to_string());
        }
        let mut dirs: Vec<_> = ["wine/lib", "moltenvk", "display", "midi", "dxmt"]
            .iter()
            .map(|subdir| root.join(subdir))
            .filter(|dir| dir.is_dir())
            .collect();
        const FALLBACK: &str = "DYLD_FALLBACK_LIBRARY_PATH";
        if let Some(extra) = vars
            .get(FALLBACK)
            .map(Into::into)
            .or_else(|| env::var_os(FALLBACK))
        {
            dirs.extend(env::split_paths(&extra));
        }
        if !dirs.is_empty() {
            vars.insert(
                FALLBACK.into(),
                env::join_paths(dirs)?.to_string_lossy().into_owned(),
            );
        }
    }
    Ok(vars)
}

fn separate(game: &Path, output: &Path) -> Result<()> {
    use std::os::unix::fs::MetadataExt;
    // dev/ino also identifies aliases on case-insensitive desktop filesystems.
    let same_directory = |dir: &Path, ancestors: &Path| -> io::Result<bool> {
        let metadata = match dir.metadata() {
            Ok(value) => value,
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(false),
            Err(e) => return Err(e),
        };
        for parent in ancestors.ancestors() {
            match parent.metadata() {
                Ok(m) if m.dev() == metadata.dev() && m.ino() == metadata.ino() => return Ok(true),
                Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e),
                _ => {}
            }
        }
        Ok(false)
    };
    if same_directory(game, output)? || same_directory(output, game)? {
        return Err(format!("game and output directories overlap: {}", output.display()).into());
    }
    Ok(())
}

fn windows_path(path: &Path) -> String {
    format!("Z:{}", path.to_string_lossy().replace('/', "\\"))
}

fn raise_nofile_limit() -> io::Result<()> {
    let mut limit = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    // SAFETY: limit is a writable rlimit and getrlimit retains no pointer.
    if unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, &mut limit) } != 0 {
        return Err(io::Error::last_os_error());
    }
    let desired = 8192.min(limit.rlim_max);
    if limit.rlim_cur < desired {
        limit.rlim_cur = desired;
        // SAFETY: limit has the kernel-reported hard limit and a valid soft limit.
        if unsafe { libc::setrlimit(libc::RLIMIT_NOFILE, &limit) } != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}

impl Executor<'_> {
    /// Validate and resolve a launch without creating a prefix or running any program.
    pub fn resolve(&self, plan: &LaunchPlan) -> Result<DryRunReport> {
        self.resolve_plan(plan, true)
    }

    fn resolve_plan(&self, plan: &LaunchPlan, require_sources: bool) -> Result<DryRunReport> {
        validate_plan(plan)?;
        let game = self.game_dir.canonicalize()?;
        let prefix = PrefixStore::new(self.prefix_root)?.prefix_dir(&plan.prefix_id)?;
        separate(&game, &prefix)?;
        if let Some(log) = self.log_dir {
            separate(&game, &location(log)?)?;
        }
        let exe = resolve_inside_dir(&game, &plan.executable)?;
        if !exe.is_file() {
            return Err(format!("missing executable: {}", exe.display()).into());
        }
        let cwd = if plan.working_dir == "." {
            game.clone()
        } else {
            resolve_inside_dir(&game, &plan.working_dir)?
        };
        if !cwd.is_dir() {
            return Err(format!("missing working directory: {}", cwd.display()).into());
        }
        let env = build_desktop_env(&prefix, plan, self.runtime)?;
        let disc_image = plan
            .disc_image
            .as_deref()
            .map(|source| -> Result<PathBuf> {
                let path = if Path::new(source).is_absolute() {
                    Path::new(source).canonicalize()?
                } else {
                    resolve_inside_dir(&game, source)?
                };
                if !path.is_file() {
                    return Err(format!("missing ISO image: {}", path.display()).into());
                }
                Ok(path)
            })
            .transpose()?;
        let mut command = vec![env["WINELOADER"].clone()];
        if plan.executable.to_ascii_lowercase().ends_with(".bat") {
            command.extend(["cmd.exe".into(), "/c".into()]);
            let batch = windows_path(&exe);
            // cmd /c strips the outermost quotes when multiple arguments need
            // quoting. Its echo-suppression prefix keeps the filename quoted.
            if batch.contains([' ', '\t'])
                && plan
                    .args
                    .iter()
                    .any(|a| a.is_empty() || a.contains([' ', '\t', '"']))
            {
                command.push("@".into());
            }
            command.push(batch);
        } else {
            command.push(exe.display().to_string());
        }
        command.extend_from_slice(&plan.args);
        let mut stages = Vec::new();
        for entry in &plan.stage_files {
            let source = asset(&entry.asset_id, &game, self.runtime)?;
            if require_sources && source.is_none() && !entry.optional {
                return Err(format!("missing required asset: {}", entry.asset_id).into());
            }
            stages.push(StageAction {
                asset_id: entry.asset_id.clone(),
                source,
                target: resolve_target_in_prefix(&prefix, &entry.target_in_prefix)?,
                mode: entry.mode,
                optional: entry.optional,
            });
        }
        let writes = plan
            .write_files
            .iter()
            .map(|w| {
                Ok(WriteAction {
                    target: resolve_target_in_prefix(&prefix, &w.target_in_prefix)?,
                    contents: w.contents.clone(),
                    overwrite: w.overwrite,
                })
            })
            .collect::<Result<_>>()?;
        if let Some(rel) = &plan.live_controls.target_fps_file {
            resolve_target_in_prefix(&prefix, rel)?;
        }
        Ok(DryRunReport {
            command,
            disc_image,
            env,
            working_dir: cwd,
            prefix_dir: prefix,
            stage_actions: stages,
            write_actions: writes,
            registry_reg_preview: registry::render(&plan.registry)?,
            pre_commands: plan.pre_commands.clone(),
        })
    }

    fn begin(&self, prefix: &Path) -> Result<(PrefixLock, PathBuf)> {
        if self.runtime.wine.is_none() || self.runtime.wineserver.is_none() {
            return Err("Wine and wineserver are required".into());
        }
        fs::create_dir_all(prefix)?;
        let lock = lock_prefix(prefix)?;
        let log = match self.log_dir {
            Some(log) => location(log)?,
            None => resolve_target_in_prefix(
                prefix,
                &format!(
                    ".umeshu-logs/session-{}-{}",
                    std::process::id(),
                    SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos()
                ),
            )?,
        };
        reject_link(&log)?;
        fs::create_dir_all(&log)?;
        if let Err(err) = raise_nofile_limit() {
            eprintln!("could not raise RLIMIT_NOFILE for Wine: {err}");
        }
        Ok((lock, log))
    }
}

/// A child with deterministic cleanup on every early return.
struct Process(Child);
impl Drop for Process {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}
fn command<'a>(
    binary: &str,
    args: impl IntoIterator<Item = &'a str>,
    dir: &Path,
    env: &BTreeMap<String, String>,
) -> Command {
    let mut cmd = Command::new(binary);
    cmd.args(args)
        .current_dir(dir)
        .env_clear()
        .envs(env)
        .stdin(Stdio::null());
    cmd
}
fn log_file(dir: &Path, name: &str) -> Result<File> {
    let path = dir.join(name);
    write_atomic(&path, b"")?;
    Ok(File::options()
        .append(true)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)?)
}
use std::os::unix::fs::OpenOptionsExt;
#[derive(Debug)]
struct CommandFailure {
    operation: String,
    status: Option<ExitStatus>,
    timeout: u64,
}

impl std::fmt::Display for CommandFailure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self.status {
            Some(status) => write!(f, "{} exited with {status}", self.operation),
            None => write!(f, "{} timed out after {}s", self.operation, self.timeout),
        }
    }
}
impl std::error::Error for CommandFailure {}

fn execution_issue(phase: &str, code: &str, error: &(dyn std::error::Error + 'static)) -> Value {
    let mut event = diagnostics::failure(phase, code, error);
    if let Some(failure) = error.downcast_ref::<CommandFailure>() {
        event["details"]["operation"] = json!(failure.operation);
        match failure.status {
            Some(status) => {
                if let Some(signal) = status.signal() {
                    event["native_code"] = json!({"domain":"signal","value":signal});
                } else {
                    event["native_code"] = json!({"domain":"exit_code","value":status.code()});
                }
            }
            None => event["details"]["timeout_seconds"] = json!(failure.timeout),
        }
    }
    event
}

fn run_setup(
    report: &DryRunReport,
    binary: &str,
    args: &[&str],
    log: &Path,
    name: &str,
    timeout: u64,
) -> Result<()> {
    let output = log_file(log, name)?;
    let mut cmd = command(binary, args.iter().copied(), &report.prefix_dir, &report.env);
    if args == ["wineboot", "--init"] {
        cmd.env("UMESHU_WINEBOOT_QUIET", "1");
    }
    let mut child = Process(
        cmd.stdout(output.try_clone()?).stderr(output).spawn()?,
    );
    let deadline = Instant::now() + Duration::from_secs(timeout);
    loop {
        if let Some(status) = child.0.try_wait()? {
            if status.success() {
                return Ok(());
            }
            return Err(CommandFailure {
                operation: name.trim_end_matches(".log").to_owned(),
                status: Some(status),
                timeout,
            }
            .into());
        }
        if Instant::now() >= deadline {
            return Err(CommandFailure {
                operation: name.trim_end_matches(".log").to_owned(),
                status: None,
                timeout,
            }
            .into());
        }
        thread::sleep(Duration::from_millis(30));
    }
}

fn stage(plan: &LaunchPlan, report: &DryRunReport, fex: bool) -> Result<()> {
    for (entry, action) in plan.stage_files.iter().zip(&report.stage_actions) {
        if entry.asset_id.starts_with("fex/") != fex {
            continue;
        }
        if let Some(source) = &action.source {
            let result = prefix_ops::stage_file_to_prefix(
                &report.prefix_dir,
                source,
                &entry.target_in_prefix,
                entry.mode,
                false,
            );
            if !entry.optional {
                result?;
            }
        }
    }
    Ok(())
}

fn remove_file(path: &Path) -> Result<()> {
    match fs::remove_file(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        other => Ok(other?),
    }
}

fn sync_disc(report: &DryRunReport) -> io::Result<()> {
    if let Some(disc) = &report.disc_image {
        umeshu_host::disc_image::mount_iso(&report.prefix_dir, disc)?;
    } else {
        umeshu_host::disc_image::unmount_managed_iso(&report.prefix_dir)?;
    }
    Ok(())
}

// Custom tool overrides may refer to an unrelated Wine installation. Never
// mix those binaries with bundled registry hives and system modules.
fn template_runtime(exec: &Executor<'_>) -> Option<PathBuf> {
    let wine = exec.runtime.runtime_dir.as_ref()?.join("wine");
    let loader = exec.runtime.wine.as_ref()?;
    let server = exec.runtime.wineserver.as_ref()?;
    if !loader.starts_with(wine.join("bin"))
        || server != &wine.join("bin/wineserver")
        || !wine.join("lib/wine/aarch64-windows/kernel32.dll").is_file()
        || !wine.join("lib/wine/i386-windows/kernel32.dll").is_file()
        || !wine.join("share/wine/wine.inf").is_file()
    {
        return None;
    }
    Some(wine)
}

fn build_cached_template(
    plan: &LaunchPlan,
    report: &DryRunReport,
    staging: &Path,
    log: &Path,
) -> Result<()> {
    let mut setup = report.clone();
    setup.prefix_dir = staging.to_owned();
    setup.env.retain(|key, _| {
        matches!(
            key.as_str(),
            "WINELOADER"
                | "WINESERVER"
                | "HOME"
                | "USER"
                | "LOGNAME"
                | "PATH"
                | "TMPDIR"
                | "DYLD_FALLBACK_LIBRARY_PATH"
                | "UMESHU_GUEST32_MODE"
                | "UMESHU_SHARED_DATA_MODE"
                | "UMESHU_WINE_4K_PAGES"
                | "UMESHU_DIAGNOSTIC_SOCKET"
        )
    });
    setup
        .env
        .insert("WINEPREFIX".into(), staging.display().to_string());
    setup.env.insert(
        "WINEDLLOVERRIDES".into(),
        "mscoree,mshtml,winemenubuilder.exe=d".into(),
    );
    setup.env.insert("WINEDEBUG".into(), "-all,err+all".into());
    fs::create_dir_all(staging.join("drive_c/windows/syswow64"))?;
    prefix_ops::prepare_user_and_music(staging)?;
    stage(plan, &setup, true)?;
    let boot = run_setup(
        &setup,
        &setup.env["WINELOADER"],
        &["wineboot", "--init"],
        log,
        "wineboot-template.log",
        90,
    );
    let stopped = stop_server(&setup, log);
    boot?;
    stopped?;
    if !prefix_ops::valid_template(staging, None)
        || !staging
            .join("drive_c/windows/syswow64/kernel32.dll")
            .is_file()
    {
        return Err("Wine produced an incomplete WoW64 prefix template".into());
    }
    umeshu_host::wine_registry::prune_desktop_services(staging)?;
    for rel in ["dosdevices", ".wineserver", "drive_c/users"] {
        umeshu_host::paths::delete_tree(&staging.join(rel))?;
    }
    for rel in ["system32", "syswow64"] {
        prefix_ops::strip_template_binaries(&staging.join("drive_c/windows").join(rel))?;
    }
    Ok(())
}

fn runtime_stamp(wine: &Path) -> Result<String> {
    use std::hash::{DefaultHasher, Hash, Hasher};
    let mut hash = DefaultHasher::new();
    wine.hash(&mut hash);
    env::var_os("USER").hash(&mut hash);
    fs::read(wine.join("share/wine/wine.inf"))?.hash(&mut hash);
    // A runtime can add a missing code page independently of wine.inf.
    // Include the inventory so already initialized prefixes get those files.
    let nls = wine.join("share/wine/nls");
    if nls.is_dir() {
        let mut files = fs::read_dir(nls)?
            .map(|entry| entry.map(|file| file.file_name()))
            .collect::<io::Result<Vec<_>>>()?;
        files.sort();
        files.hash(&mut hash);
    }
    for rel in [
        "lib/wine/aarch64-windows/kernel32.dll",
        "lib/wine/i386-windows/kernel32.dll",
    ] {
        let meta = wine.join(rel).metadata()?;
        meta.len().hash(&mut hash);
        meta.modified()?.hash(&mut hash);
    }
    Ok(format!("v1-{:016x}\n", hash.finish()))
}

fn initialize_from_template(
    exec: &Executor<'_>,
    plan: &LaunchPlan,
    report: &DryRunReport,
    log: &Path,
    wine: &Path,
    stamp: &str,
) -> Result<()> {
    let prefix = &report.prefix_dir;
    let bundled = wine.join("prefix-template");
    if prefix_ops::valid_template(&bundled, Some("macos")) {
        prefix_ops::clone_from_template(&bundled, prefix, wine)?;
        return Ok(());
    }
    // PrefixStore lists every subdirectory. Store the cache outside that
    // inventory, and never write to the game directory or the signed bundle.
    let home = env::var_os("HOME").ok_or("missing HOME for Wine template cache")?;
    let cache = PathBuf::from(home).join("Library/Caches/io.umeshu/prefix-template");
    reject_link(&cache)?;
    let cache = location(&cache)?;
    separate(&exec.game_dir.canonicalize()?, &cache)?;
    separate(prefix, &cache)?;
    separate(wine.parent().ok_or("invalid Wine root")?, &cache)?;
    fs::create_dir_all(&cache)?;
    let lock = File::open(&cache)?;
    lock.lock()?;

    let cached = cache.join("current");
    if !prefix_ops::valid_template(&cached, None)
        || fs::read_to_string(cached.join(".umeshu-template"))
            .ok()
            .as_deref()
            != Some(stamp)
    {
        let staging = cache.join("staging");
        umeshu_host::paths::delete_tree(&staging)?;
        let built = build_cached_template(plan, report, &staging, log);
        if built.is_err() {
            let _ = umeshu_host::paths::delete_tree(&staging);
            return built;
        }
        write_atomic(&staging.join(".umeshu-template"), stamp.as_bytes())?;
        umeshu_host::paths::delete_tree(&cached)?;
        fs::rename(staging, &cached)?;
    }
    prefix_ops::clone_from_template(&cached, prefix, wine)?;
    Ok(())
}

fn prepare_locked(
    exec: &Executor<'_>,
    plan: &LaunchPlan,
    report: &DryRunReport,
    log: &Path,
) -> Result<()> {
    let prefix = &report.prefix_dir;
    let wine = &report.env["WINELOADER"];
    let stamp = prefix.join(".umeshu-prefix-v2");
    let fonts = prefix.join(".umeshu-fonts-v3");
    let sysreg = prefix.join("system.reg");
    reject_link(&sysreg)?;
    let kernel = resolve_target_in_prefix(prefix, "drive_c/windows/syswow64/kernel32.dll")?;
    // A 64-bit launcher may spawn a 32-bit game. Builds without WoW64
    // can still prepare a native 64-bit prefix.
    let needs_wow64 = plan.arch == umeshu_profile::ExecutableArch::X86
        || plan
            .stage_files
            .iter()
            .any(|file| file.asset_id == "fex/libwow64fex.dll");
    let template_wine = template_runtime(exec);
    let init = !stamp.is_file()
        || !sysreg.is_file()
        || (needs_wow64 && !kernel.is_file())
        || (template_wine.is_some() && !prefix_ops::valid_template(prefix, None));
    // Migrate an older managed prefix before regedit or any pre-command
    // can trigger a Wine update and overwrite the staged translators.
    if !init {
        prefix_ops::disable_wine_auto_update(prefix)?;
    }
    let expected = format!("{}\n", plan.font_stamp_key);
    let needs_registry = !plan.registry.is_empty()
        && (init || fs::read_to_string(&fonts).ok().as_deref() != Some(&expected));
    let needs_wine =
        (template_wine.is_none() && (init || needs_registry)) || !plan.pre_commands.is_empty();
    let prepared = (|| -> Result<()> {
        if let Some(root) = &template_wine {
            let sync_file = prefix.join(".umeshu-runtime-sync-v1");
            let revision = runtime_stamp(root)?;
            let changed = fs::read_to_string(&sync_file).ok().as_deref() != Some(&revision);
            if init {
                remove_file(&stamp)?;
                remove_file(&fonts)?;
                if prefix_ops::valid_template(prefix, None) {
                    // Repair missing modules without discarding existing user hives.
                    prefix_ops::sync_runtime_links(prefix, root)?;
                    prefix_ops::disable_wine_auto_update(prefix)?;
                } else {
                    initialize_from_template(exec, plan, report, log, root, &revision)?;
                }
            } else if changed {
                prefix_ops::sync_runtime_links(prefix, root)?;
            }
            if changed {
                write_atomic(&sync_file, revision.as_bytes())?;
            }
            if needs_registry {
                umeshu_host::wine_registry::apply_entries(prefix, &plan.registry)?;
            }
        }
        if needs_wine && template_wine.is_none() {
            run_setup(
                report,
                &report.env["WINESERVER"],
                &["-p60"],
                log,
                "wineserver-init.log",
                10,
            )?;
        }
        prefix_ops::prepare_user_and_music(prefix)?;
        if init && template_wine.is_none() {
            for file in [&stamp, &fonts, &prefix.join(".update-timestamp")] {
                remove_file(file)?;
            }
            stage(plan, report, true)?;
            fs::create_dir_all(kernel.parent().ok_or("invalid kernel path")?)?;
            run_setup(
                report,
                wine,
                &["wineboot", "--init"],
                log,
                "wineboot.log",
                90,
            )?;
        }
        stage(plan, report, true)?;
        stage(plan, report, false)?;
        if needs_registry && template_wine.is_none() {
            let reg = prefix.join("umeshu-setup.reg");
            write_atomic(&reg, &registry::encode(&report.registry_reg_preview))?;
            let windows = windows_path(&reg);
            run_setup(
                report,
                wine,
                &["regedit", "/S", &windows],
                log,
                "regedit.log",
                30,
            )?;
        }
        prefix_ops::prepare_planned_files(prefix, plan)?;
        // Both mounting and unmounting edit system.reg offline.
        if template_wine.is_none() && (needs_wine || report.disc_image.is_some()) {
            stop_server(report, log)?;
        }
        sync_disc(report)?;
        for (i, args) in plan.pre_commands.iter().enumerate() {
            run_setup(
                report,
                wine,
                &args.iter().map(String::as_str).collect::<Vec<_>>(),
                log,
                &format!("precmd-{i}.log"),
                60,
            )?;
        }
        Ok(())
    })();
    // Pre-commands can restart Wine, and setup can fail before shutdown.
    let stopped = if needs_wine && (!plan.pre_commands.is_empty() || prepared.is_err()) {
        stop_server(report, log)
    } else {
        Ok(())
    };
    prepared?;
    stopped?;
    if init {
        if !sysreg.is_file() {
            return Err("wineboot did not create system.reg".into());
        }
        if needs_wow64 && !kernel.is_file() {
            return Err("wineboot did not create drive_c/windows/syswow64/kernel32.dll".into());
        }
        prefix_ops::disable_wine_auto_update(prefix)?;
        write_atomic(&stamp, b"2\n")?;
    }
    if needs_registry {
        write_atomic(&fonts, expected.as_bytes())?;
    }
    Ok(())
}

fn stop_server(report: &DryRunReport, log: &Path) -> Result<()> {
    let server = &report.env["WINESERVER"];
    // Wine may already have shut itself down. Waiting verifies that shutdown
    // finished and system.reg has been flushed before committing the stamps.
    let kill = run_setup(report, server, &["-k"], log, "wineserver-stop.log", 10);
    let wait = run_setup(report, server, &["-w"], log, "wineserver-wait.log", 10);
    if wait.is_err() {
        kill?;
    }
    wait
}

/// Initialize, stage and configure the prefix, or return the preflight report for dry-run.
pub fn prepare_prefix(
    exec: &Executor<'_>,
    plan: &LaunchPlan,
    dry_run: bool,
) -> Result<DryRunReport> {
    let report = exec.resolve(plan)?;
    if !dry_run {
        let (_guard, log) = exec.begin(&report.prefix_dir)?;
        prepare_locked(exec, plan, &report, &log)?;
    }
    Ok(report)
}

/// Atomically update a supported live frame-rate control. Zero is unlimited.
pub fn update_live_fps(prefix: &Path, plan: &LaunchPlan, fps: i32) -> Result<u32> {
    validate_plan(plan)?;
    if !prefix.is_dir() {
        return Err("prefix does not exist".into());
    }
    let requested = u32::try_from(fps).unwrap_or(0);
    Ok(prefix_ops::update_live_target_fps(prefix, plan, requested)?)
}

/// Input from the manager while a launch is active.
#[derive(Deserialize)]
#[serde(tag = "cmd", rename_all = "snake_case")]
pub enum Control {
    /// Set the live FPS file in the active prefix.
    SetFps {
        /// Requested cap, normalized by the executor.
        fps: i32,
    },
    /// Stop the game and its private wineserver.
    Stop,
}

struct Stream<'a> {
    emit: &'a mut dyn FnMut(Value) -> Result<()>,
    diagnostics: Option<DiagnosticReceiver>,
    live: bool,
    entry_pid: Option<u32>,
    session_id: &'a str,
    cursor: u64,
    audio: Option<(u64, Option<u64>)>,
    last_read: Instant,
}

impl Stream<'_> {
    fn flush(&mut self, snapshot: &Value) -> Result<()> {
        if let Some(samples) = snapshot["audio_samples"].as_u64() {
            let underruns = snapshot["audio_underruns"].as_u64();
            if self.audio != Some((samples, underruns)) {
                let mut event = json!({"event":"audio_metrics", "session_id":self.session_id,
                    "audio_samples":samples});
                if let Some(count) = underruns {
                    event["audio_underruns"] = json!(count);
                }
                (self.emit)(event)?;
                self.audio = Some((samples, underruns));
            }
        }
        if let Some(events) = snapshot["events"].as_array() {
            for event in events {
                let id = event["id"].as_u64().unwrap_or_default();
                if id > self.cursor {
                    (self.emit)(
                        json!({"event":"diagnostic","session_id":self.session_id,"diagnostic":event}),
                    )?;
                    self.cursor = id;
                }
            }
        }
        Ok(())
    }
}

#[derive(Debug)]
pub(crate) struct SessionFailure {
    pub(crate) summary: String,
    pub(crate) diagnostics: Value,
}
impl std::fmt::Display for SessionFailure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.summary)
    }
}
impl std::error::Error for SessionFailure {}

fn wait_child_with_controls(
    child: &mut Child,
    controls: &mut Option<&Receiver<String>>,
    plan: &LaunchPlan,
    prefix: &Path,
    stream: &mut Stream<'_>,
) -> Result<(ExitStatus, bool)> {
    loop {
        if let Some(receiver) = stream.diagnostics.as_ref().filter(|_| stream.live) {
            if stream.last_read.elapsed() >= Duration::from_millis(200) {
                stream.flush(&diagnostics::summarize(
                    receiver.snapshot(),
                    &json!({"pid":stream.entry_pid}),
                ))?;
                stream.last_read = Instant::now();
            }
        } else if controls.is_none() {
            return Ok((child.wait()?, false));
        }
        if let Some(status) = child.try_wait()? {
            return Ok((status, false));
        }
        let Some(rx) = *controls else {
            thread::sleep(Duration::from_millis(50));
            continue;
        };
        match rx.recv_timeout(Duration::from_millis(50)) {
            Ok(line) => match serde_json::from_str::<Control>(&line) {
                Ok(Control::Stop) => {
                    let _ = child.kill();
                    return Ok((child.wait()?, true));
                }
                Ok(Control::SetFps { fps }) => match update_live_fps(prefix, plan, fps) {
                    Ok(fps) => (stream.emit)(json!({"event":"fps_updated","fps":fps}))?,
                    Err(e) => {
                        (stream.emit)(json!({"event":"control_error","message":e.to_string()}))?
                    }
                },
                Err(e) => (stream.emit)(json!({"event":"control_error","message":e.to_string()}))?,
            },
            Err(RecvTimeoutError::Disconnected) => *controls = None,
            Err(RecvTimeoutError::Timeout) => {}
        }
    }
}

struct GameExit {
    waiter: Option<ExitStatus>,
    entry: ExitStatus,
    stopped: bool,
    handed_off: bool,
}

impl GameExit {
    fn abnormal(&self) -> bool {
        !self.stopped
            && !self.entry.success()
            && (!self.handed_off || self.entry.signal().is_some())
    }
}

fn group_has_descendants(leader: u32) -> bool {
    // The leader has been reaped. Wine's private server was started separately.
    // SAFETY: signal zero probes the private game process group without signalling it.
    unsafe { libc::killpg(leader as libc::pid_t, 0) == 0 }
}

fn wait_game(
    child: &mut Child,
    report: &DryRunReport,
    log: &Path,
    mut controls: Option<&Receiver<String>>,
    plan: &LaunchPlan,
    stream: &mut Stream<'_>,
) -> Result<GameExit> {
    let (entry, stopped) =
        wait_child_with_controls(child, &mut controls, plan, &report.prefix_dir, stream)?;
    let mut exit = GameExit {
        waiter: None,
        entry,
        stopped,
        handed_off: false,
    };
    if stopped {
        return Ok(exit);
    }
    exit.handed_off = group_has_descendants(child.id());
    // Detached Wine clients can leave the process group before connecting to
    // the renderer. Always let the prefix-specific server settle, even on error.
    // A successful -w alone is insufficient evidence to suppress an entry error.
    let wait_log = log_file(log, "wineserver-session-wait.log")?;
    let mut waiter = Process(
        command(
            &report.env["WINESERVER"],
            ["-w"],
            &report.prefix_dir,
            &report.env,
        )
        .stdout(wait_log.try_clone()?)
        .stderr(wait_log)
        .spawn()?,
    );
    let (wait_status, stopped_during_session) = wait_child_with_controls(
        &mut waiter.0,
        &mut controls,
        plan,
        &report.prefix_dir,
        stream,
    )?;
    if !stopped_during_session && !wait_status.success() {
        exit.waiter = Some(wait_status);
    }
    exit.stopped = stopped_during_session;
    Ok(exit)
}

/// Emit a dry-run report or supervise a game to exit, with optional NDJSON controls.
/// Child output goes to session logs and never enters the manager's event stream.
pub fn launch(
    exec: &Executor<'_>,
    plan: &LaunchPlan,
    dry_run: bool,
    skip_prepare: bool,
    controls: Option<&Receiver<String>>,
    emit: impl FnMut(Value) -> Result<()>,
) -> Result<()> {
    launch_with_diagnostics(exec, plan, dry_run, skip_prepare, controls, false, emit)
}

/// As [launch], with opt-in diagnostic NDJSON events during execution.
pub fn launch_with_diagnostics(
    exec: &Executor<'_>,
    plan: &LaunchPlan,
    dry_run: bool,
    skip_prepare: bool,
    controls: Option<&Receiver<String>>,
    live: bool,
    mut emit: impl FnMut(Value) -> Result<()>,
) -> Result<()> {
    let mut report = exec.resolve_plan(plan, dry_run || !skip_prepare)?;
    if dry_run {
        return emit(serde_json::to_value(report)?);
    }
    let (_guard, log) = exec.begin(&report.prefix_dir)?;
    let session_id = format!(
        "{}-{}",
        std::process::id(),
        SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos()
    );
    let mut preparing = json!({
        "event": "preparing",
        "session_id": session_id,
        "prefix_dir": report.prefix_dir,
        "log_dir": log,
        "live_controls": {
            "supports_live_fps": plan.live_controls.supports_live_fps
                && plan.live_controls.target_fps_file.as_deref().is_some_and(|path| !path.trim().is_empty()),
            "initial_target_fps": plan.live_controls.initial_target_fps,
        }
    });
    let mut issues = Vec::new();
    if let Some(mode) = report.env.get("UMESHU_MACOS_PRESENT") {
        preparing["presentation"] = json!(mode);
    }
    report.env.remove("UMESHU_DIAGNOSTIC_SOCKET");
    let receiver = match DiagnosticReceiver::bind(&env::temp_dir()) {
        Ok(receiver) => {
            report.env.insert(
                "UMESHU_DIAGNOSTIC_SOCKET".into(),
                receiver.path().to_string_lossy().into_owned(),
            );
            if live {
                preparing["diagnostic_socket"] = json!(receiver.path());
            }
            Some(receiver)
        }
        Err(e) => {
            let mut event = diagnostics::failure("prepare", "host.diagnostics.unavailable", &e);
            event["severity"] = json!("warning");
            issues.push(event);
            None
        }
    };
    emit(preparing)?;
    let mut pid = None;
    let mut phase = "prepare";
    let mut stream = Stream {
        emit: &mut emit,
        diagnostics: receiver,
        live,
        entry_pid: None,
        session_id: &session_id,
        cursor: 0,
        audio: None,
        last_read: Instant::now(),
    };
    let mut run = (|| -> Result<GameExit> {
        if skip_prepare {
            if report.prefix_dir.join("system.reg").is_file() {
                prefix_ops::disable_wine_auto_update(&report.prefix_dir)?;
            }
            if plan.prefix_env_paths.contains_key("DXMT_SHADER_CACHE_PATH") {
                prefix_ops::prepare_prefix_env_dirs(&report.prefix_dir, plan)?;
            } else {
                prefix_ops::prepare_dxvk_cache_dirs(&report.prefix_dir, plan)?;
            }
            // The previous session released D: even if staging remains current.
            sync_disc(&report)?;
        } else {
            prepare_locked(exec, plan, &report, &log)?;
        }
        phase = "wineserver";
        run_setup(
            &report,
            &report.env["WINESERVER"],
            &["-p2"],
            &log,
            "wineserver.log",
            10,
        )?;
        phase = "spawn";
        let mut child = Process(
            command(
                &report.command[0],
                report.command[1..].iter().map(String::as_str),
                &report.working_dir,
                &report.env,
            )
            .process_group(0)
            .stdout(log_file(&log, "stdout.log")?)
            .stderr(log_file(&log, "stderr.log")?)
            .spawn()?,
        );
        pid = Some(child.0.id());
        stream.entry_pid = pid;
        (stream.emit)(json!({"event":"launched","pid":pid,"session_id":session_id}))?;
        phase = "wait";
        wait_game(&mut child.0, &report, &log, controls, plan, &mut stream)
    })();
    if let Err(e) = &run {
        issues.push(execution_issue(
            phase,
            &format!("host.{phase}.failed"),
            e.as_ref(),
        ));
    }
    let wait_error = run
        .as_ref()
        .ok()
        .and_then(|s| s.waiter)
        .map(|status| CommandFailure {
            operation: "wineserver.wait".into(),
            status: Some(status),
            timeout: 0,
        });
    if let Some(error) = &wait_error {
        issues.push(execution_issue(
            "wait",
            "host.wineserver.wait_failed",
            error,
        ));
    }
    // An offline registry must remain untouched until the server has stopped.
    let server_stop = stop_server(&report, &log);
    let private_server_stopped = server_stop.is_ok();
    let cleanup = server_stop
        .inspect_err(|e| {
            issues.push(execution_issue(
                "cleanup",
                "host.wineserver.stop_failed",
                e.as_ref(),
            ));
        })
        .and_then(|()| {
            umeshu_host::disc_image::unmount_managed_iso(&report.prefix_dir).inspect_err(|e| {
                issues.push(diagnostics::failure(
                    "cleanup",
                    "host.disc.unmount_failed",
                    e,
                ));
            })?;
            Ok(())
        });
    let (code, stopped, signal, handed_off) = run
        .as_ref()
        .map(|s| (s.entry.code(), s.stopped, s.entry.signal(), s.handed_off))
        .unwrap_or_default();
    let wire = stream
        .diagnostics
        .take()
        .map(DiagnosticReceiver::finish)
        .unwrap_or_default();
    let mut context = json!({"pid":pid,"handed_off":handed_off,"exit_code":code,"signal":signal,"stopped":stopped,"events":issues});
    let mut diagnostics = diagnostics::summarize(wire.clone(), &context);
    let handed_off = diagnostics["handed_off"] == true;
    if let Ok(exit) = &mut run {
        exit.handed_off = handed_off;
    }
    let mut abnormal = wait_error.is_some()
        || cleanup.is_err()
        || run.as_ref().map_or(true, |exit| exit.abnormal())
        || diagnostics["guest_failure"] == true;
    let mut summary = if diagnostics["guest_failure"] == true {
        let cause = diagnostics["events"]
            .as_array()
            .and_then(|events| events.iter().find(|e| e["id"] == diagnostics["primary_id"]));
        let message = cause
            .and_then(|e| e["message"].as_str())
            .unwrap_or("Wine guest failed");
        match cause.and_then(|e| e["module"].as_str()) {
            Some(name) => format!("{message}: {name}"),
            None => message.to_owned(),
        }
    } else if let Err(e) = &run {
        e.to_string()
    } else if let Ok(exit) = &run
        && exit.abnormal()
    {
        format!("Wine exited abnormally: {}", exit.entry)
    } else if let Some(e) = wait_error {
        e.to_string()
    } else if let Some(e) = cleanup.err() {
        e.to_string()
    } else if stopped {
        "Stopped".into()
    } else {
        "Exited normally".into()
    };
    let session = json!({"session_id":session_id,"diagnostics":diagnostics,"summary":summary,
        "private_server_stopped":private_server_stopped, "report_saved":true,
        "handed_off":handed_off,"exit_code":code,"signal":signal,"stopped":stopped,
        "abnormal":abnormal,"error":abnormal.then_some(&summary),
        "game_dir":exec.game_dir,"prefix_dir":report.prefix_dir,"log_dir":log,"plan":plan,"command":report.command});
    let path = log.join("session-report.json");
    let saved = match write_atomic(&path, &serde_json::to_vec_pretty(&session)?) {
        Ok(()) => true,
        Err(e) => {
            issues.push(diagnostics::failure(
                "report",
                "host.report.write_failed",
                &e,
            ));
            context["events"] = json!(issues);
            diagnostics = diagnostics::summarize(wire, &context);
            if !abnormal {
                summary = format!("Could not save session report: {e}");
            }
            abnormal = true;
            false
        }
    };
    if live {
        stream.flush(&diagnostics)?;
    }
    (stream.emit)(
        json!({"event":"exited","session_id":session_id,"summary":summary,
        "private_server_stopped":private_server_stopped,
        "diagnostics":diagnostics,"exit_code":code,"signal":signal,"stopped":stopped,
        "abnormal":abnormal,"handed_off":handed_off,"report_saved":saved,"report":saved.then_some(path)}),
    )?;
    if abnormal {
        return Err(SessionFailure {
            summary,
            diagnostics,
        }
        .into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn audio_stream_emits_measurements_only_on_change() {
        let mut emitted = Vec::new();
        let mut emit = |event| {
            emitted.push(event);
            Ok(())
        };
        let mut stream = Stream {
            emit: &mut emit,
            diagnostics: None,
            live: true,
            entry_pid: None,
            session_id: "test",
            cursor: 0,
            audio: None,
            last_read: Instant::now(),
        };
        for report in [
            json!({}),
            json!({"audio_samples":0}),
            json!({"audio_samples":0}),
            json!({"audio_samples":42,"audio_underruns":1}),
        ] {
            stream.flush(&report).unwrap();
        }
        assert_eq!(emitted.len(), 2);
        assert_eq!(
            emitted[0],
            json!({"event":"audio_metrics","session_id":"test","audio_samples":0})
        );
        assert_eq!(emitted[1]["audio_underruns"], 1);
    }

    #[test]
    fn handoff_preserves_signals_and_distinguishes_launcher_failure_from_stop() {
        let mut exit = GameExit {
            waiter: None,
            entry: ExitStatus::from_raw(7 << 8),
            handed_off: false,
            stopped: false,
        };
        assert!(exit.abnormal());
        exit.handed_off = true;
        assert!(!exit.abnormal());
        exit.entry = ExitStatus::from_raw(libc::SIGSEGV);
        assert!(exit.abnormal());
        exit.stopped = true;
        assert!(!exit.abnormal());
    }
}
