package umeshu

import (
	"context"
	"encoding/json"
	"strings"
)

type mobileDriver struct {
	native NativeBridge
}

func newMobileDriver(native NativeBridge) *mobileDriver {
	return &mobileDriver{native: native}
}

func (m *mobileDriver) call(ctx context.Context, method string, args, reply any) error {
	if m.native == nil {
		return &Error{Code: CodeUnsupported, Message: "Umeshu native plugin is unavailable"}
	}
	if err := m.native.Call(ctx, method, args, reply); err != nil {
		return wrapNativeError(err)
	}
	return nil
}

func (m *mobileDriver) isSupported(ctx context.Context) (bool, error) {
	if m.native == nil || !m.native.Available() {
		return false, nil
	}
	var reply struct {
		Supported bool `json:"supported"`
	}
	if err := m.call(ctx, "isSupported", nil, &reply); err != nil {
		return false, err
	}
	return reply.Supported, nil
}

func (m *mobileDriver) backendInfo(ctx context.Context) (BackendInfo, error) {
	var raw json.RawMessage
	if err := m.call(ctx, "backendInfo", nil, &raw); err != nil {
		return BackendInfo{}, err
	}
	var info BackendInfo
	if err := json.Unmarshal(raw, &info); err != nil {
		return BackendInfo{}, err
	}
	info.Raw = raw
	return info, nil
}

func (m *mobileDriver) deviceCaps(ctx context.Context) (json.RawMessage, error) {
	var raw json.RawMessage
	if err := m.call(ctx, "deviceCaps", nil, &raw); err != nil {
		return nil, err
	}
	return raw, nil
}

func (m *mobileDriver) settingsSchema(ctx context.Context) (json.RawMessage, error) {
	var raw json.RawMessage
	if err := m.call(ctx, "settingsSchema", nil, &raw); err != nil {
		return nil, err
	}
	return raw, nil
}

func (m *mobileDriver) detect(ctx context.Context, gameDir string) (GameFacts, error) {
	var raw json.RawMessage
	if err := m.call(ctx, "detect", map[string]any{"game_dir": gameDir}, &raw); err != nil {
		return GameFacts{}, err
	}
	var facts GameFacts
	if err := json.Unmarshal(raw, &facts); err != nil {
		return GameFacts{}, err
	}
	facts.Raw = raw
	return facts, nil
}

func (m *mobileDriver) plan(ctx context.Context, req PlanRequest) (json.RawMessage, error) {
	factsJSON := strings.TrimSpace(string(req.FactsJSON))
	if factsJSON == "" {
		return nil, &Error{Code: CodeInvalidArgument, Message: "facts JSON is required on Android"}
	}
	args := map[string]any{"facts_json": factsJSON}
	if s := strings.TrimSpace(string(req.SettingsJSON)); s != "" {
		args["settings_json"] = s
	}
	if o := strings.TrimSpace(string(req.OverridesJSON)); o != "" {
		args["overrides_json"] = o
	}
	var raw json.RawMessage
	if err := m.call(ctx, "plan", args, &raw); err != nil {
		return nil, err
	}
	return raw, nil
}

func (m *mobileDriver) validatePlan(ctx context.Context, planJSON json.RawMessage) error {
	return m.call(ctx, "validatePlan", map[string]any{"plan_json": string(planJSON)}, nil)
}

func (m *mobileDriver) installComponentFile(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error) {
	args := map[string]any{"kind": string(kind), "path": path}
	if opts.SHA256 != "" {
		args["sha256"] = opts.SHA256
	}
	if opts.Version != "" {
		args["version"] = opts.Version
	}
	var status ComponentStatus
	if err := m.call(ctx, "installComponentFile", args, &status); err != nil {
		return ComponentStatus{}, err
	}
	return status, nil
}

func (m *mobileDriver) installComponentZip(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error) {
	args := map[string]any{"kind": string(kind), "path": path}
	if opts.SHA256 != "" {
		args["sha256"] = opts.SHA256
	}
	if opts.Version != "" {
		args["version"] = opts.Version
	}
	var status ComponentStatus
	if err := m.call(ctx, "installComponentZip", args, &status); err != nil {
		return ComponentStatus{}, err
	}
	return status, nil
}

func (m *mobileDriver) removeComponent(ctx context.Context, kind ComponentKind) error {
	return m.call(ctx, "removeComponent", map[string]any{"kind": string(kind)}, nil)
}

func (m *mobileDriver) listPrefixes(ctx context.Context, _ string) ([]PrefixInfo, error) {
	var reply struct {
		Prefixes []PrefixInfo `json:"prefixes"`
	}
	if err := m.call(ctx, "listPrefixes", nil, &reply); err != nil {
		return nil, err
	}
	return reply.Prefixes, nil
}

