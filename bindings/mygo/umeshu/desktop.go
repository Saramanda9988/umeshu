package umeshu

import (
	"bufio"
	"bytes"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/exec"
	"runtime"
	"strconv"
	"strings"
	"sync"
)

type desktopDriver struct {
	opts Options

	rpcMu   sync.Mutex
	rpcProc *serveProcess

	sessMu   sync.Mutex
	sessions map[string]*Session
}

func newDesktopDriver(opts Options) *desktopDriver {
	return &desktopDriver{
		opts:     opts,
		sessions: map[string]*Session{},
	}
}

func (d *desktopDriver) backendBinary() (string, error) {
	if d.opts.BackendPath != "" {
		return d.opts.BackendPath, nil
	}
	if env := strings.TrimSpace(os.Getenv("UMESHU_BACKEND")); env != "" {
		return env, nil
	}
	path, err := exec.LookPath("umeshu-backend")
	if err != nil {
		return "", &Error{Code: CodeNotFound, Message: "umeshu-backend not found in PATH; set Options.BackendPath or UMESHU_BACKEND"}
	}
	return path, nil
}

func (d *desktopDriver) toolArgs() []string {
	var args []string
	if d.opts.WinePath != "" {
		args = append(args, "--wine", d.opts.WinePath)
	}
	if d.opts.WineserverPath != "" {
		args = append(args, "--wineserver", d.opts.WineserverPath)
	}
	if d.opts.RuntimeDir != "" {
		args = append(args, "--runtime-dir", d.opts.RuntimeDir)
	}
	return args
}

func (d *desktopDriver) effectivePrefixRoot(override string) string {
	if override != "" {
		return override
	}
	return d.opts.PrefixRoot
}

// serveProcess owns a persistent `umeshu-backend serve` subprocess and
// multiplexes NDJSON requests by monotonic integer ID.
type serveProcess struct {
	cmd    *exec.Cmd
	stdin  io.WriteCloser
	stdout *bufio.Scanner
	done   chan struct{}

	writeMu sync.Mutex
	mu      sync.Mutex
	nextID  int64
	pending map[int64]chan rpcReply
	closed  bool
	exitErr error
}

type rpcReply struct {
	ID    int64           `json:"id"`
	OK    json.RawMessage `json:"ok"`
	Error *Error          `json:"error"`
}

func (d *desktopDriver) getServeProcess() (*serveProcess, error) {
	d.rpcMu.Lock()
	defer d.rpcMu.Unlock()

	if d.rpcProc != nil && !d.rpcProc.isClosed() {
		return d.rpcProc, nil
	}
	bin, err := d.backendBinary()
	if err != nil {
		return nil, err
	}
	args := []string{"serve"}
	if d.opts.PrefixRoot != "" {
		args = append(args, "--prefix-root", d.opts.PrefixRoot)
	}
	args = append(args, d.toolArgs()...)

	cmd := exec.Command(bin, args...)
	if d.opts.Stderr != nil {
		cmd.Stderr = d.opts.Stderr
	}
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	stdoutPipe, err := cmd.StdoutPipe()
	if err != nil {
		_ = stdin.Close()
		return nil, err
	}
	if err := cmd.Start(); err != nil {
		_ = stdin.Close()
		return nil, &Error{Code: CodeRuntimeError, Message: fmt.Sprintf("start umeshu-backend serve: %v", err)}
	}
	scanner := bufio.NewScanner(stdoutPipe)
	scanner.Buffer(make([]byte, 64*1024), 16*1024*1024)

	proc := &serveProcess{
		cmd:     cmd,
		stdin:   stdin,
		stdout:  scanner,
		done:    make(chan struct{}),
		pending: map[int64]chan rpcReply{},
	}
	go proc.readLoop()
	d.rpcProc = proc
	return proc, nil
}

func (p *serveProcess) isClosed() bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.closed
}

