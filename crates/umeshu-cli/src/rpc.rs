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
use umeshu_launch::{LaunchPlan, validate_plan};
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
    /// Inline post-planning overrides.
    pub overrides: Option<LaunchOverrides>,
    /// Serialized post-planning overrides.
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

impl PlanParams {
    /// Generate a shared planner result or load an existing plan, then apply overrides.
    pub fn resolve(self, runtime: &Runtime) -> Result<LaunchPlan> {
        let plan = if let Some(path) = self.plan_file {
            if self.settings.is_some()
                || self.settings_file.is_some()
                || self.facts.is_some()
                || self.facts_file.is_some()
                || self.caps.is_some()
                || self.caps_file.is_some()
            {
                return Err("settings, facts and caps apply only when generating a plan".into());
            }
            read_json(&path)?
        } else {
            let facts = match input(self.facts, self.facts_file)? {
                Some(facts) => facts,
                None => detect_facts(
                    self.game_dir
                        .as_deref()
                        .ok_or("game_dir or facts required")?,
                )?,
            };
            let settings = input(self.settings, self.settings_file)?.unwrap_or_default();
            let caps = input(self.caps, self.caps_file)?.unwrap_or_else(|| runtime.caps());
            umeshu_launch::plan(&facts, &settings, &caps)?
        };
        match input(self.overrides, self.overrides_file)? {
            Some(overrides) => Ok(apply_overrides(plan, &overrides)?),
            None => {
                validate_plan(&plan)?;
                Ok(plan)
            }
        }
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
            "caps" => Ok(serde_json::to_value(self.runtime.caps())?),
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
            "prefix.saves" => Ok(serde_json::to_value(store()?.discover_save_dirs(id()?)?)?),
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
fn error(id: Value, code: &str, message: impl ToString) -> Value {
    json!({"id":id,"error":{"code":code,"message":message.to_string()}})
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
            Err(e) => error(Value::Null, "parse_error", e),
            Ok(value) => {
                let id = value.get("id").cloned().unwrap_or(Value::Null);
                match serde_json::from_value::<Request>(value) {
                    Err(e) => error(id, "invalid_request", e),
                    Ok(r) => match server.dispatch(&r.method, r.params) {
                        Ok(v) => json!({"id":r.id,"ok":v}),
                        Err(e) => {
                            let code = if e.to_string().starts_with("unknown method:") {
                                "method_not_found"
                            } else {
                                "request_error"
                            };
                            error(r.id, code, e)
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
