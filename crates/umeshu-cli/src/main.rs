//! Command-line entry point for the Umeshu desktop backend.
use serde_json::{Map, Value, json};
use std::{
    env,
    io::{self, BufRead, IsTerminal},
    path::PathBuf,
    process::ExitCode,
    sync::mpsc,
    thread,
};
use umeshu_cli::{
    Result,
    probe::Runtime,
    rpc::{self, PlanParams, Server, send_json},
    runner::{Executor, launch_with_diagnostics, prepare_prefix},
};

const HELP: &str = "umeshu-backend — Umeshu desktop Wine plugin

Usage:
  umeshu-backend info|caps [tool options]
  umeshu-backend schema
  umeshu-backend detect <game_dir>
  umeshu-backend plan --game-dir DIR [planning options] [--runtime-dir DIR]
  umeshu-backend validate --plan-file FILE
  umeshu-backend prepare --game-dir DIR --prefix-root DIR --plan-file FILE [--disc-image ISO] [tool options] [--dry-run]
  umeshu-backend launch --game-dir DIR --prefix-root DIR [--plan-file FILE | planning options]
                        [--overrides-file FILE] [--disc-image ISO] [tool options] [--log-dir DIR] [--skip-prepare] [--dry-run] [--diagnostic-events]
  umeshu-backend prefix list --prefix-root DIR
  umeshu-backend prefix info|saves|reset|delete --prefix-root DIR --id ID
  umeshu-backend serve [--prefix-root DIR] [tool options]

Tool options: --wine FILE --wineserver FILE --runtime-dir DIR
Planning options: --facts-file FILE --settings-file FILE | --settings-json JSON
                  --caps-file FILE --overrides-file FILE
Display options:  --display-width PX --display-height PX
                  --display-refresh-mhz MHZ --display-density-dpi DPI