func (p *serveProcess) readLoop() {
	defer close(p.done)
	for p.stdout.Scan() {
		line := bytes.TrimSpace(p.stdout.Bytes())
		if len(line) == 0 {
			continue
		}
		var reply rpcReply
		if err := json.Unmarshal(line, &reply); err != nil {
			continue
		}
		p.mu.Lock()
		ch := p.pending[reply.ID]
		delete(p.pending, reply.ID)
		p.mu.Unlock()
		if ch != nil {
			ch <- reply
			close(ch)
		}
	}
	scanErr := p.stdout.Err()
	waitErr := p.cmd.Wait()
	exitErr := scanErr
	if exitErr == nil {
		exitErr = waitErr
	}
	if exitErr == nil {
		exitErr = io.EOF
	}

	p.mu.Lock()
	p.closed = true
	p.exitErr = exitErr
	for id, ch := range p.pending {
		ch <- rpcReply{
			ID:    id,
			Error: &Error{Code: CodeRuntimeError, Message: fmt.Sprintf("umeshu-backend serve exited: %v", exitErr)},
		}
		close(ch)
	}
	clear(p.pending)
	p.mu.Unlock()
}

func (p *serveProcess) call(ctx context.Context, method string, params any) (json.RawMessage, error) {
	if params == nil {
		params = map[string]any{}
	}
	p.mu.Lock()
	if p.closed {
		err := p.exitErr
		p.mu.Unlock()
		return nil, &Error{Code: CodeRuntimeError, Message: fmt.Sprintf("umeshu-backend serve closed: %v", err)}
	}
	p.nextID++
	id := p.nextID
	ch := make(chan rpcReply, 1)
	p.pending[id] = ch
	p.mu.Unlock()

	reqBytes, err := json.Marshal(struct {
		ID     int64  `json:"id"`
		Method string `json:"method"`
		Params any    `json:"params"`
	}{
		ID:     id,
		Method: method,
		Params: params,
	})
	if err != nil {
		p.mu.Lock()
		delete(p.pending, id)
		p.mu.Unlock()
		return nil, err
	}
	reqBytes = append(reqBytes, '\n')

	p.writeMu.Lock()
	_, writeErr := p.stdin.Write(reqBytes)
	p.writeMu.Unlock()
	if writeErr != nil {
		p.mu.Lock()
		delete(p.pending, id)
		p.mu.Unlock()
		return nil, &Error{Code: CodeRuntimeError, Message: fmt.Sprintf("write request: %v", writeErr)}
	}

	select {
	case reply, ok := <-ch:
		if !ok && reply.Error == nil && len(reply.OK) == 0 {
			return nil, &Error{Code: CodeRuntimeError, Message: "umeshu-backend serve closed unexpectedly"}
		}
		if reply.Error != nil {
			return nil, &Error{
				Code:    normalizeErrorCode(reply.Error.Code),
				Message: reply.Error.Message,
			}
		}
		return reply.OK, nil
	case <-ctx.Done():
		p.mu.Lock()
		delete(p.pending, id)
		p.mu.Unlock()
		return nil, ctx.Err()
	}
}

func (p *serveProcess) close() error {
	p.writeMu.Lock()
	_ = p.stdin.Close()
	p.writeMu.Unlock()
	<-p.done
	return nil
}

func (d *desktopDriver) rpc(ctx context.Context, method string, params any) (json.RawMessage, error) {
	proc, err := d.getServeProcess()
	if err != nil {
		return nil, err
	}
	return proc.call(ctx, method, params)
}

func (d *desktopDriver) isSupported(ctx context.Context) (bool, error) {
	if runtime.GOOS != "darwin" {
		return false, nil
	}
	if _, err := d.backendBinary(); err != nil {
		return false, nil
	}
	info, err := d.backendInfo(ctx)
	if err != nil {
		return false, err
	}
	return info.BackendID == "umeshu", nil
}

