//! Pure POSIX Wine prefix preparation, template cloning, staging, and live control helpers.
//!
//! These operations mirror the prefix lifecycle steps shared by the Android
//! runtime (`PrefixManager`) and desktop host tooling, using only standard POSIX
//! filesystem operations so every behavior is unit-testable on desktop hosts.

use crate::paths::{
    copy_atomic, copy_directory_tree_with, ensure_symlink, identical_files, location, reject_link,
    resolve_target_in_prefix, symlink_or_copy, write_atomic, write_atomic_if_absent,
};
use std::collections::HashSet;
use std::ffi::OsString;
use std::fs;
use std::io::{self, Read};
use std::path::Path;
use umeshu_launch::{LaunchPlan, StageFile, StageMode, WriteFile};

const TEMPLATE_BINARY_EXTENSIONS: &[&str] = &[
    "dll", "exe", "drv", "ocx", "cpl", "sys", "acm", "ax", "ds", "scr", "tsp", "tlb", "nls",
];

const STANDARD_DRIVE_C_DIRS: &[&str] = &[
    "windows/system32/drivers/etc",
    "windows/system32/winmetadata",
    "windows/syswow64/winmetadata",
    "windows/globalization/sorting",
    "windows/Fonts",
    "windows/temp",
    "windows/inf",
    "Program Files",
    "Program Files/Common Files",
    "Program Files (x86)",
    "Program Files (x86)/Common Files",
    "Program Files (Arm)",
    "Program Files (Arm)/Common Files",
    "ProgramData",
    "users/Public/Documents",
    "users/Public/Desktop",
    "users/Public/AppData/Local",
    "users/Public/AppData/Roaming",
];

const GM_DLS: &str = "drive_c/windows/system32/drivers/gm.dls";

const BASE_REGISTRY_HIVES: &[&str] = &["system.reg", "user.reg", "userdef.reg"];

fn has_extension_ascii_ci(path: &Path, expected: &str) -> bool {
    path.extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| ext.eq_ignore_ascii_case(expected))
}

fn remove_file_if_exists(path: &Path) -> io::Result<()> {
    match fs::remove_file(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        other => other,
    }
}

/// Permanently opt out of Wine's automatic `wine.inf` prefix upgrade by writing
/// `"disable\n"` to `.update-timestamp` when it does not already contain that value.
pub fn disable_wine_auto_update(prefix: &Path) -> io::Result<()> {
    let stamp = resolve_target_in_prefix(prefix, ".update-timestamp")?;
    let already_disabled = fs::symlink_metadata(&stamp).is_ok_and(|meta| meta.is_file())
        && fs::read_to_string(&stamp).ok().as_deref() == Some("disable\n");
    if !already_disabled {
        write_atomic(&stamp, b"disable\n")?;
    }
    Ok(())
}

/// Remove regular PE/NLS binary files from a template Windows system directory
/// so cloned prefixes receive shared runtime links instead of duplicated copies.
pub fn strip_template_binaries(dir: &Path) -> io::Result<()> {
    if !dir.is_dir() {
        return Ok(());
    }
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        if !entry.file_type()?.is_file() {
            continue;
        }
        let path = entry.path();
        if path
            .extension()
            .and_then(|ext| ext.to_str())
            .is_some_and(|ext| {
                TEMPLATE_BINARY_EXTENSIONS
                    .iter()
                    .any(|candidate| ext.eq_ignore_ascii_case(candidate))
            })
        {
            remove_file_if_exists(&path)?;
        }
    }
    Ok(())
}

/// Check that a cached Wine prefix has all three ARM64/WoW64 registry hives.
/// Bundled templates also carry the schema and target from build_prefix_template.py.
pub fn valid_template(dir: &Path, platform: Option<&str>) -> bool {
    if !dir.is_dir() || dir.is_symlink() || dir.join("drive_c").is_symlink() {
        return false;
    }
    if let Some(platform) = platform {
        let manifest = dir.join("template.json");
        if manifest.is_symlink()
            || fs::read(manifest)
                .ok()
                .and_then(|data| serde_json::from_slice::<serde_json::Value>(&data).ok())
                != Some(serde_json::json!({
                    "schema_version": 1, "arch": "arm64", "wow64": true, "platform": platform
                }))
        {
            return false;
        }
    }
    BASE_REGISTRY_HIVES
        .iter()
        .all(|name| valid_hive(&dir.join(name)))
}

fn valid_hive(path: &Path) -> bool {
    if !fs::symlink_metadata(path).is_ok_and(|m| m.is_file()) {
        return false;
    }
    let mut header = Vec::new();
    fs::File::open(path)
        .and_then(|file| file.take(512).read_to_end(&mut header))
        .is_ok()
        && header.starts_with(b"WINE REGISTRY Version 2\n")
        && header
            .split(|c| *c == b'\n')
            .any(|line| line == b"#arch=win64")
}

// Keep a damaged hive for manual recovery and leave all other valid hives
// intact. Existing profile data may predate the managed initialization stamp.
fn restore_hive(source: &Path, target: &Path, user: &str) -> io::Result<()> {
    reject_link(source)?;
    reject_link(target)?;
    if valid_hive(target) {
        return Ok(());
    }
    let text = fs::read_to_string(source)?;
    if target.is_file() {
        for n in 1.. {
            let backup = target.with_extension(format!("reg.umeshu-backup-{n}"));
            match fs::hard_link(target, &backup) {
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                result => {
                    result?;
                    break;
                }
            }
        }
    }
    write_atomic(
        target,
        text.replace("__UMESHU_WINE_USER__", user).as_bytes(),
    )
}

fn copy_private(src: &Path, dst: &Path) -> io::Result<()> {
    // On APFS clonefile creates the destination exclusively with private
    // copy-on-write extents. Other volumes use an atomic byte copy.
    #[cfg(target_os = "macos")]
    {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;
        let from = CString::new(src.as_os_str().as_bytes())?;
        let to = CString::new(dst.as_os_str().as_bytes())?;
        // SAFETY: both NUL-terminated strings outlive the call. clonefile
        // never replaces an existing destination or follows a leaf there.
        if unsafe { libc::clonefile(from.as_ptr(), to.as_ptr(), 0) } == 0 {
            return Ok(());
        }
    }
    copy_atomic(src, dst)
}

