package umeshu_test

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"testing"
	"time"

	"github.com/Saramanda9988/umeshu/bindings/mygo/umeshu"
)

// fakeNativeError mirrors github.com/egoist/mygo's *mygo.NativeError struct shape.
type fakeNativeError struct {
	Code    string
	Message string
}

func (e *fakeNativeError) Error() string {
	return e.Code + ": " + e.Message
}

type fakeNativeBridge struct {
	mu        sync.Mutex
	available bool
	calls     []string
	lastArgs  map[string]any
	err       error
	launchCh  chan struct{}
	listeners map[string][]func([]byte)
}

func (f *fakeNativeBridge) Available() bool { return f.available }

func (f *fakeNativeBridge) Call(ctx context.Context, method string, args, reply any) error {
	f.mu.Lock()
	f.calls = append(f.calls, method)
	if args != nil {
		b, _ := json.Marshal(args)
		var m map[string]any
		_ = json.Unmarshal(b, &m)
		f.lastArgs = m
	} else {
		f.lastArgs = nil
	}
	err := f.err
	launchCh := f.launchCh
	f.mu.Unlock()

	if err != nil {
		return err
	}

	var payload any
	switch method {
	case "isSupported":
		payload = map[string]any{"supported": true}
	case "backendInfo":
		payload = map[string]any{
			"backend_id": "umeshu",
			"readiness": map[string]any{
				"ready_for_x86":   true,
				"ready_for_x64":   false,
				"missing_for_x86": []string{},
				"missing_for_x64": []string{"fex-arm64ec"},
				"components": []map[string]any{{
					"kind":      "fex-wow64",
					"installed": true,
					"version":   "1.2",
					"path":      "/runtime/fex",
				}},
			},
		}
	case "deviceCaps":
		payload = map[string]any{"api_level": 33}
	case "settingsSchema":
		payload = map[string]any{"schema_version": 1}
	case "detect":
		payload = map[string]any{
			"schema_version":       1,
			"arch":                 "x86",
			"engine":               "kirikiri",
			"primary_executable":   "game.exe",
			"detected_locale":      "cp932",
			"recommended_graphics": "gdi_dirty_surface",
			"missing_runtime_dlls": []string{"mfc42u.dll", "mscoree.dll"},
		}
	case "plan":
		payload = map[string]any{"prefix_id": "vn"}
	case "validatePlan", "removeComponent", "deletePrefix", "resetPrefix", "updateLiveSettings", "stop":
		return nil
	case "installComponentFile", "installComponentZip":
		payload = map[string]any{"kind": "fex-wow64", "installed": true, "version": "1.2"}
	case "listPrefixes":
		payload = map[string]any{
			"prefixes": []map[string]any{{
				"prefix_id":        "vn",
				"dir":              "/prefixes/vn",
				"size_bytes":       4294967300,
				"last_modified_ms": 1723456789012,
				"initialized":      true,
				"save_dirs":        []string{"/saves"},
			}},
		}
	case "launch":
		if launchCh != nil {
			select {
			case <-launchCh:
			case <-ctx.Done():
				return ctx.Err()
			}
		}
		payload = map[string]any{
			"session_id": "s1",
			"title":      "Sample",
			"exit_code":  0,
			"abnormal":   false,
			"summary":    "Exited normally",
		}
	default:
		return &fakeNativeError{Code: "NoMethod", Message: method}
	}

	if reply != nil && payload != nil {
		b, err := json.Marshal(payload)
		if err != nil {
			return err
		}
		return json.Unmarshal(b, reply)
	}
	return nil
}

func (f *fakeNativeBridge) On(name string, fn func(data []byte)) func() {
	f.mu.Lock()
	if f.listeners == nil {
		f.listeners = map[string][]func([]byte){}
	}
	idx := len(f.listeners[name])
	f.listeners[name] = append(f.listeners[name], fn)
	f.mu.Unlock()
	return func() {
		f.mu.Lock()
		if idx < len(f.listeners[name]) {
			f.listeners[name][idx] = nil
		}
		f.mu.Unlock()
	}
}