func (d *desktopDriver) backendInfo(ctx context.Context) (BackendInfo, error) {
	raw, err := d.rpc(ctx, "info", nil)
	if err != nil {
		return BackendInfo{}, err
	}
	var info BackendInfo
	if err := json.Unmarshal(raw, &info); err != nil {
		return BackendInfo{}, err
	}
	info.Raw = raw
	return info, nil
}

func (d *desktopDriver) deviceCaps(ctx context.Context) (json.RawMessage, error) {
	return d.rpc(ctx, "caps", nil)
}

func (d *desktopDriver) settingsSchema(ctx context.Context) (json.RawMessage, error) {
	return d.rpc(ctx, "schema", nil)
}

func (d *desktopDriver) detect(ctx context.Context, gameDir string) (GameFacts, error) {
	if strings.TrimSpace(gameDir) == "" {
		return GameFacts{}, &Error{Code: CodeInvalidArgument, Message: "gameDir is required"}
	}
	raw, err := d.rpc(ctx, "detect", map[string]any{"game_dir": gameDir})
	if err != nil {
		return GameFacts{}, err
	}
	var facts GameFacts
	if err := json.Unmarshal(raw, &facts); err != nil {
		return GameFacts{}, err
	}
	facts.Raw = raw
	return facts, nil
}

func (d *desktopDriver) plan(ctx context.Context, req PlanRequest) (json.RawMessage, error) {
	params := map[string]any{}
	if req.GameDir != "" {
		params["game_dir"] = req.GameDir
	}
	if len(req.FactsJSON) > 0 {
		params["facts"] = req.FactsJSON
	}
	if req.FactsFile != "" {
		params["facts_file"] = req.FactsFile
	}
	if len(req.SettingsJSON) > 0 {
		params["settings"] = req.SettingsJSON
	}
	if req.SettingsFile != "" {
		params["settings_file"] = req.SettingsFile
	}
	if len(req.CapsJSON) > 0 {
		params["caps"] = req.CapsJSON
	}
	if req.CapsFile != "" {
		params["caps_file"] = req.CapsFile
	}
	if len(req.OverridesJSON) > 0 {
		params["overrides"] = req.OverridesJSON
	}
	if req.OverridesFile != "" {
		params["overrides_file"] = req.OverridesFile
	}
	if req.PlanFile != "" {
		params["plan_file"] = req.PlanFile
	}
	return d.rpc(ctx, "plan", params)
}

func (d *desktopDriver) validatePlan(ctx context.Context, planJSON json.RawMessage) error {
	if len(bytes.TrimSpace(planJSON)) == 0 {
		return &Error{Code: CodeInvalidArgument, Message: "plan JSON is required"}
	}
	_, err := d.rpc(ctx, "validate", map[string]any{"plan": planJSON})
	return err
}

func (d *desktopDriver) installComponentFile(context.Context, ComponentKind, string, InstallComponentOptions) (ComponentStatus, error) {
	return ComponentStatus{}, &Error{Code: CodeUnsupported, Message: "component installation is only supported on Android; use --runtime-dir on desktop"}
}

func (d *desktopDriver) installComponentZip(context.Context, ComponentKind, string, InstallComponentOptions) (ComponentStatus, error) {
	return ComponentStatus{}, &Error{Code: CodeUnsupported, Message: "component installation is only supported on Android; use --runtime-dir on desktop"}
}

func (d *desktopDriver) removeComponent(context.Context, ComponentKind) error {
	return &Error{Code: CodeUnsupported, Message: "component removal is only supported on Android"}
}

func (d *desktopDriver) prefixParams(prefixID, prefixRoot string) map[string]any {
	params := map[string]any{}
	if root := d.effectivePrefixRoot(prefixRoot); root != "" {
		params["prefix_root"] = root
	}
	if prefixID != "" {
		params["id"] = prefixID
	}
	return params
}