// Preserve third-party replacements. Only Wine builtins carry this stamp.
// A stale symbolic link is replaced atomically without following its target.
fn install_module(src: &Path, dst: &Path, install: InstallFile) -> io::Result<()> {
    if fs::symlink_metadata(dst).is_ok_and(|m| m.is_file()) {
        let mut header = [0; 80];
        let mut file = fs::File::open(dst)?;
        if file.read_exact(&mut header).is_err() || &header[64..] != b"Wine builtin DLL" {
            return Ok(());
        }
    }
    install(src, dst)
}

type InstallFile = fn(&Path, &Path) -> io::Result<()>;

fn install_directory(src_dir: &Path, dst_dir: &Path, install: InstallFile) -> io::Result<()> {
    if !src_dir.is_dir() {
        return Ok(());
    }
    fs::create_dir_all(dst_dir)?;
    for entry in fs::read_dir(src_dir)? {
        let entry = entry?;
        let src_path = entry.path();
        if src_path.is_file() {
            install_module(&src_path, &dst_dir.join(entry.file_name()), install)?;
        }
    }
    Ok(())
}

// The build host's PE files must not be installed alongside native modules.
// Rebuild each side-by-side assembly from this runtime's Wine DLLs.
fn install_assemblies(
    windows: &Path,
    arm64: &Path,
    x86: &Path,
    install: InstallFile,
) -> io::Result<()> {
    let winsxs = windows.join("winsxs");
    let manifests = winsxs.join("manifests");
    reject_link(&winsxs)?;
    reject_link(&manifests)?;
    if !manifests.is_dir() {
        return Ok(());
    }
    for entry in fs::read_dir(&manifests)? {
        let entry = entry?;
        let name = entry.file_name();
        let Some(assembly) = name.to_str().and_then(|s| s.strip_suffix(".manifest")) else {
            continue;
        };
        let Some((arch, identity)) = assembly.split_once('_') else {
            continue;
        };
        let modules = match arch {
            "arm64" => arm64,
            "x86" => x86,
            _ => continue,
        };
        let files: &[(&str, &str)] = match identity.split('_').next() {
            Some("microsoft.windows.common-controls") => &[("comctl32_v6.dll", "comctl32.dll")],
            Some("microsoft.windows.gdiplus") => &[("gdiplus.dll", "gdiplus.dll")],
            Some("microsoft.vc80.crt") => &[
                ("msvcr80.dll", "msvcr80.dll"),
                ("msvcp80.dll", "msvcp80.dll"),
            ],
            Some("microsoft.vc90.crt") => &[
                ("msvcr90.dll", "msvcr90.dll"),
                ("msvcp90.dll", "msvcp90.dll"),
            ],
            _ => continue,
        };
        let dst = winsxs.join(assembly);
        reject_link(&dst)?;
        for (source, target) in files {
            let src = modules.join(source);
            if src.is_file() {
                install_module(&src, &dst.join(target), install)?;
            }
        }
    }
    Ok(())
}

/// Populate an independent prefix when the caller has not supplied a COW-capable wineserver.
pub fn sync_runtime_links(prefix: &Path, wine_dir: &Path) -> io::Result<()> {
    install_runtime(prefix, wine_dir, copy_private)
}

fn install_runtime(prefix: &Path, wine_dir: &Path, install: InstallFile) -> io::Result<()> {
    reject_link(prefix)?;
    let prefix = location(prefix)?;
    let wine_dir = location(wine_dir)?;
    let wine_lib = wine_dir.join("lib/wine");
    let aarch64_win = wine_lib.join("aarch64-windows");
    let i386_win = wine_lib.join("i386-windows");
    for rel in [
        "system32/drivers",
        "syswow64",
        "system32/winmetadata",
        "syswow64/winmetadata",
        "globalization/sorting",
        "command",
    ] {
        create_prefix_dir(&prefix, &format!("drive_c/windows/{rel}"))?;
    }
    let windows = prefix.join("drive_c/windows");
    let system32 = windows.join("system32");
    let syswow64 = windows.join("syswow64");
    let drivers_dir = system32.join("drivers");

    install_directory(&aarch64_win, &system32, install)?;
    install_directory(&i386_win, &syswow64, install)?;
    install_assemblies(&windows, &aarch64_win, &i386_win, install)?;
    for name in [
        "explorer.exe",
        "hh.exe",
        "notepad.exe",
        "regedit.exe",
        "winhlp32.exe",
    ] {
        let file = aarch64_win.join(name);
        if file.is_file() {
            install_module(&file, &windows.join(name), install)?;
        }
    }
    let start = i386_win.join("start.exe");
    if start.is_file() {
        install_module(&start, &windows.join("command/start.exe"), install)?;
    }
    if aarch64_win.is_dir() {
        for entry in fs::read_dir(&aarch64_win)? {
            let entry = entry?;
            let src_path = entry.path();
            if src_path.is_file() && has_extension_ascii_ci(&src_path, "sys") {
                install_module(&src_path, &drivers_dir.join(entry.file_name()), install)?;
            }
        }
    }

    // The wineserver's module COW protection only covers WINE_DLL_DIR.
    // NLS and WinMD live in share/wine, so always give them private copies.
    for (dir, suffix, dst) in [("nls", "nls", ""), ("winmd", "winmd", "winmetadata")] {
        let source = wine_dir.join("share/wine").join(dir);
        if source.is_dir() {
            for entry in fs::read_dir(&source)? {
                let entry = entry?;
                let file = entry.path();
                if file.is_file() && has_extension_ascii_ci(&file, suffix) {
                    for system in [&system32, &syswow64] {
                        copy_private(&file, &system.join(dst).join(entry.file_name()))?;
                    }
                }
            }
        }
    }
    let sort_default = wine_dir.join("share/wine/nls/sortdefault.nls");
    if sort_default.is_file() {
        copy_private(
            &sort_default,
            &windows.join("globalization/sorting/sortdefault.nls"),
        )?;
    }
    Ok(())
}

