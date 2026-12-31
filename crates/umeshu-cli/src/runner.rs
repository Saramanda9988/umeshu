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
use umeshu_host::prefix_ops;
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
#[derive(Serialize)]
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
#[derive(Serialize)]
pub struct WriteAction {
    /// Absolute destination inside the prefix.
    pub target: PathBuf,
    /// Complete UTF-8 file content.
    pub contents: String,
    /// Replace an existing file when true.
    pub overwrite: bool,
}
/// Complete preflight result; constructing this report performs no writes or Wine calls.
#[derive(Serialize)]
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
    for key in ["WINEPREFIX", "WINELOADER", "WINESERVER"] {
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
    let native_dxvk = plan
        .env
        .get("DXVK_WSI_DRIVER")
        .is_some_and(|v| v == "Umeshu");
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
    if let Some(root) = &runtime.runtime_dir {
        let root = std::path::absolute(root)?;
        let dxmt = root.join("dxmt");
        if dxmt.is_dir() {
            vars.entry("UMESHU_DXMT_NATIVE_DIR".into())
                .or_insert_with(|| dxmt.display().to_string());
        }
        let vulkan = plan.surface_backend == SurfaceBackendKind::Vulkan;
        let icd = root.join("moltenvk/MoltenVK_icd.json");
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
        let display = root.join("display");
        if vulkan
            && plan.env.contains_key("VK_INSTANCE_LAYERS")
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
fn run_setup(
    report: &DryRunReport,
    binary: &str,
    args: &[&str],
    log: &Path,
    name: &str,
    timeout: u64,
) -> Result<()> {
    let output = log_file(log, name)?;
    let mut child = Process(
        command(
            binary,
            args.iter().copied(),
            &report.prefix_dir,
            &report.env,
        )
        .stdout(output.try_clone()?)
        .stderr(output)
        .spawn()?,
    );
    let deadline = Instant::now() + Duration::from_secs(timeout);
    loop {
        if let Some(status) = child.0.try_wait()? {
            if status.success() {
                return Ok(());
            }
            return Err(format!(
                "{binary} {args:?} exited with {status}; see {}",
                log.join(name).display()
            )
            .into());
        }
        if Instant::now() >= deadline {
            return Err(format!(
                "{binary} {args:?} timed out; see {}",
                log.join(name).display()
            )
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

fn prepare_locked(plan: &LaunchPlan, report: &DryRunReport, log: &Path) -> Result<()> {
    let prefix = &report.prefix_dir;
    let wine = &report.env["WINELOADER"];
    let stamp = prefix.join(".umeshu-prefix-v2");
    let fonts = prefix.join(".umeshu-fonts-v3");
    let sysreg = prefix.join("system.reg");
    reject_link(&sysreg)?;
    let kernel = resolve_target_in_prefix(prefix, "drive_c/windows/syswow64/kernel32.dll")?;
    let init = !stamp.is_file() || !sysreg.is_file() || !kernel.is_file();
    let expected = format!("{}\n", plan.font_stamp_key);
    let needs_registry = !plan.registry.is_empty()
        && (init || fs::read_to_string(&fonts).ok().as_deref() != Some(&expected));
    let needs_wine = init || needs_registry || !plan.pre_commands.is_empty();
    let prepared = (|| -> Result<()> {
        if needs_wine {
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
        if init {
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
        if needs_registry {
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
        if needs_wine || report.disc_image.is_some() {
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
        prepare_locked(plan, &report, &log)?;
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

fn wait_child_with_controls(
    child: &mut Child,
    controls: &mut Option<&Receiver<String>>,
    plan: &LaunchPlan,
    prefix: &Path,
    emit: &mut impl FnMut(Value) -> Result<()>,
) -> Result<(ExitStatus, bool)> {
    loop {
        let Some(rx) = *controls else {
            return Ok((child.wait()?, false));
        };
        if let Some(status) = child.try_wait()? {
            return Ok((status, false));
        }
        match rx.recv_timeout(Duration::from_millis(50)) {
            Ok(line) => match serde_json::from_str::<Control>(&line) {
                Ok(Control::Stop) => {
                    let _ = child.kill();
                    return Ok((child.wait()?, true));
                }
                Ok(Control::SetFps { fps }) => match update_live_fps(prefix, plan, fps) {
                    Ok(fps) => emit(json!({"event":"fps_updated","fps":fps}))?,
                    Err(e) => emit(json!({"event":"control_error","message":e.to_string()}))?,
                },
                Err(e) => emit(json!({"event":"control_error","message":e.to_string()}))?,
            },
            Err(RecvTimeoutError::Disconnected) => *controls = None,
            Err(RecvTimeoutError::Timeout) => {}
        }
    }
}

struct GameExit {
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
    emit: &mut impl FnMut(Value) -> Result<()>,
) -> Result<GameExit> {
    let (entry, stopped) =
        wait_child_with_controls(child, &mut controls, plan, &report.prefix_dir, emit)?;
    let mut exit = GameExit {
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
    let (wait_status, stopped_during_session) =
        wait_child_with_controls(&mut waiter.0, &mut controls, plan, &report.prefix_dir, emit)?;
    if !stopped_during_session && !wait_status.success() {
        return Err(format!("wineserver -w exited with {wait_status}").into());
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
    mut emit: impl FnMut(Value) -> Result<()>,
) -> Result<()> {
    let report = exec.resolve_plan(plan, dry_run || !skip_prepare)?;
    if dry_run {
        return emit(serde_json::to_value(report)?);
    }
    let (_guard, log) = exec.begin(&report.prefix_dir)?;
    emit(json!({"event":"preparing","prefix_dir":report.prefix_dir,"log_dir":log}))?;
    let run = (|| -> Result<GameExit> {
        if skip_prepare {
            if plan.prefix_env_paths.contains_key("DXMT_SHADER_CACHE_PATH") {
                prefix_ops::prepare_prefix_env_dirs(&report.prefix_dir, plan)?;
            } else {
                prefix_ops::prepare_dxvk_cache_dirs(&report.prefix_dir, plan)?;
            }
            // The previous session released D: even if staging remains current.
            sync_disc(&report)?;
        } else {
            prepare_locked(plan, &report, &log)?;
        }
        run_setup(
            &report,
            &report.env["WINESERVER"],
            &["-p2"],
            &log,
            "wineserver.log",
            10,
        )?;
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
        emit(json!({"event":"launched","pid":child.0.id()}))?;
        wait_game(&mut child.0, &report, &log, controls, plan, &mut emit)
    })();
    let cleanup = stop_server(&report, &log).and_then(|()| {
        umeshu_host::disc_image::unmount_managed_iso(&report.prefix_dir)?;
        Ok(())
    });
    let (code, stopped, signal, handed_off) = run
        .as_ref()
        .map(|s| (s.entry.code(), s.stopped, s.entry.signal(), s.handed_off))
        .unwrap_or_default();
    let abnormal = cleanup.is_err() || run.as_ref().map_or(true, |exit| exit.abnormal());
    let failure = run.err().or_else(|| cleanup.err());
    let session = json!({"handed_off":handed_off,"exit_code":code,"signal":signal,"stopped":stopped,"abnormal":abnormal,"error":failure.as_ref().map(ToString::to_string),
        "game_dir":exec.game_dir,"prefix_dir":report.prefix_dir,"log_dir":log,"plan":plan,"command":report.command});
    let path = log.join("session-report.json");
    write_atomic(&path, &serde_json::to_vec_pretty(&session)?)?;
    emit(
        json!({"event":"exited","exit_code":code,"signal":signal,"stopped":stopped,"abnormal":abnormal,"report":path}),
    )?;
    if let Some(err) = failure {
        return Err(err);
    }
    if abnormal {
        return Err(format!("Wine exited abnormally; see {}", path.display()).into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn handoff_preserves_signals_and_distinguishes_launcher_failure_from_stop() {
        let mut exit = GameExit {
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