func (f *fakeNativeBridge) emit(name string, payload any) {
	b, _ := json.Marshal(payload)
	f.mu.Lock()
	list := append(([]func([]byte))(nil), f.listeners[name]...)
	f.mu.Unlock()
	for _, fn := range list {
		if fn != nil {
			fn(b)
		}
	}
}

func writeFakeDesktopBackend(t *testing.T) string {
	t.Helper()
	if runtime.GOOS == "windows" {
		t.Skip("fake shell backend requires unix")
	}
	script := `#!/usr/bin/env python3
import json, sys

args = sys.argv[1:]
if not args:
    sys.exit(2)
cmd = args[0]

if cmd == "serve":
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        req = json.loads(line)
        rid = req.get("id")
        method = req.get("method")
        params = req.get("params", {})
        if method == "info":
            reply = {"id": rid, "ok": {
                "backend_id": "umeshu",
                "display_name": "Umeshu",
                "version": "0.1.0",
                "protocol_version": 1,
                "platform": "macos",
                "host_arch": "aarch64",
                "ready": True,
                "missing_components": [],
                "supported_guest_archs": ["x86", "x64"],
            }}
        elif method == "caps":
            reply = {"id": rid, "ok": {"page_size": 16384}}
        elif method == "schema":
            reply = {"id": rid, "ok": {"schema_version": 1}}
        elif method == "detect":
            reply = {"id": rid, "ok": {
                "schema_version": 1,
                "arch": "x86",
                "engine": "kirikiri",
                "primary_executable": "game.exe",
                "detected_locale": "cp932",
                "recommended_graphics": "gdi_dirty_surface",
            }}
        elif method == "plan":
            reply = {"id": rid, "ok": {"prefix_id": "vn", "executable": "game.exe"}}
        elif method == "validate":
            reply = {"id": rid, "ok": {"valid": True}}
        elif method == "prefix.list":
            reply = {"id": rid, "ok": [{
                "prefix_id": "vn",
                "dir": "/prefixes/vn",
                "size_bytes": 1024,
                "last_modified_ms": 1723456789012,
                "initialized": True,
                "save_dirs": ["/prefixes/vn/saves"],
            }]}
        elif method == "prefix.info":
            reply = {"id": rid, "ok": {
                "prefix_id": params.get("id"),
                "dir": "/prefixes/" + params.get("id", ""),
                "size_bytes": 1024,
                "last_modified_ms": 1723456789012,
                "initialized": True,
                "save_dirs": ["/prefixes/vn/saves"],
            }}
        elif method == "prefix.saves":
            reply = {"id": rid, "ok": ["/prefixes/vn/saves"]}
        elif method == "prefix.delete":
            reply = {"id": rid, "ok": {"deleted": True}}
        elif method == "prefix.reset":
            reply = {"id": rid, "ok": {"prefix_id": params.get("id")}}
        elif method == "live.set_fps":
            reply = {"id": rid, "ok": {"fps": params.get("fps")}}
        else:
            reply = {"id": rid, "error": {"code": "method_not_found", "message": "unknown method: " + str(method)}}
        print(json.dumps(reply), flush=True)
    sys.exit(0)

if cmd == "prepare":
    print(json.dumps({"prefix_dir": "/prefixes/vn", "command": ["wine", "game.exe"]}), flush=True)
    sys.exit(0)

if cmd == "launch":
    print(json.dumps({"event": "preparing", "prefix_dir": "/prefixes/vn", "log_dir": "/logs/s1"}), flush=True)
    print(json.dumps({"event": "launched", "pid": 4321}), flush=True)
    stopped = False
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        msg = json.loads(line)
        if msg.get("cmd") == "set_fps":
            print(json.dumps({"event": "fps_updated", "fps": msg.get("fps")}), flush=True)
        elif msg.get("cmd") == "stop":
            stopped = True
            break
    print(json.dumps({
        "event": "exited",
        "exit_code": 0,
        "signal": None,
        "stopped": stopped,
        "abnormal": False,
        "report": "/logs/s1/session-report.json",
    }), flush=True)
    sys.exit(0)

print(json.dumps({"error": {"code": "usage_error", "message": "unknown command"}}), file=sys.stderr, flush=True)
sys.exit(2)
`
	dir := t.TempDir()
	bin := filepath.Join(dir, "umeshu-backend")
	if err := os.WriteFile(bin, []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	return bin
}

func TestGameSettingsAndScalingModes(t *testing.T) {
	empty, err := json.Marshal(umeshu.GameSettings{})
	if err != nil || string(empty) != "{}" {
		t.Fatalf("empty settings: %s, %v", empty, err)
	}
	for id, mode := range []umeshu.ScalingMode{
		umeshu.ScalingFit, umeshu.ScalingInteger, umeshu.ScalingStretch, umeshu.ScalingFill,
	} {
		if raw, ok := mode.NativeID(); !ok || raw != uint32(id) {
			t.Fatalf("NativeID(%q) = %d, %v", mode, raw, ok)
		}
	}
	if _, ok := umeshu.ScalingMode("unknown").NativeID(); ok {
		t.Fatal("accepted unknown scaling mode")
	}
}

func TestDesktopClientAndService(t *testing.T) {
	bin := writeFakeDesktopBackend(t)
	client := umeshu.New(umeshu.Options{
		BackendPath: bin,
		PrefixRoot:  "/prefixes",
	})
	defer client.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	ok, err := client.IsSupported(ctx)
	if want := runtime.GOOS == "darwin"; err != nil || ok != want {
		t.Fatalf("IsSupported() = (%v, %v), want (%v, nil)", ok, err, want)
	}

	info, err := client.BackendInfo(ctx)
	if err != nil {
		t.Fatalf("BackendInfo: %v", err)
	}
	if !info.ReadyForArch("x86") || info.BackendID != "umeshu" {
		t.Fatalf("unexpected BackendInfo: %+v", info)
	}

	facts, err := client.Detect(ctx, "/games/vn")
	if err != nil {
		t.Fatalf("Detect: %v", err)
	}
	if facts.Arch != "x86" || facts.Engine != "kirikiri" {
		t.Fatalf("unexpected facts: %+v", facts)
	}
	if facts.MissingRuntimeDLLs == nil || len(facts.MissingRuntimeDLLs) != 0 {
		t.Fatalf("expected empty missing runtime list, got %#v", facts.MissingRuntimeDLLs)
	}

	plan, err := client.Plan(ctx, umeshu.PlanRequest{FactsJSON: facts.Raw})
	if err != nil {
		t.Fatalf("Plan: %v", err)
	}
	if err := client.ValidatePlan(ctx, plan); err != nil {
		t.Fatalf("ValidatePlan: %v", err)
	}

	prep, err := client.Prepare(ctx, umeshu.PrepareRequest{
		GameDir:  "/games/vn",
		PlanJSON: plan,
		DryRun:   true,
	})
	if err != nil || len(prep) == 0 {
		t.Fatalf("Prepare: (%s, %v)", string(prep), err)
	}

	prefixes, err := client.ListPrefixes(ctx, "")
	if err != nil || len(prefixes) != 1 || prefixes[0].PrefixID != "vn" {
		t.Fatalf("ListPrefixes: (%+v, %v)", prefixes, err)
	}
	saves, err := client.DiscoverSaveDirs(ctx, "vn", "")
	if err != nil || len(saves) != 1 {
		t.Fatalf("DiscoverSaveDirs: (%v, %v)", saves, err)
	}
	fps, err := client.SetLiveFPS(ctx, plan, 45, "")
	if err != nil || fps != 45 {
		t.Fatalf("SetLiveFPS: (%d, %v)", fps, err)
	}

	// Component install is Android-only.
	if _, err := client.InstallComponentFile(ctx, umeshu.ComponentFEXWoW64, "/fex.dll", umeshu.InstallComponentOptions{}); !errors.Is(err, umeshu.ErrUnsupported) {
		t.Fatalf("expected ErrUnsupported, got %v", err)
	}

	// Launch session, observe events, send live FPS and stop.
	var globalEvents []umeshu.SessionEvent
	var evMu sync.Mutex
	unsub := client.OnEvent(func(ev umeshu.SessionEvent) {
		evMu.Lock()
		globalEvents = append(globalEvents, ev)
		evMu.Unlock()
	})
	defer unsub()

	sess, err := client.Launch(ctx, umeshu.LaunchRequest{
		Title:     "Sample VN",
		GameDir:   "/games/vn",
		SessionID: "desk-1",
		PlanJSON:  plan,
	})
	if err != nil {
		t.Fatalf("Launch: %v", err)
	}

	var gotFPS int
	for ev := range sess.Events() {
		switch ev.Type {
		case "lifecycle":
			if ev.State == umeshu.StateRunning {
				if err := sess.SetFPS(ctx, 45); err != nil {
					t.Fatalf("SetFPS: %v", err)
				}
			}
		case "fps_updated":
			if ev.FPS != nil {
				gotFPS = *ev.FPS
			}
			if err := client.Stop(ctx, sess.ID); err != nil {
				t.Fatalf("Stop: %v", err)
			}
		}
	}

	res, err := sess.Wait(ctx)
	if err != nil {
		t.Fatalf("Wait: %v", err)
	}
	if gotFPS != 45 || !res.Stopped || res.Abnormal || res.LogDir != "/logs/s1" {
		t.Fatalf("unexpected session result: fps=%d res=%+v", gotFPS, res)
	}

	evMu.Lock()
	eventCount := len(globalEvents)
	evMu.Unlock()
	if eventCount < 4 {
		t.Fatalf("expected >=4 global events (preparing, launched, fps_updated, exited), got %d", eventCount)
	}

	// Verify Service facade for mygo.Bind / mygo.Use.
	svc := umeshu.NewService(client)
	svcInfo, err := svc.BackendInfo(ctx)
	if err != nil || svcInfo.BackendID != "umeshu" {
		t.Fatalf("Service.BackendInfo: (%+v, %v)", svcInfo, err)
	}
}

func TestMobileNativeBridgeAndErrorMapping(t *testing.T) {
	bridge := &fakeNativeBridge{
		available: true,
		launchCh:  make(chan struct{}),
	}
	client := umeshu.New(umeshu.Options{Native: bridge})
	defer client.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	ok, err := client.IsSupported(ctx)
	if err != nil || !ok {
		t.Fatalf("IsSupported: (%v, %v)", ok, err)
	}

	info, err := client.BackendInfo(ctx)
	if err != nil {
		t.Fatalf("BackendInfo: %v", err)
	}
	if !info.ReadyForArch("x86") || info.ReadyForArch("x64") {
		t.Fatalf("unexpected arch readiness: %+v", info.Readiness)
	}
	if missing := info.MissingForArch("x64"); len(missing) != 1 || missing[0] != "fex-arm64ec" {
		t.Fatalf("unexpected missing x64: %v", missing)
	}

	facts, err := client.Detect(ctx, "/games/vn")
	if err != nil || facts.Engine != "kirikiri" {
		t.Fatalf("Detect: (%+v, %v)", facts, err)
	}
	if dlls := facts.MissingRuntimeDLLs; len(dlls) != 2 || dlls[0] != "mfc42u.dll" || dlls[1] != "mscoree.dll" {
		t.Fatalf("unexpected missing DLLs: %v", dlls)
	}
	version := "win7"
	settings, err := json.Marshal(umeshu.GameSettings{WindowsVersion: &version, Scaling: umeshu.ScalingFill})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := client.Plan(ctx, umeshu.PlanRequest{FactsJSON: facts.Raw, SettingsJSON: settings}); err != nil {
		t.Fatal(err)
	}
	if got := bridge.lastArgs["settings_json"]; got != `{"windows_version":"win7","scaling":"fill"}` {
		t.Fatalf("unexpected settings JSON: %v", got)
	}

	prefixes, err := client.ListPrefixes(ctx, "")
	if err != nil || len(prefixes) != 1 || prefixes[0].SizeBytes != 4294967300 {
		t.Fatalf("ListPrefixes: (%+v, %v)", prefixes, err)
	}
	if prefixes[0].LastModified().UnixMilli() != 1723456789012 {
		t.Fatalf("unexpected LastModified: %v", prefixes[0].LastModified())
	}

	// Subscribe to native events and launch.
	evCh := make(chan umeshu.SessionEvent, 4)
	unsub := client.OnEvent(func(ev umeshu.SessionEvent) { evCh <- ev })
	defer unsub()

	sess, err := client.Launch(ctx, umeshu.LaunchRequest{
		Title:     "Sample",
		GameDir:   "/games/vn",
		SessionID: "s1",
	})
	if err != nil {
		t.Fatalf("Launch: %v", err)
	}

	bridge.emit("event", map[string]any{
		"type":       "lifecycle",
		"session_id": "s1",
		"state":      "running",
		"wine_pid":   123,
	})
	bridge.emit("event", map[string]any{
		"type":           "frame",
		"session_id":     "s1",
		"frame":          4294967301,
		"width":          1920,
		"height":         1080,
		"content_width":  800,
		"content_height": 600,
		"scaling":        "fit",
	})

	fps := 30
	if err := sess.UpdateLiveSettings(ctx, umeshu.LiveSettingsPatch{
		FrameRateCap: &fps,
		Scaling:      "integer",
		TouchMode:    "trackpad",
	}); err != nil {
		t.Fatalf("UpdateLiveSettings: %v", err)
	}
	if err := sess.Stop(ctx); err != nil {
		t.Fatalf("Stop: %v", err)
	}

	close(bridge.launchCh)
	res, err := sess.Wait(ctx)
	if err != nil {
		t.Fatalf("Wait: %v", err)
	}
	if res.SessionID != "s1" || res.Summary != "Exited normally" || res.Abnormal {
		t.Fatalf("unexpected mobile result: %+v", res)
	}

	firstEv := <-evCh
	secondEv := <-evCh
	if firstEv.Type != "lifecycle" || firstEv.State != umeshu.StateRunning || firstEv.WinePID == nil || *firstEv.WinePID != 123 {
		t.Fatalf("unexpected lifecycle event: %+v", firstEv)
	}
	if secondEv.Type != "frame" || secondEv.Frame != 4294967301 || secondEv.Scaling != "fit" {
		t.Fatalf("unexpected frame event: %+v", secondEv)
	}

	// Verify structured error mapping from *mygo.NativeError shape.
	cases := []struct {
		code   string
		target error
	}{
		{"unsupported", umeshu.ErrUnsupported},
		{"invalid_argument", umeshu.ErrInvalidArgument},
		{"not_found", umeshu.ErrNotFound},
		{"session_not_active", umeshu.ErrSessionNotActive},
		{"NoMethod", umeshu.ErrMethodNotFound},
	}
	for _, tc := range cases {
		bridge.err = &fakeNativeError{Code: tc.code, Message: "boom"}
		_, err := client.BackendInfo(ctx)
		if !errors.Is(err, tc.target) {
			t.Fatalf("code %q: got err %v, want errors.Is(_, %v)", tc.code, err, tc.target)
		}
		var uerr *umeshu.Error
		if !errors.As(err, &uerr) || uerr.Message != "boom" {
			t.Fatalf("code %q: unexpected *umeshu.Error: %+v", tc.code, uerr)
		}
	}
}

func TestRealDesktopBackendIfConfigured(t *testing.T) {
	bin := os.Getenv("UMESHU_BACKEND")
	if bin == "" {
		t.Skip("set UMESHU_BACKEND to run live umeshu-backend integration test")
	}
	client := umeshu.New(umeshu.Options{BackendPath: bin})
	defer client.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()

	info, err := client.BackendInfo(ctx)
	if err != nil {
		t.Fatalf("live BackendInfo: %v", err)
	}
	if info.BackendID != "umeshu" {
		t.Fatalf("unexpected live backend_id: %q", info.BackendID)
	}
	caps, err := client.DeviceCaps(ctx)
	if err != nil || len(caps) == 0 {
		t.Fatalf("live DeviceCaps: (%s, %v)", string(caps), err)
	}
	schema, err := client.SettingsSchema(ctx)
	if err != nil || len(schema) == 0 {
		t.Fatalf("live SettingsSchema: (%s, %v)", string(schema), err)
	}
}

func TestUnknownDiagnosticsRoundTrip(t *testing.T) {
	var result umeshu.SessionResult
	if err := json.Unmarshal([]byte(`{"diagnostics":{"primary_id":8,"future":true}}`), &result); err != nil {
		t.Fatal(err)
	}
	if string(result.Diagnostics) != `{"primary_id":8,"future":true}` {
		t.Fatalf("lost diagnostics: %s", result.Diagnostics)
	}
}