fn create_prefix_dir(prefix: &Path, rel: &str) -> io::Result<()> {
    let path = resolve_target_in_prefix(prefix, rel)?;
    reject_link(&path)?;
    fs::create_dir_all(path)
}

fn prepare_user_dirs(prefix: &Path, user: &str) -> io::Result<()> {
    if user.is_empty()
        || user == "."
        || user == ".."
        || user.contains(['/', '\\', ':'])
        || user.chars().any(char::is_control)
    {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "invalid prefix user name",
        ));
    }
    for dir in [
        "Temp",
        "Documents",
        "Desktop",
        "Downloads",
        "Music",
        "Pictures",
        "Videos",
        "Saved Games",
        "AppData/Local",
        "AppData/Local/Temp",
        "AppData/LocalLow",
        "AppData/Roaming",
    ] {
        create_prefix_dir(prefix, &format!("drive_c/users/{user}/{dir}"))?;
    }
    Ok(())
}

fn normalize_wine_user(raw: &str) -> Option<&str> {
    let tail = raw.rsplit(['/', '\\']).next().unwrap_or(raw);
    (!tail.is_empty()).then_some(tail)
}

#[cfg(unix)]
fn unix_passwd_user() -> Option<String> {
    use std::ffi::CStr;
    // SAFETY: getuid takes no arguments and returns a scalar.
    let uid = unsafe { libc::getuid() };
    // SAFETY: The selector is a valid sysconf constant with no pointer arguments.
    let mut buf_len = match unsafe { libc::sysconf(libc::_SC_GETPW_R_SIZE_MAX) } {
        n if n > 0 && n <= 65_536 => n as usize,
        _ => 1024,
    };
    loop {
        let mut pwd = std::mem::MaybeUninit::<libc::passwd>::zeroed();
        let mut buf = vec![0u8; buf_len];
        let mut result: *mut libc::passwd = std::ptr::null_mut();
        // SAFETY: pwd, result and the buffer are disjoint writable storage.
        // buf.len() is the byte capacity passed to getpwuid_r.
        let rc = unsafe {
            libc::getpwuid_r(
                uid,
                pwd.as_mut_ptr(),
                buf.as_mut_ptr().cast::<libc::c_char>(),
                buf.len(),
                &mut result,
            )
        };
        if rc == libc::ERANGE && buf_len < 65_536 {
            buf_len *= 2;
            continue;
        }
        if rc != 0 || result.is_null() {
            return None;
        }
        // SAFETY: On success a non-null result points at the initialized pwd.
        let pw_name = unsafe { (*result).pw_name };
        if pw_name.is_null() {
            return None;
        }
        // SAFETY: pw_name is a non-null NUL-terminated field in the live buffer.
        let name = unsafe { CStr::from_ptr(pw_name) }.to_string_lossy();
        return (!name.is_empty()).then(|| name.into_owned());
    }
}

/// Resolve the Wine user name matching `ntdll/unix/loader.c:set_home_dir()`:
/// `$USER` if non-empty, otherwise `getpwuid(getuid())->pw_name`, falling back to `"wine"`.
fn resolve_wine_user(env_user: Option<&str>, passwd_user: Option<&str>) -> String {
    env_user
        .and_then(normalize_wine_user)
        .or_else(|| passwd_user.and_then(normalize_wine_user))
        .unwrap_or("wine")
        .to_owned()
}

fn current_wine_user() -> String {
    let env_user = std::env::var("USER").ok();
    #[cfg(unix)]
    let passwd_user = if env_user.as_deref().and_then(normalize_wine_user).is_some() {
        None
    } else {
        unix_passwd_user()
    };
    #[cfg(not(unix))]
    let passwd_user: Option<String> = None;
    resolve_wine_user(env_user.as_deref(), passwd_user.as_deref())
}

/// Ensure the current Wine user has private shell folders and DirectMusic has a default collection.
pub fn prepare_user_and_music(prefix: &Path) -> io::Result<()> {
    let user = current_wine_user();
    prepare_user_dirs(prefix, &user)?;
    let target = resolve_target_in_prefix(prefix, GM_DLS)?;
    reject_link(&target)?;
    match fs::symlink_metadata(&target) {
        Ok(meta) if meta.is_file() => Ok(()),
        Ok(_) => Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "gm.dls is not a regular file",
        )),
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            write_atomic_if_absent(&target, &crate::gm_dls::collection())
        }
        Err(err) => Err(err),
    }
}

/// Clone a template using private copies. Use install_prefix_runtime to enable
/// Wine's protected module links when the host has a suitable wineserver.
pub fn clone_from_template(template_dir: &Path, prefix: &Path, wine_dir: &Path) -> io::Result<()> {
    install_prefix_runtime(Some(template_dir), prefix, wine_dir, None)
}

/// Install runtime files, optionally cloning a prefix first. Only a wineserver
/// with the COW marker may share modules, and it must run with WINE_DLL_DIR.
pub fn install_prefix_runtime(
    template: Option<&Path>,
    prefix: &Path,
    wine_dir: &Path,
    wineserver: Option<&Path>,
) -> io::Result<()> {
    let install: InstallFile = if let Some(server) = wineserver
        && crate::prefix_links::server_supports_module_links(server)?
    {
        symlink_or_copy
    } else {
        copy_private
    };
    let Some(template_dir) = template else {
        return install_runtime(prefix, wine_dir, install);
    };
    reject_link(template_dir)?;
    reject_link(&template_dir.join("drive_c"))?;
    reject_link(prefix)?;
    fs::create_dir_all(prefix)?;

    let tpl_drive_c = template_dir.join("drive_c");
    let dst_drive_c = prefix.join("drive_c");
    if tpl_drive_c.is_dir() {
        copy_directory_tree_with(&tpl_drive_c, &dst_drive_c, |src, dst| {
            reject_link(dst)?;
            if dst.is_file() {
                return Ok(());
            }
            copy_atomic(src, dst)
        })?;
    }

    for rel in STANDARD_DRIVE_C_DIRS {
        create_prefix_dir(prefix, &format!("drive_c/{rel}"))?;
    }

    prepare_user_and_music(prefix)?;
    let dosdevices = prefix.join("dosdevices");
    create_prefix_dir(prefix, "dosdevices")?;
    ensure_symlink(Path::new("../drive_c"), &dosdevices.join("c:"))?;
    ensure_symlink(Path::new("/"), &dosdevices.join("z:"))?;

    install_runtime(prefix, wine_dir, install)?;
    let user = crate::wine_registry::encode_wine_string(&current_wine_user(), false);

    for hive in BASE_REGISTRY_HIVES {
        let src = template_dir.join(hive);
        if src.is_file() {
            restore_hive(&src, &prefix.join(hive), &user)?;
        }
    }

    disable_wine_auto_update(prefix)?;
    Ok(())
}