func (d *desktopDriver) listPrefixes(ctx context.Context, prefixRoot string) ([]PrefixInfo, error) {
	raw, err := d.rpc(ctx, "prefix.list", d.prefixParams("", prefixRoot))
	if err != nil {
		return nil, err
	}
	var list []PrefixInfo
	if err := json.Unmarshal(raw, &list); err != nil {
		return nil, err
	}
	return list, nil
}

func (d *desktopDriver) getPrefix(ctx context.Context, prefixID, prefixRoot string) (PrefixInfo, error) {
	raw, err := d.rpc(ctx, "prefix.info", d.prefixParams(prefixID, prefixRoot))
	if err != nil {
		return PrefixInfo{}, err
	}
	var info PrefixInfo
	if err := json.Unmarshal(raw, &info); err != nil {
		return PrefixInfo{}, err
	}
	return info, nil
}

func (d *desktopDriver) discoverSaveDirs(ctx context.Context, prefixID, prefixRoot string) ([]string, error) {
	raw, err := d.rpc(ctx, "prefix.saves", d.prefixParams(prefixID, prefixRoot))
	if err != nil {
		return nil, err
	}
	var dirs []string
	if err := json.Unmarshal(raw, &dirs); err != nil {
		return nil, err
	}
	return dirs, nil
}

func (d *desktopDriver) deletePrefix(ctx context.Context, prefixID, prefixRoot string) error {
	_, err := d.rpc(ctx, "prefix.delete", d.prefixParams(prefixID, prefixRoot))
	return err
}

func (d *desktopDriver) resetPrefix(ctx context.Context, prefixID, prefixRoot string) error {
	_, err := d.rpc(ctx, "prefix.reset", d.prefixParams(prefixID, prefixRoot))
	return err
}

func writeTempJSON(pattern string, raw json.RawMessage) (string, func(), error) {
	f, err := os.CreateTemp("", pattern)
	if err != nil {
		return "", func() {}, err
	}
	name := f.Name()
	cleanup := func() { _ = os.Remove(name) }
	if _, err := f.Write(raw); err != nil {
		_ = f.Close()
		cleanup()
		return "", func() {}, err
	}
	if err := f.Close(); err != nil {
		cleanup()
		return "", func() {}, err
	}
	return name, cleanup, nil
}

func parseBackendStderrError(stderr []byte, fallback error) error {
	var envelope struct {
		Error *Error `json:"error"`
	}
	trimmed := bytes.TrimSpace(stderr)
	if len(trimmed) > 0 {
		// Inspect the last JSON line if stderr contains multiple lines.
		lines := bytes.Split(trimmed, []byte("\n"))
		for i := len(lines) - 1; i >= 0; i-- {
			if json.Unmarshal(bytes.TrimSpace(lines[i]), &envelope) == nil && envelope.Error != nil {
				return &Error{
					Code:    normalizeErrorCode(envelope.Error.Code),
					Message: envelope.Error.Message,
				}
			}
		}
		return &Error{Code: CodeRuntimeError, Message: string(trimmed)}
	}
	return &Error{Code: CodeRuntimeError, Message: fallback.Error()}
}

func (d *desktopDriver) prepare(ctx context.Context, req PrepareRequest) (json.RawMessage, error) {
	bin, err := d.backendBinary()
	if err != nil {
		return nil, err
	}
	prefixRoot := d.effectivePrefixRoot(req.PrefixRoot)
	if req.GameDir == "" || prefixRoot == "" {
		return nil, &Error{Code: CodeInvalidArgument, Message: "game_dir and prefix_root are required"}
	}
	planFile := req.PlanFile
	var cleanups []func()
	defer func() {
		for _, fn := range cleanups {
			fn()
		}
	}()
	if planFile == "" && len(req.PlanJSON) > 0 {
		tmp, cleanup, err := writeTempJSON("umeshu-plan-*.json", req.PlanJSON)
		if err != nil {
			return nil, err
		}
		planFile = tmp
		cleanups = append(cleanups, cleanup)
	}
	if planFile == "" {
		return nil, &Error{Code: CodeInvalidArgument, Message: "plan or plan_file is required"}
	}

	args := []string{"prepare", "--game-dir", req.GameDir, "--prefix-root", prefixRoot, "--plan-file", planFile}
	args = append(args, d.toolArgs()...)
	if req.DryRun {
		args = append(args, "--dry-run")
	}

	cmd := exec.CommandContext(ctx, bin, args...)
	var stdout, stderr bytes.Buffer
	cmd.Stdout = &stdout
	cmd.Stderr = &stderr
	if err := cmd.Run(); err != nil {
		return nil, parseBackendStderrError(stderr.Bytes(), err)
	}
	return json.RawMessage(bytes.TrimSpace(stdout.Bytes())), nil
}

