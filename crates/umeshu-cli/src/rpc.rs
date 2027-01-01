//! Line-delimited manager protocol. Every request receives one flushed reply.
use crate::{
    Result,
    overrides::{LaunchOverrides, apply_overrides},
    probe::Runtime,
    runner::{PrefixStore, update_live_fps},
};
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use serde_json::{Value, json};
use std::{
    fs::File,
    io::{BufRead, Write},
    path::{Path, PathBuf},
};
use umeshu_launch::{DisplayCaps, LaunchPlan, Platform, validate_plan};
use umeshu_profile::{GameSettings, detect_facts};

/// Read one typed JSON input file.
pub fn read_json<T: DeserializeOwned>(path: &Path) -> Result<T> {
    let load = || -> Result<T> { Ok(serde_json::from_reader(File::open(path)?)?) };
    load().map_err(|e| format!("{}: {e}", path.display()).into())
}

/// Parameters shared between planning requests and the launch command.
/// RPC clients normally send inline objects; CLI clients can supply JSON files.
#[derive(Default, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct PlanParams {
    /// Imported game directory, used for detection when facts are absent.
    pub game_dir: Option<PathBuf>,
    /// Inline game facts.
    pub facts: Option<umeshu_profile::GameFacts>,
    /// Serialized game facts.
    pub facts_file: Option<PathBuf>,
    /// Inline game settings.
    pub settings: Option<GameSettings>,
    /// Serialized game settings.
    pub settings_file: Option<PathBuf>,
    /// Inline device capabilities.
    pub caps: Option<umeshu_launch::DeviceCaps>,
    /// Serialized device capabilities.
    pub caps_file: Option<PathBuf>,
    /// Optional host display capability overrides applied to resolved caps.
    pub display: Option<DisplayCaps>,
    /// Inline launch overrides.
    pub overrides: Option<LaunchOverrides>,
    /// Serialized launch overrides.
    pub overrides_file: Option<PathBuf>,
    /// Existing plan to validate and optionally override.
    pub plan_file: Option<PathBuf>,
}
fn input<T: DeserializeOwned>(inline: Option<T>, path: Option<PathBuf>) -> Result<Option<T>> {
    match (inline, path) {
        (Some(_), Some(_)) => Err("supply either inline JSON or a file for the same input".into()),
        (None, Some(p)) => Ok(Some(read_json(&p)?)),
        (v, None) => Ok(v),
    }
}

fn apply_display_caps(target: &mut DisplayCaps, display: DisplayCaps) -> Result<()> {
    if (display.width_px == 0) != (display.height_px == 0) {
        return Err("display requires both width_px and height_px".into());
    }
    if display.width_px > 0 {
        target.width_px = display.width_px;
        target.height_px = display.height_px;
    }
    if display.refresh_mhz > 0 {
        target.refresh_mhz = display.refresh_mhz;
    }
    if display.density_dpi > 0 {
        target.density_dpi = display.density_dpi;
    }
    Ok(())
}

impl PlanParams {
    /// Merge settings before planning, or patch an existing serialized plan.
    pub fn resolve(self, runtime: &Runtime) -> Result<LaunchPlan> {
        let overrides = input(self.overrides, self.overrides_file)?;
        if let Some(path) = self.plan_file {
            if self.settings.is_some()
                || self.settings_file.is_some()
                || self.facts.is_some()
                || self.facts_file.is_some()
                || self.caps.is_some()
                || self.caps_file.is_some()
                || self.display.is_some()
            {
                return Err(
                    "settings, facts, caps and display apply only when generating a plan".into(),
                );
            }
            let mut plan = read_json(&path)?;
            if let Some(overrides) = overrides {
                plan = apply_overrides(plan, &overrides)?;
            } else {
                validate_plan(&plan)?;
            }
            // Saved plans carry no platform field. Use the selected Wine bundle.
            runtime.apply_macos_guest_env(&mut plan.env);
            return Ok(plan);
        }
        let facts = match input(self.facts, self.facts_file)? {
            Some(facts) => facts,
            None => detect_facts(
                self.game_dir
                    .as_deref()
                    .ok_or("game_dir or facts required")?,
            )?,
        };
        let settings = input(self.settings, self.settings_file)?.unwrap_or_default();
        let mut caps = input(self.caps, self.caps_file)?.unwrap_or_else(|| runtime.caps());
        if let Some(display) = self.display {
            apply_display_caps(&mut caps.display, display)?;
        }
        let mut plan =
            umeshu_launch::plan_with_overrides(&facts, &settings, overrides.as_ref(), &caps)?;
        if caps.platform == Platform::Macos {
            runtime.apply_macos_guest_env(&mut plan.env);
        }
        Ok(plan)
    }
}

