//! Host-side classification shared by desktop supervision and the Android runtime.
//! Guest observations are evidence. A successful fallback or handled exception
//! must never independently mark the session as failed.

use serde_json::{Value, json};
use std::{error::Error, io};
use umeshu_launch::LaunchError;
use umeshu_profile::ProfileError;

/// Create an event without copying environment values, arguments or absolute paths.
pub fn failure(phase: &str, code: &str, error: &(dyn Error + 'static)) -> Value {
    let mut details = json!({});
    let code = if let Some(e) = error.downcast_ref::<LaunchError>() {
        match e {
            LaunchError::UnsupportedSchemaVersion { component, version } => {
                details = json!({"component":component, "version":version});
                "plan.schema_version"
            }
            LaunchError::InvalidPath { field, reason, .. } => {
                details = json!({"field":field,"reason":reason});
                "plan.invalid_path"
            }
            LaunchError::InvalidDisplaySize { width, height } => {
                details = json!({"width":width,"height":height});
                "plan.invalid_display_size"
            }
            LaunchError::DxmtUnavailable(arch) => {
                details = json!({"backend":"dxmt", "arch":arch});
                "plan.dxmt_unavailable"
            }
            LaunchError::InvalidDllOverrides(_) => "plan.invalid_dll_overrides",
            LaunchError::InvalidEnvEntry { key, reason } => {
                details = json!({"key":key, "reason":reason});
                "plan.invalid_environment"
            }
            LaunchError::InvalidArgument(_) => "plan.invalid_argument",
            LaunchError::InvalidPrefixId(_) => "plan.invalid_prefix",
        }
    } else if let Some(e) = error.downcast_ref::<ProfileError>() {
        match e {
            ProfileError::Io(_) => "profile.io",
            ProfileError::NoExecutableFound => "profile.no_executable",
            ProfileError::InvalidJson(_) => "profile.invalid_json",
            ProfileError::UnsupportedSchemaVersion(_) => "profile.schema_version",
            ProfileError::InvalidProfile(_) => "profile.invalid",
        }
    } else if error.is::<serde_json::Error>() {
        "request.invalid_json"
    } else {
        code
    };
    let mut event =
        json!({"source":"host", "phase":phase, "code":code, "severity":"error", "details":details});
    if let Some(errno) = error
        .downcast_ref::<io::Error>()
        .and_then(io::Error::raw_os_error)
    {
        event["native_code"] = json!({"domain":"errno","value":errno});
    }
    event
}

/// A planning or invocation failure that precedes creation of the Wine session.
pub fn early_failure(phase: &str, code: &str, error: &(dyn Error + 'static)) -> Value {
    summarize(
        Value::Null,
        &json!({"events":[failure(phase, code, error)]}),
    )
}

fn eligible(event: &Value) -> bool {
    event["system_process"] != true
        && event["process_role"] != "system"
        && event["recovered"] != true
}

fn is_nt_failure(event: &Value) -> bool {
    event["exit_code"]
        .as_u64()
        .is_some_and(|code| (0xc000_0000..0xd000_0000).contains(&code))
}

/// Keep IPC messages small even when a noisy process reports repeated failures.
/// Preserve field extensions whenever the record fits, and always retain the
/// primary event. IDs refer to the original session, including across truncation.
const MAX_BYTES: usize = 64 * 1024;
const MAX_EVENTS: usize = 128;

fn bounded(mut snapshot: Value) -> Value {
    let primary = snapshot["primary_id"].as_u64();
    let mut events = snapshot["events"].take();
    let Some(items) = events.as_array_mut() else {
        return snapshot;
    };
    let mut sizes = Vec::with_capacity(items.len());
    for event in items.iter_mut() {
        let mut size = event.to_string().len() + 1;
        if size > 4096 {
            // Configuration errors can include very long user-provided names.
            event.as_object_mut().unwrap().retain(|key, value| {
                matches!(
                    key.as_str(),
                    "id" | "seq"
                        | "source"
                        | "phase"
                        | "code"
                        | "severity"
                        | "native_code"
                        | "evidence"
                        | "guest_pid"
                        | "pid"
                        | "process_role"
                        | "module"
                        | "message"
                ) && value.to_string().len() <= 256
            });
            event["truncated"] = json!(true);
            size = event.to_string().len() + 1;
        }
        sizes.push(size);
    }
    let mut remaining = MAX_BYTES - 1024; // summary metadata, including dropped_count
    let mut count = 0;
    if items.len() > MAX_EVENTS || sizes.iter().sum::<usize>() > remaining {
        let mut indices: Vec<_> = (0..items.len()).rev().collect();
        indices.sort_by_key(|i| {
            let e = &items[*i];
            if e["id"].as_u64() == primary {
                0
            } else if e["severity"] == "fatal" || e["evidence"] == "host" {
                1
            } else if e["severity"] == "error" {
                2
            } else {
                3
            }
        });
        let mut keep = vec![false; items.len()];
        for i in indices {
            if count == MAX_EVENTS {
                break;
            }
            if sizes[i] <= remaining {
                remaining -= sizes[i];
                count += 1;
                keep[i] = true;
            }
        }
        let dropped = items.len() - count;
        let mut flags = keep.into_iter();
        items.retain(|_| flags.next().unwrap_or(false));
        snapshot["dropped_count"] = json!(
            snapshot["dropped_count"]
                .as_u64()
                .unwrap_or_default()
                .saturating_add(dropped as u64)
        );
    }
    snapshot["events"] = events;
    snapshot
}

/// Combine a bounded receiver snapshot with the supervisor's own events.
/// `context` contains stopped, pid, handed_off, exit_code, signal and events.
/// Raw Windows codes and Unix process statuses remain separate.
pub fn summarize(mut wire: Value, context: &Value) -> Value {
    let mut events = wire["events"]
        .as_array_mut()
        .map(std::mem::take)
        .unwrap_or_default();
    let stopped = context["stopped"] == true;
    let host_handoff = context["handed_off"] == true;
    let pid = context["pid"].as_u64().filter(|p| *p != 0);
    let mut last = 0;
    for e in &mut events {
        last = e["seq"].as_u64().unwrap_or(last + 1);
        e["id"] = json!(last);
        e["evidence"] = json!("producer");
        e["process_role"] = json!(if e["system_process"] == true {
            "system"
        } else if pid.is_some() && e["pid"].as_u64() == pid {
            "game"
        } else {
            "unknown"
        });
        if let Some(module) = e["module"].as_str().map(str::to_owned) {
            e["details"]["module"] = json!(module);
            if matches!(
                e["code"].as_str(),
                Some("dll_not_found" | "dll_load_failed")
            ) && let Some(importer) = e["detail"].as_str().map(str::to_owned)
            {
                e["details"]["importer"] = json!(importer);
            }
        }
    }
    let guest_end = events.len();
    // Track creations in receipt order. Never infer a previously seen Wine PID's
    // parent after the corresponding process exits or its Unix PID changes.
    #[derive(Clone, Copy)]
    struct Creation {
        unix: u64,
        parent: u64,
        sequence: u64,
        role: &'static str,
    }
    let mut processes = std::collections::HashMap::<u64, Creation>::new();
    let mut entry_seen = false;
    for e in &mut events {
        let unix = e["pid"].as_u64().unwrap_or_default();
        let guest = e["guest_pid"].as_u64().unwrap_or_default();
        let parent = e["parent_guest_pid"].as_u64().unwrap_or_default();
        let own = pid == Some(unix);
        if guest != 0 && e["code"] == "process_started" {
            entry_seen |= own;
            // Wine's desktop can have visible windows and stay connected after
            // every game exits. It is a child of the initial process on Android.
            let desktop = e["module"].as_str().is_some_and(|name| {
                matches!(
                    name.to_ascii_lowercase().as_str(),
                    "explorer.exe"
                        | "wineboot.exe"
                        | "services.exe"
                        | "winedevice.exe"
                        | "rpcss.exe"
                )
            });
            let role = if e["system_process"] == true || (!own && desktop) {
                "system"
            } else if own {
                "game"
            } else if processes
                .get(&parent)
                .is_some_and(|p| matches!(p.role, "game" | "child"))
            {
                "child"
            } else {
                "unknown"
            };
            processes.insert(
                guest,
                Creation {
                    unix,
                    parent,
                    sequence: e["id"].as_u64().unwrap_or_default(),
                    role,
                },
            );
        }
        let mut matched = processes
            .get(&guest)
            .copied()
            .filter(|p| unix == 0 || p.unix == unix);
        if guest == 0 && unix != 0 {
            matched = processes.values().find(|p| p.unix == unix).copied();
        }
        if let Some(process) = matched {
            if e["system_process"] != true {
                e["process_role"] = json!(process.role);
            }
            if parent == 0 && process.parent > 0 {
                e["parent_guest_pid"] = json!(process.parent);
            }
            e["process_sequence"] = json!(process.sequence);
            if e["code"] == "process_exited" {
                processes.remove(&guest);
            }
        }
    }
    let guest = &events[..guest_end];
    let entry_exit = guest
        .iter()
        .position(|e| e["code"] == "process_exited" && pid.is_some() && e["pid"].as_u64() == pid);
    // Legacy runtimes have no process tree. When the producer is present,
    // require a surviving descendant with its own visible game window or a
    // terminal guest failure. Mere peers and helper exits are insufficient.
    let handoff_sequence = entry_exit.and_then(|end| {
        guest
            .iter()
            .filter(|e| e["process_role"] == "child" && eligible(e))
            .find_map(|e| {
                let seq = e["process_sequence"].as_u64()?;
                let survived = !guest[..end]
                    .iter()
                    .any(|a| a["process_sequence"] == seq && a["code"] == "process_exited");
                (survived
                    && (e["code"] == "window_shown"
                        || e["severity"] == "fatal"
                        || (e["code"] == "process_exited" && is_nt_failure(e))))
                .then_some(seq)
            })
    });
    let handed_off = !stopped && (handoff_sequence.is_some() || (!entry_seen && host_handoff));
    let entry_failed = !stopped
        && (context["signal"].is_number()
            || (!handed_off && context["exit_code"].as_i64().is_some_and(|c| c != 0)));
    let mut extra = context["events"].as_array().cloned().unwrap_or_default();
    if entry_failed {
        let (domain, code) = if context["signal"].is_number() {
            ("signal", "host.process.signal")
        } else {
            ("exit_code", "host.process.exit")
        };
        extra.insert(
            0,
            json!({"source":"host.process","phase":"run","severity":"error",
            "code":code,"native_code":{"domain":domain,"value":context[domain]}}),
        );
    }
    for mut e in extra.into_iter().filter(Value::is_object) {
        last += 1;
        e["id"] = json!(last);
        e["evidence"] = json!("host");
        events.push(e);
    }
    let guest = &events[..guest_end];
    let terminal = guest.iter().enumerate().find(|(index, e)| {
        if stopped || !eligible(e) {
            return false;
        }
        let descendant = e["process_role"] == "child";
        let own = pid.is_some() && e["pid"].as_u64() == pid;
        let related_process =
            own || descendant || (!entry_seen && (entry_failed || handed_off || pid.is_none()));
        related_process
            && (e["severity"] == "fatal"
                || (e["code"] == "process_exited"
                    && descendant
                    && !own
                    && entry_exit.is_some_and(|end| end < *index)
                    && (is_nt_failure(e)
                        || (handoff_sequence.is_some()
                            && e["process_sequence"].as_u64() == handoff_sequence
                            && e["exit_code"].as_u64().is_some_and(|c| c != 0)))))
    });
    let primary_guest = terminal.map(|(index, e)| {
        if e["code"] == "loader_init_failed" {
            // Associate imports only with a terminal loader failure in the same process.
            if let Some(cause) = guest[..index]
                .iter()
                .rev()
                .take_while(|a| {
                    !(e["guest_pid"] == a["guest_pid"] && a["code"] == "process_started")
                })
                .find(|a| {
                    eligible(a)
                        && matches!(
                            a["code"].as_str(),
                            Some("dll_not_found" | "dll_load_failed")
                        )
                        && ((e["guest_pid"].as_u64().is_some_and(|v| v > 0)
                            && e["guest_pid"] == a["guest_pid"])
                            || (e["pid"].as_u64().is_some_and(|v| v > 0) && e["pid"] == a["pid"]))
                })
            {
                return cause;
            }
        }
        e
    });
    let host = &events[guest_end..];
    let primary = primary_guest.or_else(|| {
        host.iter()
            .find(|e| eligible(e) && matches!(e["severity"].as_str(), Some("fatal" | "error")))
    });
    let primary_id = primary.map(|e| &e["id"]);
    let dropped = wire["dropped_count"].as_u64().unwrap_or_default();
    let mut report = json!({"schema_version":1,"coverage":"partial","primary_id":primary_id,
           "dropped_count":dropped,"events":events, "guest_failure":primary_guest.is_some(),
           "handed_off":handed_off, "handoff_process_sequence":handoff_sequence,
           "producer_seen":guest_end>0});
    // Absence means no measurement. A measured silent stream is exactly zero.
    for key in ["audio_samples", "audio_underruns"] {
        if let Some(count) = wire[key].as_u64() {
            report[key] = json!(count);
        }
    }
    bounded(report)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn audio_metrics_are_optional_and_separate_from_failure_events() {
        let none = summarize(json!({}), &json!({}));
        assert!(none.get("audio_samples").is_none());
        let silent = summarize(json!({"audio_samples":0}), &json!({}));
        assert_eq!(silent["audio_samples"], 0);
        assert!(silent.get("audio_underruns").is_none());
        let measured = summarize(
            json!({"audio_samples":9876543210_u64,"audio_underruns":2}),
            &json!({}),
        );
        assert_eq!(measured["audio_samples"], 9876543210_u64);
        assert_eq!(measured["audio_underruns"], 2);
        assert!(measured["primary_id"].is_null());
    }

    #[test]
    fn bounded_snapshot_preserves_primary_and_unknown_extensions() {
        let mut events = vec![
            json!({"seq":1,"pid":5,"code":"loader_init_failed","severity":"fatal",
            "future_fields":{"nested":[{"kept":true}]}}),
        ];
        for seq in 2..=200 {
            events.push(json!({"seq":seq,"code":"warning","severity":"warning","future_note":"a".repeat(1024)}));
        }
        let d = summarize(
            json!({"events":events,"dropped_count":3}),
            &json!({"pid":5}),
        );
        assert!(d.to_string().len() <= MAX_BYTES);
        assert_eq!(d["primary_id"], 1);
        assert_eq!(d["events"][0]["future_fields"]["nested"][0]["kept"], true);
        assert_eq!(d["events"].as_array().unwrap().last().unwrap()["id"], 200);
        assert_eq!(
            d["dropped_count"],
            203 - d["events"].as_array().unwrap().len()
        );
    }

    #[test]
    fn pair_loader_failure_only_with_its_own_dependencies() {
        let wire = json!({"events":[
            {"seq":1,"pid":4,"code":"dll_not_found","guest_pid":8,"severity":"error", "module":"sample.dll","detail":"app.exe"},
            {"seq":2,"pid":5,"code":"dll_not_found","guest_pid":9,"severity":"error"},
            {"seq":3,"pid":4,"code":"loader_init_failed","guest_pid":8,"severity":"fatal"}
        ]});
        let context =
            json!({"pid":4,"exit_code":53,"events":[{"code":"cleanup","severity":"error"}]});
        let d = summarize(wire.clone(), &context);
        assert_eq!(d["primary_id"], 1);
        assert_eq!(d["events"][0]["details"]["module"], "sample.dll");
        assert_eq!(d["events"][0]["details"]["importer"], "app.exe");
        assert_eq!(d["events"][3]["native_code"]["value"], 53);
        assert_eq!(d["events"][4]["code"], "cleanup");
        assert!(summarize(wire, &json!({"stopped":true}))["primary_id"].is_null());
    }

    #[test]
    fn successful_launcher_and_helper_exit_are_not_failures() {
        let mut wire = json!({"events":[
            {"pid":14,"code":"process_started","guest_pid":8},
            {"pid":16,"code":"process_started","guest_pid":9,"parent_guest_pid":8},
            {"pid":14,"code":"process_exited","guest_pid":8,"exit_code":0},
            {"pid":16,"code":"process_exited","guest_pid":9,"exit_code":1}
        ]});
        let context = json!({"pid":14,"exit_code":0});
        assert!(summarize(wire.clone(), &context)["primary_id"].is_null());
        wire["events"][3]["exit_code"] = json!(0xc0000005_u32);
        assert_eq!(summarize(wire, &context)["primary_id"], 4);
    }

    #[test]
    fn desktop_or_helper_cannot_mask_a_failed_entry() {
        let context = json!({"pid":14,"exit_code":1,"handed_off":true});
        let mut wire = json!({"events":[
            {"pid":14,"code":"process_started","guest_pid":8},
            {"pid":16,"code":"process_started","guest_pid":9,"parent_guest_pid":8,"module":"explorer.exe"},
            {"pid":16,"code":"window_shown","guest_pid":9},
            {"pid":17,"code":"process_started","guest_pid":10,"parent_guest_pid":8,"module":"helper.exe"},
            {"pid":14,"code":"process_exited","guest_pid":8,"exit_code":1},
            {"pid":17,"code":"process_exited","guest_pid":10,"exit_code":1},
            {"pid":16,"code":"process_exited","guest_pid":9,"exit_code":0}
        ]});
        let report = summarize(wire.clone(), &context);
        assert_eq!(report["handed_off"], false);
        assert_eq!(report["events"][7]["code"], "host.process.exit");
        assert_eq!(report["primary_id"], 8);
        wire["events"][1]["module"] = json!("game.exe");
        let report = summarize(wire.clone(), &context);
        assert_eq!(report["handed_off"], true);
        assert_eq!(report["handoff_process_sequence"], 2);
        assert!(report["primary_id"].is_null());
        wire["events"][6]["exit_code"] = json!(1);
        let report = summarize(wire, &context);
        assert_eq!(report["primary_id"], 7);
        assert_eq!(report["guest_failure"], true);
    }

    #[test]
    fn child_events_inherit_parent_only_during_the_matching_lifetime() {
        let events = json!({"events":[
            {"pid":14,"code":"process_started","guest_pid":8},
            {"pid":16,"code":"process_started","guest_pid":9,"parent_guest_pid":8},
            {"pid":14,"code":"process_exited","guest_pid":8,"exit_code":0},
            {"pid":16,"code":"unhandled_exception","guest_pid":9,"severity":"fatal"},
            {"pid":16,"code":"process_exited","guest_pid":9},
            {"pid":17,"code":"process_started","guest_pid":9,"parent_guest_pid":99},
            {"pid":17,"code":"error_dialog","guest_pid":9}
        ]});
        let report = summarize(events, &json!({"pid":14,"exit_code":0}));
        assert_eq!(report["primary_id"], 4);
        assert_eq!(report["handoff_process_sequence"], 2);
        assert_eq!(report["events"][3]["process_role"], "child");
        assert_eq!(report["events"][3]["parent_guest_pid"], 8);
        assert_eq!(report["events"][3]["process_sequence"], 2);
        assert_eq!(report["events"][6]["process_role"], "unknown");
        assert_eq!(report["events"][6]["parent_guest_pid"], 99);
    }

    #[test]
    fn follow_launcher_children_and_ignore_recovered_failures() {
        let wire = json!({"events":[
            {"seq":1,"pid":14,"code":"process_started","guest_pid":8},
            {"seq":2,"pid":16,"code":"process_started","guest_pid":9,"parent_guest_pid":8},
            {"seq":3,"pid":16,"code":"unhandled_exception","guest_pid":9,"severity":"fatal"}
        ]});
        assert_eq!(
            summarize(wire, &json!({"pid":14,"handed_off":true}))["primary_id"],
            3
        );
        let wire =
            json!({"events":[{"code":"audio_device_failed","severity":"error","recovered":true}]});
        assert!(summarize(wire, &json!({}))["primary_id"].is_null());
    }
}