func (m *mobileDriver) getPrefix(ctx context.Context, prefixID, _ string) (PrefixInfo, error) {
	list, err := m.listPrefixes(ctx, "")
	if err != nil {
		return PrefixInfo{}, err
	}
	for _, p := range list {
		if p.PrefixID == prefixID {
			return p, nil
		}
	}
	return PrefixInfo{}, &Error{Code: CodeNotFound, Message: "prefix not found: " + prefixID}
}

func (m *mobileDriver) discoverSaveDirs(ctx context.Context, prefixID, _ string) ([]string, error) {
	info, err := m.getPrefix(ctx, prefixID, "")
	if err != nil {
		return nil, err
	}
	return info.SaveDirs, nil
}

func (m *mobileDriver) deletePrefix(ctx context.Context, prefixID, _ string) error {
	return m.call(ctx, "deletePrefix", map[string]any{"prefix_id": prefixID}, nil)
}

func (m *mobileDriver) resetPrefix(ctx context.Context, prefixID, _ string) error {
	return m.call(ctx, "resetPrefix", map[string]any{"prefix_id": prefixID}, nil)
}

func (m *mobileDriver) prepare(context.Context, PrepareRequest) (json.RawMessage, error) {
	return nil, &Error{Code: CodeUnsupported, Message: "standalone prepare is desktop-only; Android prepares prefixes on launch"}
}

func (m *mobileDriver) launch(ctx context.Context, req LaunchRequest, _ func(SessionEvent)) (*Session, error) {
	sessionID := req.SessionID
	if sessionID == "" {
		sessionID = newSessionID()
	}
	args := map[string]any{
		"title":        req.Title,
		"game_dir":     req.GameDir,
		"session_id":   sessionID,
		"show_overlay": req.ShowOverlay,
	}
	if s := strings.TrimSpace(string(req.PlanJSON)); s != "" {
		args["plan_json"] = s
	}
	if s := strings.TrimSpace(string(req.SettingsJSON)); s != "" {
		args["settings_json"] = s
	}
	if s := strings.TrimSpace(string(req.OverridesJSON)); s != "" {
		args["overrides_json"] = s
	}

	sess := &Session{
		ID:     sessionID,
		events: make(chan SessionEvent, 32),
		done:   make(chan struct{}),
		patchFn: func(pctx context.Context, patch LiveSettingsPatch) error {
			return m.updateLiveSettings(pctx, sessionID, patch)
		},
		stopFunc: func(sctx context.Context) error {
			return m.stop(sctx, sessionID)
		},
	}

	var off func()
	if m.native != nil {
		off = m.native.On("event", func(data []byte) {
			ev, ok := parseMobileEvent(data)
			if !ok || ev.SessionID != sessionID {
				return
			}
			select {
			case sess.events <- ev:
			default:
			}
		})
	}

	go func() {
		defer func() {
			if off != nil {
				off()
			}
			close(sess.events)
			close(sess.done)
		}()
		var res SessionResult
		if err := m.call(ctx, "launch", args, &res); err != nil {
			sess.err = err
			return
		}
		if res.SessionID == "" {
			res.SessionID = sessionID
		}
		sess.result = res
	}()

	return sess, nil
}

func (m *mobileDriver) updateLiveSettings(ctx context.Context, sessionID string, patch LiveSettingsPatch) error {
	patchBytes, err := json.Marshal(patch)
	if err != nil {
		return err
	}
	return m.call(ctx, "updateLiveSettings", map[string]any{
		"session_id": sessionID,
		"patch_json": string(patchBytes),
	}, nil)
}

func (m *mobileDriver) setLiveFPS(ctx context.Context, _ json.RawMessage, fps int, _ string) (int, error) {
	return 0, &Error{Code: CodeUnsupported, Message: "use UpdateLiveSettings(sessionID, patch) on Android"}
}

func (m *mobileDriver) stop(ctx context.Context, sessionID string) error {
	return m.call(ctx, "stop", map[string]any{"session_id": sessionID}, nil)
}

func (m *mobileDriver) startEvents(emit func(SessionEvent)) func() {
	if m.native == nil {
		return func() {}
	}
	return m.native.On("event", func(data []byte) {
		if ev, ok := parseMobileEvent(data); ok {
			emit(ev)
		}
	})
}

func (m *mobileDriver) close() error {
	return nil
}

func parseMobileEvent(data []byte) (SessionEvent, bool) {
	var ev SessionEvent
	if err := json.Unmarshal(data, &ev); err != nil {
		return SessionEvent{}, false
	}
	switch ev.Type {
	case "lifecycle", "frame", "exit", "fps_updated", "control_error":
		ev.Raw = append(json.RawMessage(nil), data...)
		return ev, true
	default:
		return SessionEvent{}, false
	}
}