Dry runs print the resolved launch without executing Wine or creating files.
Launch emits JSON events and accepts set_fps and stop commands on piped stdin.
Serve accepts one JSON request per line, for example:
  {\"id\":1,\"method\":\"detect\",\"params\":{\"game_dir\":\"/games/novel\"}}
Methods: info, caps, schema, detect, plan, validate, prefix.list, prefix.info,
         prefix.saves, prefix.reset, prefix.delete, live.set_fps.
Plan accepts game_dir, facts, settings, caps and overrides. Validate and live.set_fps
accept plan or plan_file. Live updates also require fps. Prefix methods accept id.
Set prefix_root on the request or supply --prefix-root when starting the server.
Errors are JSON on stderr (--json-errors is also accepted).";

struct Args {
    method: String,
    params: Map<String, Value>,
}
impl Args {
    fn parse(mut words: impl Iterator<Item = String>) -> std::result::Result<Self, String> {
        let mut method = words.next().ok_or("expected a command (see --help)")?;
        if method == "prefix" {
            method = format!(
                "prefix.{}",
                words.next().ok_or("expected prefix subcommand")?
            );
        }
        let tools = ["wine", "wineserver", "runtime-dir"];
        let display = [
            "display-width",
            "display-height",
            "display-refresh-mhz",
            "display-density-dpi",
        ];
        let planning = [
            "game-dir",
            "facts-file",
            "caps-file",
            "settings-file",
            "settings-json",
            "overrides-file",
        ];
        let mut allowed = Vec::new();
        let required: &[&str] = match method.as_str() {
            "info" => {
                allowed.extend(tools);
                &[]
            }
            "caps" => {
                allowed.extend(tools);
                allowed.extend(display);
                &[]
            }
            "serve" => {
                allowed.extend(tools);
                allowed.push("prefix-root");
                &[]
            }
            "detect" | "schema" => &[],
            "plan" => {
                allowed.extend(planning);
                allowed.extend(display);
                allowed.push("runtime-dir");
                &["game-dir"]
            }
            "validate" => &["plan-file"],
            "prepare" => {
                allowed.extend(tools);
                allowed.extend(["dry-run", "disc-image"]);
                &["game-dir", "prefix-root", "plan-file"]
            }
            "launch" => {
                allowed.extend(tools);
                allowed.extend(planning);
                allowed.extend(display);
                allowed.extend([
                    "plan-file",
                    "log-dir",
                    "disc-image",
                    "dry-run",
                    "skip-prepare",
                    "diagnostic-events",
                ]);
                &["game-dir", "prefix-root"]
            }
            "prefix.list" => &["prefix-root"],
            "prefix.info" | "prefix.saves" | "prefix.delete" | "prefix.reset" => {
                &["prefix-root", "id"]
            }
            _ => return Err(format!("unknown command: {method} (see --help)")),
        };
        allowed.extend_from_slice(required);
        let mut params = Map::new();
        while let Some(word) = words.next() {
            if word == "--json-errors" {
                continue;
            }
            if method == "detect" && !word.starts_with("--") && !params.contains_key("game_dir") {
                params.insert("game_dir".into(), Value::String(word));
                continue;
            }
            let flag = word
                .strip_prefix("--")
                .filter(|s| allowed.contains(s))
                .ok_or_else(|| format!("unexpected argument to {method}: {word}"))?;
            let value = if matches!(flag, "dry-run" | "skip-prepare" | "diagnostic-events") {
                Value::Bool(true)
            } else {
                Value::String(
                    words
                        .next()
                        .filter(|v| !v.starts_with("--"))
                        .ok_or_else(|| format!("expected a value for {word}"))?,
                )
            };
            if params.insert(flag.replace('-', "_"), value).is_some() {
                return Err(format!("duplicate option {word}"));
            }
        }
        for &key in required {
            if !params.contains_key(&key.replace('-', "_")) {
                return Err(format!("missing --{key}"));
            }
        }
        if method == "detect" && !params.contains_key("game_dir") {
            return Err("detect requires a game directory".into());
        }
        if params.contains_key("settings_file") && params.contains_key("settings_json") {
            return Err("settings file and inline settings are mutually exclusive".into());
        }
        if params.contains_key("plan_file")
            && [
                "settings_file",
                "settings_json",
                "facts_file",
                "caps_file",
                "display_width",
                "display_height",
                "display_refresh_mhz",
                "display_density_dpi",
            ]
            .iter()
            .any(|k| params.contains_key(*k))
        {
            return Err("planning options cannot be combined with --plan-file".into());
        }
        fn parse_pos_u32(
            params: &mut Map<String, Value>,
            key: &str,
            flag: &str,
        ) -> std::result::Result<Option<u32>, String> {
            let Some(raw) = params.remove(key) else {
                return Ok(None);
            };
            let text = raw
                .as_str()
                .ok_or_else(|| format!("invalid value for {flag}"))?;
            let value = text
                .parse::<u32>()
                .ok()
                .filter(|&v| v > 0)
                .ok_or_else(|| format!("{flag} must be a positive integer"))?;
            Ok(Some(value))
        }
        let display_w = parse_pos_u32(&mut params, "display_width", "--display-width")?;
        let display_h = parse_pos_u32(&mut params, "display_height", "--display-height")?;
        if display_w.is_some() != display_h.is_some() {
            return Err("--display-width and --display-height must be provided together".into());
        }
        let display_mhz = parse_pos_u32(
            &mut params,
            "display_refresh_mhz",
            "--display-refresh-mhz",
        )?;
        let display_dpi = parse_pos_u32(
            &mut params,
            "display_density_dpi",
            "--display-density-dpi",
        )?;
        if display_w.is_some() || display_mhz.is_some() || display_dpi.is_some() {
            params.insert(
                "display".into(),
                json!({
                    "width_px": display_w.unwrap_or(0),
                    "height_px": display_h.unwrap_or(0),
                    "refresh_mhz": display_mhz.unwrap_or(0),
                    "density_dpi": display_dpi.unwrap_or(0),
                }),
            );
        }
        Ok(Self { method, params })
    }
    fn path(&mut self, key: &str) -> Option<PathBuf> {
        self.params
            .remove(key)
            .and_then(|v| v.as_str().map(PathBuf::from))
    }
    fn run(mut self) -> Result<()> {
        let runtime = Runtime::discover(
            self.path("wine").as_deref(),
            self.path("wineserver").as_deref(),
            self.path("runtime_dir").as_deref(),
        );
        let server = Server {
            runtime,
            prefix_root: self.path("prefix_root"),
        };
        if let Some(Value::String(s)) = self.params.remove("settings_json") {
            self.params
                .insert("settings".into(), serde_json::from_str(&s)?);
        }
        match self.method.as_str() {
            "serve" => rpc::serve(&server, io::stdin().lock(), io::stdout().lock()),
            "prepare" | "launch" => {
                let log = self.path("log_dir");
                let disc = self.params.remove("disc_image");
                let dry = self.params.remove("dry_run").is_some();
                let skip = self.params.remove("skip_prepare").is_some();
                let live = self.params.remove("diagnostic_events").is_some();
                let params: PlanParams = serde_json::from_value(Value::Object(self.params))?;
                let game = params.game_dir.clone().ok_or("game directory required")?;
                let exec = Executor {
                    game_dir: &game,
                    prefix_root: server
                        .prefix_root
                        .as_deref()
                        .ok_or("prefix root required")?,
                    runtime: &server.runtime,
                    log_dir: log.as_deref(),
                };
                let mut plan = params.resolve(&server.runtime)?;
                if let Some(Value::String(path)) = disc {
                    plan.disc_image = Some(path);
                }
                if self.method == "prepare" {
                    let report = prepare_prefix(&exec, &plan, dry)?;
                    return send_json(io::stdout().lock(), &report);
                }
                let controls = (!dry && !io::stdin().is_terminal()).then(|| {
                    let (tx, rx) = mpsc::sync_channel(16);
                    thread::spawn(move || {
                        for line in io::stdin().lock().lines().map_while(|r| r.ok()) {
                            if tx.send(line).is_err() {
                                break;
                            }
                        }
                    });
                    rx
                });
                launch_with_diagnostics(&exec, &plan, dry, skip, controls.as_ref(), live, |event| {
                    send_json(io::stdout().lock(), &event)
                })
            }
            _ => send_json(
                io::stdout().lock(),
                &server.dispatch(&self.method, Value::Object(self.params))?,
            ),
        }
    }
}

fn main() -> ExitCode {
    let words: Vec<_> = env::args().skip(1).collect();
    if words.iter().any(|v| v == "--help" || v == "-h") {
        println!("{HELP}");
        return ExitCode::SUCCESS;
    }
    let result = Args::parse(words.into_iter().filter(|w| w != "--json-errors"))
        .map_err(|e| (2, "usage_error", Box::<dyn std::error::Error>::from(e)))
        .and_then(|args| args.run().map_err(|e| (1, "runtime_error", e)));
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err((code, kind, message)) => {
            let _ = send_json(
                io::stderr().lock(),
                &json!({"error":rpc::error_details(kind,message.as_ref())}),
            );
            ExitCode::from(code)
        }
    }
}