/// Persistent server configuration. A request may specify its own prefix root.
pub struct Server {
    /// Discovered Wine installation and optional runtime assets.
    pub runtime: Runtime,
    /// Default store for prefix methods.
    pub prefix_root: Option<PathBuf>,
}

fn required<'a>(params: &'a Value, key: &str) -> Result<&'a str> {
    params
        .get(key)
        .and_then(Value::as_str)
        .ok_or_else(|| format!("missing string parameter: {key}").into())
}
fn request_plan(params: &Value) -> Result<LaunchPlan> {
    let plan = input(
        params
            .get("plan")
            .cloned()
            .map(serde_json::from_value)
            .transpose()?,
        params
            .get("plan_file")
            .map(|v| serde_json::from_value(v.clone()))
            .transpose()?,
    )?
    .ok_or("plan or plan_file required")?;
    validate_plan(&plan)?;
    Ok(plan)
}
impl Server {
    /// Execute a single manager method and return its JSON result.
    pub fn dispatch(&self, method: &str, p: Value) -> Result<Value> {
        if !p.is_object() {
            return Err("params must be an object".into());
        }
        let store = || -> Result<PrefixStore> {
            let root = p
                .get("prefix_root")
                .and_then(Value::as_str)
                .map(Path::new)
                .or(self.prefix_root.as_deref())
                .ok_or("prefix_root required")?;
            Ok(PrefixStore::new(root)?)
        };
        let id = || {
            p.get("prefix_id")
                .and_then(Value::as_str)
                .map(Ok)
                .unwrap_or_else(|| required(&p, "id"))
        };
        match method {
            "info" => Ok(serde_json::to_value(self.runtime.info())?),
            "caps" => {
                let mut caps = self.runtime.caps();
                if let Some(display) = p.get("display").cloned() {
                    apply_display_caps(&mut caps.display, serde_json::from_value(display)?)?;
                }
                Ok(serde_json::to_value(caps)?)
            }
            "schema" => Ok(serde_json::to_value(umeshu_launch::settings_schema())?),
            "detect" => Ok(serde_json::to_value(detect_facts(Path::new(required(
                &p, "game_dir",
            )?))?)?),
            "plan" => Ok(serde_json::to_value(
                serde_json::from_value::<PlanParams>(p)?.resolve(&self.runtime)?,
            )?),
            "validate" => {
                request_plan(&p)?;
                Ok(json!({"valid":true}))
            }
            "prefix.list" => Ok(serde_json::to_value(store()?.list_prefixes()?)?),
            "prefix.info" => Ok(serde_json::to_value(store()?.get_prefix(id()?)?)?),
            "prefix.delete" => {
                store()?.delete_prefix(id()?)?;
                Ok(json!({"deleted":true}))
            }
            "prefix.reset" => Ok(serde_json::to_value(store()?.reset_prefix(id()?)?)?),
            "prefix.saves" => {
                let store = store()?;
                let saves = if p.get("game_dir").is_some() {
                    umeshu_host::prefix_store::discover_save_dirs_with_game_dir(
                        &store.prefix_dir(id()?)?,
                        Path::new(required(&p, "game_dir")?),
                    )?
                } else {
                    store.discover_save_dirs(id()?)?
                };
                Ok(serde_json::to_value(saves)?)
            }
            "live.set_fps" => {
                let plan = request_plan(&p)?;
                let fps = serde_json::from_value(p.get("fps").cloned().ok_or("fps required")?)?;
                let value = update_live_fps(&store()?.prefix_dir(&plan.prefix_id)?, &plan, fps)?;
                Ok(json!({"fps":value}))
            }
            _ => Err(format!("unknown method: {method}").into()),
        }
    }
}