func newSessionID() string {
	var b [16]byte
	_, _ = rand.Read(b[:])
	return hex.EncodeToString(b[:])
}

func (d *desktopDriver) launch(ctx context.Context, req LaunchRequest, broadcast func(SessionEvent)) (*Session, error) {
	bin, err := d.backendBinary()
	if err != nil {
		return nil, err
	}
	prefixRoot := d.effectivePrefixRoot(req.PrefixRoot)
	if req.GameDir == "" || prefixRoot == "" {
		return nil, &Error{Code: CodeInvalidArgument, Message: "game_dir and prefix_root are required"}
	}

	var cleanups []func()
	cleanupAll := func() {
		for _, fn := range cleanups {
			fn()
		}
	}

	args := []string{"launch", "--game-dir", req.GameDir, "--prefix-root", prefixRoot}
	args = append(args, d.toolArgs()...)

	planFile := req.PlanFile
	if planFile == "" && len(req.PlanJSON) > 0 {
		tmp, cleanup, err := writeTempJSON("umeshu-plan-*.json", req.PlanJSON)
		if err != nil {
			cleanupAll()
			return nil, err
		}
		planFile = tmp
		cleanups = append(cleanups, cleanup)
	}
	if planFile != "" {
		args = append(args, "--plan-file", planFile)
	} else if len(req.SettingsJSON) > 0 {
		args = append(args, "--settings-json", string(req.SettingsJSON))
	}

	overridesFile := req.OverridesFile
	if overridesFile == "" && len(req.OverridesJSON) > 0 {
		tmp, cleanup, err := writeTempJSON("umeshu-overrides-*.json", req.OverridesJSON)
		if err != nil {
			cleanupAll()
			return nil, err
		}
		overridesFile = tmp
		cleanups = append(cleanups, cleanup)
	}
	if overridesFile != "" {
		args = append(args, "--overrides-file", overridesFile)
	}
	if req.LogDir != "" {
		args = append(args, "--log-dir", req.LogDir)
	}
	if req.SkipPrepare {
		args = append(args, "--skip-prepare")
	}
	if req.DryRun {
		args = append(args, "--dry-run")
	}

	cmd := exec.CommandContext(ctx, bin, args...)
	var stderrBuf bytes.Buffer
	if d.opts.Stderr != nil {
		cmd.Stderr = io.MultiWriter(d.opts.Stderr, &stderrBuf)
	} else {
		cmd.Stderr = &stderrBuf
	}
	stdin, err := cmd.StdinPipe()
	if err != nil {
		cleanupAll()
		return nil, err
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		_ = stdin.Close()
		cleanupAll()
		return nil, err
	}
	if err := cmd.Start(); err != nil {
		_ = stdin.Close()
		cleanupAll()
		return nil, &Error{Code: CodeRuntimeError, Message: fmt.Sprintf("start umeshu-backend launch: %v", err)}
	}

	sessionID := req.SessionID
	if sessionID == "" {
		sessionID = newSessionID()
	}

	var stdinMu sync.Mutex
	stdinClosed := false
	sendControl := func(payload any) error {
		b, err := json.Marshal(payload)
		if err != nil {
			return err
		}
		b = append(b, '\n')
		stdinMu.Lock()
		defer stdinMu.Unlock()
		if stdinClosed {
			return &Error{Code: CodeSessionNotActive, Message: "Session is not active"}
		}
		_, err = stdin.Write(b)
		if err != nil {
			return &Error{Code: CodeSessionNotActive, Message: err.Error()}
		}
		return nil
	}

	sess := &Session{
		ID:     sessionID,
		events: make(chan SessionEvent, 32),
		done:   make(chan struct{}),
		setFPS: func(_ context.Context, fps int) error {
			return sendControl(map[string]any{"cmd": "set_fps", "fps": fps})
		},
		patchFn: func(_ context.Context, patch LiveSettingsPatch) error {
			if patch.FrameRateCap == nil {
				return &Error{Code: CodeUnsupported, Message: "desktop live control currently supports only frame_rate_cap"}
			}
			return sendControl(map[string]any{"cmd": "set_fps", "fps": *patch.FrameRateCap})
		},
		stopFunc: func(_ context.Context) error {
			return sendControl(map[string]any{"cmd": "stop"})
		},
	}

	d.sessMu.Lock()
	d.sessions[sessionID] = sess
	d.sessMu.Unlock()

	emitEvent := func(ev SessionEvent) {
		select {
		case sess.events <- ev:
		default:
		}
		if broadcast != nil {
			broadcast(ev)
		}
	}

	go func() {
		defer func() {
			stdinMu.Lock()
			stdinClosed = true
			_ = stdin.Close()
			stdinMu.Unlock()

			d.sessMu.Lock()
			delete(d.sessions, sessionID)
			d.sessMu.Unlock()

			cleanupAll()
			close(sess.events)
			close(sess.done)
		}()

		scanner := bufio.NewScanner(stdout)
		scanner.Buffer(make([]byte, 64*1024), 4*1024*1024)

		var result SessionResult
		result.SessionID = sessionID
		result.Title = req.Title
		var gotExited bool
		var lastLogDir string

		for scanner.Scan() {
			rawLine := bytes.TrimSpace(scanner.Bytes())
			if len(rawLine) == 0 {
				continue
			}
			rawCopy := append(json.RawMessage(nil), rawLine...)
			var wire struct {
				Event       string          `json:"event"`
				PrefixDir   string          `json:"prefix_dir"`
				LogDir      string          `json:"log_dir"`
				PID         *int            `json:"pid"`
				FPS         *int            `json:"fps"`
				Message     string          `json:"message"`
				ExitCode    *int            `json:"exit_code"`
				Signal      *int            `json:"signal"`
				Stopped     bool            `json:"stopped"`
				Abnormal    bool            `json:"abnormal"`
				Report      string          `json:"report"`
				Summary     string          `json:"summary"`
				Diagnostics json.RawMessage `json:"diagnostics"`
			}
			if err := json.Unmarshal(rawCopy, &wire); err != nil {
				continue
			}
			switch wire.Event {
			case "preparing":
				lastLogDir = wire.LogDir
				emitEvent(SessionEvent{
					Type:      "lifecycle",
					SessionID: sessionID,
					State:     StatePreparing,
					PrefixDir: wire.PrefixDir,
					LogDir:    wire.LogDir,
					Raw:       rawCopy,
				})
			case "launched":
				emitEvent(SessionEvent{
					Type:      "lifecycle",
					SessionID: sessionID,
					State:     StateRunning,
					WinePID:   wire.PID,
					Raw:       rawCopy,
				})
			case "fps_updated":
				emitEvent(SessionEvent{
					Type:      "fps_updated",
					SessionID: sessionID,
					FPS:       wire.FPS,
					Raw:       rawCopy,
				})
			case "control_error":
				emitEvent(SessionEvent{
					Type:      "control_error",
					SessionID: sessionID,
					Message:   wire.Message,
					Raw:       rawCopy,
				})
			case "exited":
				gotExited = true
				result = SessionResult{
					SessionID:   sessionID,
					Title:       req.Title,
					ExitCode:    wire.ExitCode,
					Signal:      wire.Signal,
					Stopped:     wire.Stopped,
					Abnormal:    wire.Abnormal,
					LogDir:      lastLogDir,
					Report:      wire.Report,
					Summary:     wire.Summary,
					Diagnostics: wire.Diagnostics,
				}
				if result.Summary == "" {
					result.Summary = desktopExitSummary(wire.ExitCode, wire.Signal, wire.Stopped, wire.Abnormal)
				}
				resCopy := result
				emitEvent(SessionEvent{
					Type:      "exit",
					SessionID: sessionID,
					Result:    &resCopy,
					Raw:       rawCopy,
				})
			default:
				// Dry-run emits a single DryRunReport JSON object without an "event" field.
				if req.DryRun {
					result.Summary = string(rawCopy)
				}
			}
		}

		scanErr := scanner.Err()
		waitErr := cmd.Wait()
		if scanErr != nil {
			sess.err = scanErr
			return
		}
		if waitErr != nil {
			if gotExited {
				sess.result = result
				sess.err = parseBackendStderrError(stderrBuf.Bytes(), waitErr)
			} else {
				sess.err = parseBackendStderrError(stderrBuf.Bytes(), waitErr)
			}
			return
		}
		if !req.DryRun && !gotExited {
			sess.err = &Error{Code: CodeRuntimeError, Message: "umeshu-backend launch exited without emitting an exited event"}
			return
		}
		sess.result = result
	}()

	return sess, nil
}