/// Remove stale `umeshu_game_*` font entries from the prefix's Windows Fonts
/// directory that are no longer referenced by `stage_files`.
pub fn cleanup_stale_game_fonts(prefix: &Path, stage_files: &[StageFile]) -> io::Result<()> {
    let probe = resolve_target_in_prefix(prefix, "drive_c/windows/Fonts/.probe")?;
    let fonts_dir = probe
        .parent()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "invalid fonts directory"))?;
    if !fonts_dir.is_dir() {
        return Ok(());
    }

    let active_names: HashSet<OsString> = stage_files
        .iter()
        .filter(|stage| {
            stage.asset_id.starts_with("game_font:")
                || Path::new(&stage.target_in_prefix)
                    .file_name()
                    .is_some_and(|name| name.to_string_lossy().starts_with("umeshu_game_"))
        })
        .filter_map(|stage| Path::new(&stage.target_in_prefix).file_name())
        .map(OsString::from)
        .collect();

    for entry in fs::read_dir(fonts_dir)? {
        let entry = entry?;
        let name = entry.file_name();
        if name.to_string_lossy().starts_with("umeshu_game_") && !active_names.contains(&name) {
            remove_file_if_exists(&entry.path())?;
        }
    }
    Ok(())
}

const DXVK_CACHE_KEYS: [&str; 2] = ["DXVK_STATE_CACHE_PATH", "DXVK_SHADER_CACHE_PATH"];

/// Restore DXVK cache directories even when launching a previously prepared prefix.
pub fn prepare_dxvk_cache_dirs(prefix: &Path, plan: &LaunchPlan) -> io::Result<()> {
    let mut previous = None;
    for key in DXVK_CACHE_KEYS {
        if let Some(rel) = plan.prefix_env_paths.get(key)
            && previous != Some(rel)
        {
            let dir = resolve_target_in_prefix(prefix, rel)?;
            reject_link(&dir)?;
            fs::create_dir_all(dir)?;
            previous = Some(rel);
        }
    }
    Ok(())
}

/// Ensure directories required by `plan.prefix_env_paths` exist inside `prefix`.
///
/// Paths corresponding to planned files (`write_files`, `stage_files`,
/// `live_controls.target_fps_file`, or an existing regular file) have their parent
/// directory created; all other paths are created as directories.
pub fn prepare_prefix_env_dirs(prefix: &Path, plan: &LaunchPlan) -> io::Result<()> {
    let mut planned_files: HashSet<&str> = HashSet::new();
    for write in &plan.write_files {
        planned_files.insert(write.target_in_prefix.as_str());
    }
    for stage in &plan.stage_files {
        planned_files.insert(stage.target_in_prefix.as_str());
    }
    if let Some(fps_file) = plan.live_controls.target_fps_file.as_deref() {
        planned_files.insert(fps_file);
    }

    prepare_dxvk_cache_dirs(prefix, plan)?;
    for (key, rel_path) in &plan.prefix_env_paths {
        if DXVK_CACHE_KEYS.contains(&key.as_str()) {
            continue;
        }
        let resolved = resolve_target_in_prefix(prefix, rel_path)?;
        reject_link(&resolved)?;
        let is_file = planned_files.contains(rel_path.as_str()) || resolved.is_file();
        if is_file {
            let parent = resolved.parent().ok_or_else(|| {
                io::Error::new(io::ErrorKind::InvalidInput, "invalid environment path")
            })?;
            fs::create_dir_all(parent)?;
        } else {
            fs::create_dir_all(&resolved)?;
        }
    }
    Ok(())
}

/// Atomically write all planned text files into `prefix`, respecting each entry's
/// `overwrite` flag.
pub fn write_planned_files(prefix: &Path, write_files: &[WriteFile]) -> io::Result<()> {
    for entry in write_files {
        let target = resolve_target_in_prefix(prefix, &entry.target_in_prefix)?;
        if !entry.overwrite && target.is_file() {
            continue;
        }
        write_atomic(&target, entry.contents.as_bytes())?;
    }
    Ok(())
}

/// Run [`cleanup_stale_game_fonts`], [`prepare_prefix_env_dirs`], and
/// [`write_planned_files`] for `plan`.
pub fn prepare_planned_files(prefix: &Path, plan: &LaunchPlan) -> io::Result<()> {
    prepare_user_and_music(prefix)?;
    cleanup_stale_game_fonts(prefix, &plan.stage_files)?;
    prepare_prefix_env_dirs(prefix, plan)?;
    write_planned_files(prefix, &plan.write_files)?;
    Ok(())
}