#[derive(Deserialize)]
struct Request {
    id: Value,
    method: String,
    #[serde(default = "empty")]
    params: Value,
}
fn empty() -> Value {
    json!({})
}
/// Keep legacy manager error categories alongside structured details.
pub fn error_details(code: &str, e: &(dyn std::error::Error + 'static)) -> Value {
    let diagnostics = e
        .downcast_ref::<crate::runner::SessionFailure>()
        .map(|s| s.diagnostics.clone())
        .unwrap_or_else(|| umeshu_host::diagnostics::early_failure("request", code, e));
    json!({"code":code,"message":e.to_string(),"diagnostics":diagnostics})
}
fn error(id: Value, code: &str, message: &(dyn std::error::Error + 'static)) -> Value {
    json!({"id":id,"error":error_details(code,message)})
}

/// Serialize one complete JSON line and flush for interactive manager clients.
pub fn send_json(mut out: impl Write, value: &impl Serialize) -> Result<()> {
    serde_json::to_writer(&mut out, value)?;
    out.write_all(b"\n")?;
    Ok(out.flush()?)
}

/// Serve until input EOF. Invalid requests receive errors and leave the server running.
pub fn serve(server: &Server, mut reader: impl BufRead, mut out: impl Write) -> Result<()> {
    let mut line = Vec::new();
    while reader.read_until(b'\n', &mut line)? != 0 {
        let reply = match serde_json::from_slice::<Value>(&line) {
            Err(e) => error(Value::Null, "parse_error", &e),
            Ok(value) => {
                let id = value.get("id").cloned().unwrap_or(Value::Null);
                match serde_json::from_value::<Request>(value) {
                    Err(e) => error(id, "invalid_request", &e),
                    Ok(r) => match server.dispatch(&r.method, r.params) {
                        Ok(v) => json!({"id":r.id,"ok":v}),
                        Err(e) => {
                            let code = if e.to_string().starts_with("unknown method:") {
                                "method_not_found"
                            } else {
                                "request_error"
                            };
                            error(r.id, code, e.as_ref())
                        }
                    },
                }
            }
        };
        send_json(&mut out, &reply)?;
        line.clear();
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn resolve_merges_before_planning_and_preserves_plan_file_support() {
        let runtime = Runtime::discover(None, None, None);
        let params: PlanParams = serde_json::from_value(json!({
            "facts": {
                "primary_executable": "game.exe", "arch": "x86", "engine": "unity_mono",
                "detected_locale": "utf8", "recommended_graphics": "dxvk_vulkan"
            },
            "caps": {},
            "settings": {
                "windows_version": "win7",
                "dxvk_conf_overrides": {"dxgi.maxFrameRate": "30"}
            },
            "overrides": {"frame_rate_cap": 45, "extra_args": ["-force-d3d11"]}
        }))
        .unwrap();
        let plan = params.resolve(&runtime).unwrap();
        assert_eq!(plan.args, ["-force-d3d11"]);
        let conf = plan
            .write_files
            .iter()
            .find(|file| file.target_in_prefix == "dxvk.conf")
            .unwrap();
        assert!(conf.contents.contains("d3d9.maxFrameRate = 45\n"));
        assert!(conf.contents.contains("dxgi.maxFrameRate = 30\n"));

        let path =
            std::env::temp_dir().join(format!("umeshu-rpc-plan-{}.json", std::process::id()));
        let file = File::create_new(&path).unwrap();
        serde_json::to_writer(file, &plan).unwrap();
        let loaded = PlanParams {
            plan_file: Some(path.clone()),
            overrides: Some(LaunchOverrides {
                windows_version: Some("auto".into()),
                frame_rate_cap: Some(0),
                ..Default::default()
            }),
            ..Default::default()
        }
        .resolve(&runtime);
        std::fs::remove_file(path).unwrap();
        let loaded = loaded.unwrap();
        assert_ne!(loaded.font_stamp_key, plan.font_stamp_key);
        assert!(
            crate::registry::render(&loaded.registry)
                .unwrap()
                .contains("\"Version\"=-\r\n")
        );
        let conf = loaded
            .write_files
            .iter()
            .find(|file| file.target_in_prefix == "dxvk.conf")
            .unwrap();
        assert_eq!(conf.contents.matches("maxFrameRate = 0\n").count(), 2);
    }

    #[test]
    fn resolve_applies_display_caps_and_honors_virtual_desktop() {
        let runtime = Runtime::discover(None, None, None);
        let base_facts = json!({
            "primary_executable": "game.exe", "arch": "x86", "engine": "generic_windows",
            "detected_locale": "utf8", "recommended_graphics": "gdi_dirty_surface"
        });
        let auto: PlanParams = serde_json::from_value(json!({
            "facts": base_facts,
            "caps": {},
            "display": {"width_px": 3024, "height_px": 1964, "refresh_mhz": 120000, "density_dpi": 144}
        }))
        .unwrap();
        let plan = auto.resolve(&runtime).unwrap();
        assert_eq!(plan.display.virtual_width, 3024);
        assert_eq!(plan.display.virtual_height, 1964);
        assert_eq!(plan.display.max_refresh_mhz, 120_000);

        let fixed: PlanParams = serde_json::from_value(json!({
            "facts": base_facts,
            "caps": {},
            "settings": {"virtual_desktop": {"width": 1280, "height": 720}},
            "display": {"width_px": 3024, "height_px": 1964, "refresh_mhz": 120000}
        }))
        .unwrap();
        let fixed_plan = fixed.resolve(&runtime).unwrap();
        assert_eq!(fixed_plan.display.virtual_width, 1280);
        assert_eq!(fixed_plan.display.virtual_height, 720);
        assert_eq!(fixed_plan.display.max_refresh_mhz, 120_000);

        let partial: PlanParams = serde_json::from_value(json!({
            "facts": base_facts,
            "caps": {},
            "display": {"width_px": 3024, "height_px": 0}
        }))
        .unwrap();
        assert!(partial.resolve(&runtime).is_err());
    }
}