func desktopExitSummary(exitCode, signal *int, stopped, abnormal bool) string {
	switch {
	case stopped:
		return "Stopped"
	case signal != nil:
		return "Terminated by signal " + strconv.Itoa(*signal)
	case exitCode != nil && *exitCode == 0 && !abnormal:
		return "Exited normally"
	case exitCode != nil:
		return "Exited with code " + strconv.Itoa(*exitCode)
	case abnormal:
		return "Exited abnormally"
	default:
		return "Exited"
	}
}

func (d *desktopDriver) updateLiveSettings(ctx context.Context, sessionID string, patch LiveSettingsPatch) error {
	d.sessMu.Lock()
	sess := d.sessions[sessionID]
	d.sessMu.Unlock()
	if sess == nil {
		return &Error{Code: CodeSessionNotActive, Message: "Session is not active"}
	}
	return sess.UpdateLiveSettings(ctx, patch)
}

func (d *desktopDriver) setLiveFPS(ctx context.Context, planJSON json.RawMessage, fps int, prefixRoot string) (int, error) {
	params := map[string]any{
		"plan": planJSON,
		"fps":  fps,
	}
	if root := d.effectivePrefixRoot(prefixRoot); root != "" {
		params["prefix_root"] = root
	}
	raw, err := d.rpc(ctx, "live.set_fps", params)
	if err != nil {
		return 0, err
	}
	var reply struct {
		FPS int `json:"fps"`
	}
	if err := json.Unmarshal(raw, &reply); err != nil {
		return 0, err
	}
	return reply.FPS, nil
}

func (d *desktopDriver) stop(ctx context.Context, sessionID string) error {
	d.sessMu.Lock()
	sess := d.sessions[sessionID]
	d.sessMu.Unlock()
	if sess == nil {
		return &Error{Code: CodeSessionNotActive, Message: "Session is not active"}
	}
	return sess.Stop(ctx)
}

func (d *desktopDriver) startEvents(func(SessionEvent)) func() {
	// Desktop events are dispatched directly from active Launch goroutines.
	return func() {}
}

func (d *desktopDriver) close() error {
	d.rpcMu.Lock()
	proc := d.rpcProc
	d.rpcProc = nil
	d.rpcMu.Unlock()
	if proc != nil {
		return proc.close()
	}
	return nil
}