/// Stage a single file from `source` to `target_in_prefix` inside `prefix`.
///
/// - When `mode` is [`StageMode::SymlinkOrCopy`]: leaves an existing symlink
///   pointing to `source` untouched, leaves an identical regular file untouched
///   when `!force_copy`, and otherwise atomically creates a symlink (falling back
///   to an atomic copy if linking fails).
/// - When `mode` is [`StageMode::Copy`]: leaves an identical unshared regular
///   file untouched when `!force_copy`, and otherwise atomically copies `source`
///   to the target (replacing any symlink without following it).
pub fn stage_file_to_prefix(
    prefix: &Path,
    source: &Path,
    target_in_prefix: &str,
    mode: StageMode,
    force_copy: bool,
) -> io::Result<()> {
    let source_meta = fs::metadata(source)?;
    if !source_meta.is_file() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("stage source is not a file: {}", source.display()),
        ));
    }
    let target = resolve_target_in_prefix(prefix, target_in_prefix)?;

    // Synthesize Windows/Unity OS fallback family aliases (Arial, Microsoft YaHei,
    // MS Gothic, etc.) into a shared cached TTC when staging `umeshu_cjk.ttc`,
    // falling back cleanly to the raw source file if unrecognized.
    let compat_source = if umeshu_font::is_compat_cjk_font_target(target_in_prefix) {
        umeshu_font::ensure_compat_cjk_ttc(prefix, source)
            .ok()
            .flatten()
    } else {
        None
    };
    let effective_source = compat_source.as_deref().unwrap_or(source);

    match mode {
        StageMode::SymlinkOrCopy => {
            if fs::read_link(&target).ok().as_deref() == Some(effective_source) {
                return Ok(());
            }
            if !force_copy && identical_files(effective_source, &target)? {
                return Ok(());
            }
            symlink_or_copy(effective_source, &target)
        }
        StageMode::Copy => {
            if !force_copy && identical_files(effective_source, &target)? {
                return Ok(());
            }
            copy_atomic(effective_source, &target)
        }
    }
}

/// Atomically update the live target FPS control file inside `prefix`.
///
/// Returns [`io::ErrorKind::Unsupported`] if `plan` does not support live FPS
/// updates or omits `target_fps_file`. Normalizes `0` as unlimited (`0`) and
/// clamps non-zero values to `15..=120`, writing `"{normalized}\n"` atomically
/// and returning `normalized`.
pub fn update_live_target_fps(prefix: &Path, plan: &LaunchPlan, fps: u32) -> io::Result<u32> {
    let rel_path = plan
        .live_controls
        .target_fps_file
        .as_deref()
        .filter(|path| plan.live_controls.supports_live_fps && !path.trim().is_empty())
        .ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::Unsupported,
                format!(
                    "live frame rate cap is not supported for {:?}",
                    plan.graphics
                ),
            )
        })?;
    let normalized = if fps == 0 { 0 } else { fps.clamp(15, 120) };
    let target = resolve_target_in_prefix(prefix, rel_path)?;
    write_atomic(&target, format!("{normalized}\n").as_bytes())?;
    Ok(normalized)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::delete_tree;
    use std::collections::BTreeMap;
    use std::os::unix::fs::symlink;
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU64, Ordering};
    use umeshu_launch::{
        DisplayPlan, LAUNCH_SCHEMA_VERSION, LiveControlsPlan, PresentationPlan, SurfaceBackendKind,
    };
    use umeshu_profile::{
        ExecutableArch, FastForwardMode, GraphicsPath, Orientation, ScalingMode, TouchMode,
        UpscalerMode,
    };

    static TEST_COUNTER: AtomicU64 = AtomicU64::new(0);

    struct TempDir {
        root: PathBuf,
    }

    impl TempDir {
        fn new(label: &str) -> Self {
            let base = std::env::temp_dir().canonicalize().unwrap();
            let root = base.join(format!(
                "umeshu-host-ops-{label}-{}-{}",
                std::process::id(),
                TEST_COUNTER.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir_all(&root).unwrap();
            Self { root }
        }

        fn path(&self) -> &Path {
            &self.root
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = delete_tree(&self.root);
        }
    }

    fn minimal_plan() -> LaunchPlan {
        LaunchPlan {
            schema_version: LAUNCH_SCHEMA_VERSION,
            prefix_id: "default".to_string(),
            arch: ExecutableArch::X86,
            graphics: GraphicsPath::DxvkVulkan,
            disc_image: None,
            executable: "game.exe".to_string(),
            working_dir: ".".to_string(),
            args: Vec::new(),
            env: BTreeMap::new(),
            prefix_env_paths: BTreeMap::new(),
            stage_files: Vec::new(),
            write_files: Vec::new(),
            registry: Vec::new(),
            pre_commands: Vec::new(),
            display: DisplayPlan {
                virtual_width: 1920,
                virtual_height: 1080,
                max_refresh_mhz: 60_000,
            },
            presentation: PresentationPlan {
                scaling: ScalingMode::Fit,
                upscaler: UpscalerMode::Off,
                orientation: Orientation::Auto,
                touch_mode: TouchMode::Direct,
                fast_forward_mode: FastForwardMode::Hold,
            },
            surface_backend: SurfaceBackendKind::Vulkan,
            use_turnip: false,
            live_controls: LiveControlsPlan::default(),
            font_stamp_key: "stamp".to_string(),
            warnings: Vec::new(),
        }
    }

    #[test]
    fn disable_wine_auto_update_is_idempotent_and_replaces_symlinks() {
        let tmp = TempDir::new("auto-update");
        let prefix = tmp.path().join("prefix");
        let outside = tmp.path().join("outside.txt");
        fs::create_dir_all(&prefix).unwrap();
        fs::write(&outside, b"untouched").unwrap();
        symlink(&outside, prefix.join(".update-timestamp")).unwrap();

        disable_wine_auto_update(&prefix).unwrap();
        assert!(
            !fs::symlink_metadata(prefix.join(".update-timestamp"))
                .unwrap()
                .is_symlink()
        );
        assert_eq!(
            fs::read_to_string(prefix.join(".update-timestamp")).unwrap(),
            "disable\n"
        );
        assert_eq!(fs::read(&outside).unwrap(), b"untouched");

        // Second call preserves the file without error.
        disable_wine_auto_update(&prefix).unwrap();
        assert_eq!(
            fs::read_to_string(prefix.join(".update-timestamp")).unwrap(),
            "disable\n"
        );
    }

    #[test]
    fn strip_template_binaries_removes_matching_regular_files_only() {
        let tmp = TempDir::new("strip");
        let sys32 = tmp.path().join("system32");
        let external = tmp.path().join("ext.dll");
        fs::create_dir_all(sys32.join("nested.dll")).unwrap();
        fs::write(&external, b"ext").unwrap();
        symlink(&external, sys32.join("linked.dll")).unwrap();

        for ext in TEMPLATE_BINARY_EXTENSIONS {
            fs::write(sys32.join(format!("mod.{ext}")), b"bin").unwrap();
            fs::write(
                sys32.join(format!("MOD_UPPER.{}", ext.to_ascii_uppercase())),
                b"bin",
            )
            .unwrap();
        }
        fs::write(sys32.join("config.ini"), b"keep").unwrap();
        fs::write(sys32.join("notes.txt"), b"keep").unwrap();

        strip_template_binaries(&sys32).unwrap();

        for ext in TEMPLATE_BINARY_EXTENSIONS {
            assert!(!sys32.join(format!("mod.{ext}")).exists());
            assert!(
                !sys32
                    .join(format!("MOD_UPPER.{}", ext.to_ascii_uppercase()))
                    .exists()
            );
        }
        assert!(sys32.join("config.ini").is_file());
        assert!(sys32.join("notes.txt").is_file());
        assert!(sys32.join("nested.dll").is_dir());
        assert!(
            fs::symlink_metadata(sys32.join("linked.dll"))
                .unwrap()
                .is_symlink()
        );
        assert!(external.is_file());

        // Missing directory is a no-op.
        strip_template_binaries(&tmp.path().join("missing")).unwrap();
    }

    #[test]
    fn prepares_user_folders_without_following_links_or_replacing_files() {
        let tmp = TempDir::new("user-dirs");
        let prefix = tmp.path().join("prefix");
        for user in ["..", ".", "../escape", "a/b", "a\\b", "x:y", ""] {
            assert!(prepare_user_dirs(&prefix, user).is_err());
        }
        prepare_user_dirs(&prefix, "Guest").unwrap();
        let home = prefix.join("drive_c/users/Guest");
        for name in [
            "Temp",
            "Documents",
            "Desktop",
            "Downloads",
            "Music",
            "Pictures",
            "Videos",
            "Saved Games",
            "AppData/Local",
            "AppData/Local/Temp",
            "AppData/LocalLow",
            "AppData/Roaming",
        ] {
            assert!(home.join(name).is_dir(), "missing {name}");
        }
        fs::write(home.join("Documents/save"), b"save").unwrap();
        prepare_user_dirs(&prefix, "Guest").unwrap();
        assert_eq!(fs::read(home.join("Documents/save")).unwrap(), b"save");
        symlink(tmp.path(), prefix.join("drive_c/users/Other")).unwrap();
        assert!(prepare_user_dirs(&prefix, "Other").is_err());
        assert!(!tmp.path().join("Documents").exists());
        let temp = home.join("AppData/Local/Temp");
        fs::remove_dir(&temp).unwrap();
        symlink(tmp.path(), &temp).unwrap();
        assert_eq!(
            prepare_user_dirs(&prefix, "Guest").unwrap_err().kind(),
            io::ErrorKind::InvalidInput
        );
        assert_eq!(fs::read_link(&temp).unwrap(), tmp.path());
        fs::remove_file(temp).unwrap();
        fs::remove_dir(home.join("Desktop")).unwrap();
        fs::write(home.join("Desktop"), b"keep").unwrap();
        assert!(prepare_user_dirs(&prefix, "Guest").is_err());
        assert_eq!(fs::read(home.join("Desktop")).unwrap(), b"keep");
    }

    #[test]
    fn resolves_wine_user_like_ntdll_loader() {
        assert_eq!(resolve_wine_user(Some("alice"), Some("u0_a489")), "alice");
        assert_eq!(resolve_wine_user(Some("domain\\bob"), None), "bob");
        assert_eq!(resolve_wine_user(Some("/path/carol"), None), "carol");
        assert_eq!(resolve_wine_user(Some(""), Some("u0_a489")), "u0_a489");
        assert_eq!(resolve_wine_user(None, Some("u0_a489")), "u0_a489");
        assert_eq!(resolve_wine_user(None, None), "wine");
    }

    #[test]
    fn fallback_dls_has_consistent_riff_sizes_and_preserves_existing_collection() {
        use std::os::unix::fs::MetadataExt;
        let tmp = TempDir::new("music");
        let prefix = tmp.path();
        prepare_user_and_music(prefix).unwrap();
        let target = prefix.join("drive_c/windows/system32/drivers/gm.dls");
        let inode = target.metadata().unwrap().ino();
        let data = fs::read(&target).unwrap();
        assert_eq!(&data[..4], b"RIFF");
        assert_eq!(
            u32::from_le_bytes(data[4..8].try_into().unwrap()) as usize,
            data.len() - 8
        );
        assert_eq!(&data[8..12], b"DLS ");
        fn item<'a>(mut children: &'a [u8], id: &[u8; 4]) -> &'a [u8] {
            while !children.is_empty() {
                let size = u32::from_le_bytes(children[4..8].try_into().unwrap()) as usize;
                let payload = &children[8..8 + size];
                if &children[..4] == id {
                    return payload;
                }
                if &children[..4] == b"LIST" && &payload[..4] == id {
                    return &payload[4..];
                }
                children = &children[8 + size.next_multiple_of(2)..];
            }
            panic!("missing chunk {id:?}")
        }
        let chunks = &data[12..];
        assert_eq!(
            item(chunks, b"dlid"),
            [
                0x73, 0x86, 0x7e, 0xf1, 0xb4, 0xc3, 0xd1, 0x11, 0x87, 0x0b, 0x00, 0x60, 0x08, 0x93,
                0xb1, 0xbd
            ]
        );
        assert_eq!(item(chunks, b"colh"), 1u32.to_le_bytes());
        assert_eq!(item(chunks, b"ptbl"), [8, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0]);
        let ins = item(item(chunks, b"lins"), b"ins ");
        assert_eq!(item(ins, b"insh").len(), 12);
        let region = item(item(ins, b"lrgn"), b"rgn ");
        assert_eq!(item(region, b"rgnh").len(), 12);
        assert_eq!(item(region, b"wsmp").len(), 36);
        assert_eq!(item(region, b"wlnk").len(), 12);
        let wave = item(item(chunks, b"wvpl"), b"wave");
        assert_eq!(item(wave, b"fmt ").len(), 16);
        assert_eq!(item(wave, b"data").len(), 64);
        prepare_user_and_music(prefix).unwrap();
        assert_eq!(target.metadata().unwrap().ino(), inode);
        assert_eq!(data, crate::gm_dls::collection());
        fs::write(&target, b"user collection").unwrap();
        prepare_user_and_music(prefix).unwrap();
        assert_eq!(fs::read(&target).unwrap(), b"user collection");
        let template = tmp.path().join("template");
        let preset = template.join(GM_DLS);
        fs::create_dir_all(preset.parent().unwrap()).unwrap();
        fs::write(preset, b"template collection").unwrap();
        clone_from_template(&template, prefix, &tmp.path().join("wine")).unwrap();
        assert_eq!(fs::read(&target).unwrap(), b"user collection");
    }

    #[test]
    fn clone_from_template_and_sync_runtime_links_populate_prefix() {
        let tmp = TempDir::new("clone");
        let template = tmp.path().join("template");
        let wine = tmp.path().join("wine");
        let prefix = tmp.path().join("prefix");

        // Template files and registry hives.
        fs::create_dir_all(template.join("drive_c/windows/system32/drivers/etc")).unwrap();
        fs::write(
            template.join("drive_c/windows/system32/drivers/etc/hosts"),
            b"127.0.0.1 localhost\n",
        )
        .unwrap();
        fs::write(template.join("system.reg"), b"WINE REGISTRY Version 2\n").unwrap();
        fs::write(template.join("user.reg"), b"WINE REGISTRY Version 2\n").unwrap();
        fs::write(template.join("userdef.reg"), b"WINE REGISTRY Version 2\n").unwrap();

        // Wine runtime assets.
        let aarch64 = wine.join("lib/wine/aarch64-windows");
        let i386 = wine.join("lib/wine/i386-windows");
        let nls = wine.join("share/wine/nls");
        let winmd = wine.join("share/wine/winmd");
        for dir in [&aarch64, &i386, &nls, &winmd] {
            fs::create_dir_all(dir).unwrap();
        }
        fs::write(aarch64.join("kernel32.dll"), b"k64").unwrap();
        fs::write(aarch64.join("explorer.exe"), b"exp").unwrap();
        fs::write(aarch64.join("mountmgr.sys"), b"drv").unwrap();
        fs::write(i386.join("kernel32.dll"), b"k32").unwrap();
        fs::write(nls.join("c_932.nls"), b"nls932").unwrap();
        fs::write(nls.join("sortdefault.nls"), b"sort").unwrap();
        fs::write(winmd.join("windows.foundation.winmd"), b"winmd").unwrap();

        let server = wine.join("wineserver");
        fs::write(&server, crate::prefix_links::MODULE_LINKS_FEATURE).unwrap();
        install_prefix_runtime(Some(&template), &prefix, &wine, Some(&server)).unwrap();


        assert_eq!(
            fs::read_to_string(prefix.join("drive_c/windows/system32/drivers/etc/hosts")).unwrap(),
            "127.0.0.1 localhost\n"
        );
        for rel in STANDARD_DRIVE_C_DIRS {
            assert!(
                prefix.join("drive_c").join(rel).is_dir(),
                "missing standard dir: {rel}"
            );
        }
        assert_eq!(
            fs::read_link(prefix.join("dosdevices/c:")).unwrap(),
            Path::new("../drive_c")
        );
        assert_eq!(
            fs::read_link(prefix.join("dosdevices/z:")).unwrap(),
            Path::new("/")
        );
        assert_eq!(
            fs::read_link(prefix.join("drive_c/windows/system32/kernel32.dll")).unwrap(),
            aarch64.join("kernel32.dll")
        );
        assert_eq!(
            fs::read_link(prefix.join("drive_c/windows/syswow64/kernel32.dll")).unwrap(),
            i386.join("kernel32.dll")
        );
        assert_eq!(
            fs::read_link(prefix.join("drive_c/windows/explorer.exe")).unwrap(),
            aarch64.join("explorer.exe")
        );
        assert_eq!(
            fs::read_link(prefix.join("drive_c/windows/system32/drivers/mountmgr.sys")).unwrap(),
            aarch64.join("mountmgr.sys")
        );
        for (rel, contents) in [
            ("system32/c_932.nls", "nls932"),
            ("syswow64/c_932.nls", "nls932"),
            ("globalization/sorting/sortdefault.nls", "sort"),
            ("system32/winmetadata/windows.foundation.winmd", "winmd"),
            ("syswow64/winmetadata/windows.foundation.winmd", "winmd"),
        ] {
            let path = prefix.join("drive_c/windows").join(rel);
            assert!(!path.is_symlink());
            assert_eq!(fs::read_to_string(path).unwrap(), contents);
        }
        for hive in BASE_REGISTRY_HIVES {
            assert_eq!(
                fs::read_to_string(prefix.join(hive)).unwrap(),
                "WINE REGISTRY Version 2\n"
            );
        }
        assert_eq!(
            fs::read_to_string(prefix.join(".update-timestamp")).unwrap(),
            "disable\n"
        );
    }

    #[test]
    fn prepare_planned_files_cleans_stale_fonts_prepares_env_dirs_and_writes_files() {
        let tmp = TempDir::new("planned");
        let prefix = tmp.path().join("prefix");
        let fonts_dir = prefix.join("drive_c/windows/fonts");
        fs::create_dir_all(&fonts_dir).unwrap();
        fs::write(fonts_dir.join("umeshu_game_keep.ttf"), b"keep").unwrap();
        fs::write(fonts_dir.join("umeshu_game_stale.ttf"), b"stale").unwrap();
        symlink(
            tmp.path().join("missing.ttf"),
            fonts_dir.join("umeshu_game_broken.ttf"),
        )
        .unwrap();
        fs::write(fonts_dir.join("system_font.ttf"), b"sys").unwrap();

        let mut plan = minimal_plan();
        plan.stage_files.push(StageFile {
            asset_id: "game_font:custom.ttf".to_string(),
            target_in_prefix: "drive_c/windows/Fonts/umeshu_game_keep.ttf".to_string(),
            mode: StageMode::SymlinkOrCopy,
            optional: false,
        });
        plan.prefix_env_paths
            .insert("CACHE_DIR".to_string(), "cache/dxvk".to_string());
        plan.prefix_env_paths
            .insert("CONFIG_FILE".to_string(), "cfg/dxvk.conf".to_string());
        plan.write_files.push(WriteFile {
            target_in_prefix: "cfg/dxvk.conf".to_string(),
            contents: "dxgi.maxFrameRate = 60\n".to_string(),
            overwrite: false,
        });
        plan.write_files.push(WriteFile {
            target_in_prefix: "cfg/always.ini".to_string(),
            contents: "v1\n".to_string(),
            overwrite: true,
        });

        prepare_planned_files(&prefix, &plan).unwrap();

        assert!(fonts_dir.join("umeshu_game_keep.ttf").is_file());
        assert!(!fonts_dir.join("umeshu_game_stale.ttf").exists());
        assert!(fs::symlink_metadata(fonts_dir.join("umeshu_game_broken.ttf")).is_err());
        assert!(fonts_dir.join("system_font.ttf").is_file());

        assert!(prefix.join("cache/dxvk").is_dir());
        assert!(prefix.join("cfg").is_dir());
        assert_eq!(
            fs::read_to_string(prefix.join("cfg/dxvk.conf")).unwrap(),
            "dxgi.maxFrameRate = 60\n"
        );
        assert_eq!(
            fs::read_to_string(prefix.join("cfg/always.ini")).unwrap(),
            "v1\n"
        );

        // Non-overwrite file is preserved; overwrite file is updated.
        fs::write(prefix.join("cfg/dxvk.conf"), b"user-custom\n").unwrap();
        plan.write_files[1].contents = "v2\n".to_string();
        prepare_planned_files(&prefix, &plan).unwrap();
        assert_eq!(
            fs::read_to_string(prefix.join("cfg/dxvk.conf")).unwrap(),
            "user-custom\n"
        );
        assert_eq!(
            fs::read_to_string(prefix.join("cfg/always.ini")).unwrap(),
            "v2\n"
        );
    }

    #[test]
    fn stage_file_to_prefix_handles_symlink_and_copy_modes() {
        let tmp = TempDir::new("stage-file");
        let prefix = tmp.path().join("prefix");
        let src_a = tmp.path().join("a.dll");
        let src_b = tmp.path().join("b.dll");
        fs::create_dir_all(&prefix).unwrap();
        fs::write(&src_a, b"AAAA").unwrap();
        fs::write(&src_b, b"BBBB").unwrap();

        // SymlinkOrCopy creates symlink.
        stage_file_to_prefix(
            &prefix,
            &src_a,
            "drive_c/windows/Fonts/umeshu_game_a.ttf",
            StageMode::SymlinkOrCopy,
            false,
        )
        .unwrap();
        let font_target = prefix.join("drive_c/windows/Fonts/umeshu_game_a.ttf");
        assert_eq!(fs::read_link(&font_target).unwrap(), src_a);

        // SymlinkOrCopy keeps identical regular file when !force_copy, replaces when force_copy.
        let regular_target = prefix.join("drive_c/windows/Fonts/umeshu_game_reg.ttf");
        fs::write(&regular_target, b"AAAA").unwrap();
        stage_file_to_prefix(
            &prefix,
            &src_a,
            "drive_c/windows/Fonts/umeshu_game_reg.ttf",
            StageMode::SymlinkOrCopy,
            false,
        )
        .unwrap();
        assert!(!fs::symlink_metadata(&regular_target).unwrap().is_symlink());
        stage_file_to_prefix(
            &prefix,
            &src_a,
            "drive_c/windows/Fonts/umeshu_game_reg.ttf",
            StageMode::SymlinkOrCopy,
            true,
        )
        .unwrap();
        assert_eq!(fs::read_link(&regular_target).unwrap(), src_a);

        // Copy mode replaces symlinks and detects same-length content differences.
        let dll_target = prefix.join("drive_c/windows/syswow64/d3d9.dll");
        fs::create_dir_all(dll_target.parent().unwrap()).unwrap();
        symlink(&src_a, &dll_target).unwrap();
        stage_file_to_prefix(
            &prefix,
            &src_a,
            "drive_c/windows/syswow64/d3d9.dll",
            StageMode::Copy,
            false,
        )
        .unwrap();
        assert!(!fs::symlink_metadata(&dll_target).unwrap().is_symlink());
        assert_eq!(fs::read(&dll_target).unwrap(), b"AAAA");

        // Same length, different content -> updated even with force_copy = false.
        stage_file_to_prefix(
            &prefix,
            &src_b,
            "drive_c/windows/syswow64/d3d9.dll",
            StageMode::Copy,
            false,
        )
        .unwrap();
        assert_eq!(fs::read(&dll_target).unwrap(), b"BBBB");
        // Original symlink target was never modified.
        assert_eq!(fs::read(&src_a).unwrap(), b"AAAA");
    }

    #[test]
    fn update_live_target_fps_normalizes_and_rejects_unsupported_plans() {
        let tmp = TempDir::new("live-fps");
        let prefix = tmp.path().join("prefix");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(&prefix).unwrap();
        fs::write(&outside, b"original").unwrap();

        let mut plan = minimal_plan();
        assert_eq!(
            update_live_target_fps(&prefix, &plan, 60)
                .unwrap_err()
                .kind(),
            io::ErrorKind::Unsupported
        );

        plan.live_controls = LiveControlsPlan {
            target_fps_file: Some("controls/fps".to_string()),
            initial_target_fps: Some(60),
            supports_live_fps: true,
        };
        let control = prefix.join("controls/fps");
        fs::create_dir_all(control.parent().unwrap()).unwrap();
        symlink(&outside, &control).unwrap();

        for (request, expected) in [
            (0, 0),
            (1, 15),
            (14, 15),
            (15, 15),
            (45, 45),
            (120, 120),
            (240, 120),
        ] {
            assert_eq!(
                update_live_target_fps(&prefix, &plan, request).unwrap(),
                expected
            );
            assert_eq!(
                fs::read_to_string(&control).unwrap(),
                format!("{expected}\n")
            );
        }
        assert!(!fs::symlink_metadata(&control).unwrap().is_symlink());
        assert_eq!(fs::read(&outside).unwrap(), b"original");
    }
}
