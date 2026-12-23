package umeshu

import (
	"context"
	"encoding/json"
	"io"
	"sync"
)

// NativeBridge is structurally satisfied by *mygo.NativePlugin (returned by
// mygo.Native(umeshu.PluginID)) so Go applications can integrate with MyGo
// mobile without coupling this package's go.mod to a specific MyGo toolchain.
type NativeBridge interface {
	Available() bool
	Call(ctx context.Context, method string, args, reply any) error
	On(name string, fn func(data []byte)) (off func())
}

// Options configures a Client.
//
// When Native is non-nil and Native.Available() is true (MyGo on Android or
// iOS), the client delegates to the native mobile plugin. Otherwise it drives
// the desktop `umeshu-backend` executable.
type Options struct {
	// BackendPath locates `umeshu-backend` on desktop. Defaults to
	// UMESHU_BACKEND or "umeshu-backend" on PATH.
	BackendPath string
	// PrefixRoot sets the default managed Wine prefix root on desktop.
	PrefixRoot string
	// Optional desktop tool overrides passed to `umeshu-backend`.
	WinePath       string
	WineserverPath string
	RuntimeDir     string
	// Stderr receives diagnostic lines from `umeshu-backend` (optional).
	Stderr io.Writer
	// Native connects to the MyGo mobile plugin (e.g. mygo.Native(umeshu.PluginID)).
	Native NativeBridge
}

type driver interface {
	isSupported(ctx context.Context) (bool, error)
	backendInfo(ctx context.Context) (BackendInfo, error)
	deviceCaps(ctx context.Context) (json.RawMessage, error)
	settingsSchema(ctx context.Context) (json.RawMessage, error)
	detect(ctx context.Context, gameDir string) (GameFacts, error)
	plan(ctx context.Context, req PlanRequest) (json.RawMessage, error)
	validatePlan(ctx context.Context, planJSON json.RawMessage) error
	installComponentFile(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error)
	installComponentZip(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error)
	removeComponent(ctx context.Context, kind ComponentKind) error
	listPrefixes(ctx context.Context, prefixRoot string) ([]PrefixInfo, error)
	getPrefix(ctx context.Context, prefixID, prefixRoot string) (PrefixInfo, error)
	discoverSaveDirs(ctx context.Context, prefixID, prefixRoot string) ([]string, error)
	deletePrefix(ctx context.Context, prefixID, prefixRoot string) error
	resetPrefix(ctx context.Context, prefixID, prefixRoot string) error
	prepare(ctx context.Context, req PrepareRequest) (json.RawMessage, error)
	launch(ctx context.Context, req LaunchRequest, emit func(SessionEvent)) (*Session, error)
	updateLiveSettings(ctx context.Context, sessionID string, patch LiveSettingsPatch) error
	setLiveFPS(ctx context.Context, planJSON json.RawMessage, fps int, prefixRoot string) (int, error)
	stop(ctx context.Context, sessionID string) error
	startEvents(emit func(SessionEvent)) (stop func())
	close() error
}

// Client is a thread-safe Umeshu runtime client for desktop and MyGo mobile.
type Client struct {
	drv driver

	evMu        sync.Mutex
	nextSubID   uint64
	subscribers map[uint64]func(SessionEvent)
	stopNative  func()
}

// New creates a unified Client using Mobile when opts.Native.Available() is
// true, and Desktop otherwise.
func New(opts Options) *Client {
	if opts.Native != nil && opts.Native.Available() {
		return NewMobile(opts.Native)
	}
	return NewDesktop(opts)
}

// NewDesktop creates a desktop Client backed by `umeshu-backend`.
func NewDesktop(opts Options) *Client {
	return &Client{
		drv:         newDesktopDriver(opts),
		subscribers: map[uint64]func(SessionEvent){},
	}
}

// NewMobile creates a MyGo mobile Client backed by mygo.Native(umeshu.PluginID).
func NewMobile(native NativeBridge) *Client {
	return &Client{
		drv:         newMobileDriver(native),
		subscribers: map[uint64]func(SessionEvent){},
	}
}

// Close releases background processes (such as `umeshu-backend serve`) and
// native event listeners held by the client.
func (c *Client) Close() error {
	c.evMu.Lock()
	stopNative := c.stopNative
	c.stopNative = nil
	clear(c.subscribers)
	c.evMu.Unlock()
	if stopNative != nil {
		stopNative()
	}
	return c.drv.close()
}

// OnEvent subscribes to session events emitted by active launches. Call the
// returned function to unsubscribe.
func (c *Client) OnEvent(fn func(SessionEvent)) func() {
	if fn == nil {
		return func() {}
	}
	c.evMu.Lock()
	c.nextSubID++
	id := c.nextSubID
	c.subscribers[id] = fn
	if c.stopNative == nil {
		c.stopNative = c.drv.startEvents(c.broadcast)
	}
	c.evMu.Unlock()

	return func() {
		c.evMu.Lock()
		delete(c.subscribers, id)
		var stop func()
		if len(c.subscribers) == 0 && c.stopNative != nil {
			stop = c.stopNative
			c.stopNative = nil
		}
		c.evMu.Unlock()
		if stop != nil {
			stop()
		}
	}
}

func (c *Client) broadcast(ev SessionEvent) {
	c.evMu.Lock()
	list := make([]func(SessionEvent), 0, len(c.subscribers))
	for _, fn := range c.subscribers {
		list = append(list, fn)
	}
	c.evMu.Unlock()
	for _, fn := range list {
		fn(ev)
	}
}

func (c *Client) IsSupported(ctx context.Context) (bool, error) {
	return c.drv.isSupported(ctx)
}

func (c *Client) BackendInfo(ctx context.Context) (BackendInfo, error) {
	return c.drv.backendInfo(ctx)
}

func (c *Client) DeviceCaps(ctx context.Context) (json.RawMessage, error) {
	return c.drv.deviceCaps(ctx)
}

func (c *Client) SettingsSchema(ctx context.Context) (json.RawMessage, error) {
	return c.drv.settingsSchema(ctx)
}

func (c *Client) Detect(ctx context.Context, gameDir string) (GameFacts, error) {
	return c.drv.detect(ctx, gameDir)
}

func (c *Client) Plan(ctx context.Context, req PlanRequest) (json.RawMessage, error) {
	return c.drv.plan(ctx, req)
}

func (c *Client) ValidatePlan(ctx context.Context, planJSON json.RawMessage) error {
	return c.drv.validatePlan(ctx, planJSON)
}

func (c *Client) InstallComponentFile(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error) {
	return c.drv.installComponentFile(ctx, kind, path, opts)
}

func (c *Client) InstallComponentZip(ctx context.Context, kind ComponentKind, path string, opts InstallComponentOptions) (ComponentStatus, error) {
	return c.drv.installComponentZip(ctx, kind, path, opts)
}

func (c *Client) RemoveComponent(ctx context.Context, kind ComponentKind) error {
	return c.drv.removeComponent(ctx, kind)
}

func (c *Client) ListPrefixes(ctx context.Context, prefixRoot string) ([]PrefixInfo, error) {
	return c.drv.listPrefixes(ctx, prefixRoot)
}

func (c *Client) GetPrefix(ctx context.Context, prefixID, prefixRoot string) (PrefixInfo, error) {
	return c.drv.getPrefix(ctx, prefixID, prefixRoot)
}

func (c *Client) DiscoverSaveDirs(ctx context.Context, prefixID, prefixRoot string) ([]string, error) {
	return c.drv.discoverSaveDirs(ctx, prefixID, prefixRoot)
}

func (c *Client) DeletePrefix(ctx context.Context, prefixID, prefixRoot string) error {
	return c.drv.deletePrefix(ctx, prefixID, prefixRoot)
}

func (c *Client) ResetPrefix(ctx context.Context, prefixID, prefixRoot string) error {
	return c.drv.resetPrefix(ctx, prefixID, prefixRoot)
}

func (c *Client) Prepare(ctx context.Context, req PrepareRequest) (json.RawMessage, error) {
	return c.drv.prepare(ctx, req)
}

// Launch starts a game session and returns a handle for observing events,
// applying live settings, requesting stop, and waiting for exit.
func (c *Client) Launch(ctx context.Context, req LaunchRequest) (*Session, error) {
	return c.drv.launch(ctx, req, c.broadcast)
}

func (c *Client) UpdateLiveSettings(ctx context.Context, sessionID string, patch LiveSettingsPatch) error {
	return c.drv.updateLiveSettings(ctx, sessionID, patch)
}

func (c *Client) SetLiveFPS(ctx context.Context, planJSON json.RawMessage, fps int, prefixRoot string) (int, error) {
	return c.drv.setLiveFPS(ctx, planJSON, fps, prefixRoot)
}

func (c *Client) Stop(ctx context.Context, sessionID string) error {
	return c.drv.stop(ctx, sessionID)
}

// Session represents a running game session launched via Client.Launch.
type Session struct {
	ID string

	events   chan SessionEvent
	done     chan struct{}
	result   SessionResult
	err      error
	setFPS   func(ctx context.Context, fps int) error
	patchFn  func(ctx context.Context, patch LiveSettingsPatch) error
	stopFunc func(ctx context.Context) error
}

// Events returns a channel of session events closed when the session ends.
func (s *Session) Events() <-chan SessionEvent {
	return s.events
}

// SetFPS updates the live frame-rate cap (0 = unlimited, 15..=120 = cap).
func (s *Session) SetFPS(ctx context.Context, fps int) error {
	if s.setFPS != nil {
		return s.setFPS(ctx, fps)
	}
	return s.UpdateLiveSettings(ctx, LiveSettingsPatch{FrameRateCap: &fps})
}

// UpdateLiveSettings adjusts display, input, or frame-rate settings while running.
func (s *Session) UpdateLiveSettings(ctx context.Context, patch LiveSettingsPatch) error {
	if s.patchFn == nil {
		return &Error{Code: CodeUnsupported, Message: "live settings update is not supported for this session"}
	}
	return s.patchFn(ctx, patch)
}

// Stop requests graceful termination of the running game session.
func (s *Session) Stop(ctx context.Context) error {
	if s.stopFunc == nil {
		return &Error{Code: CodeUnsupported, Message: "stop is not supported for this session"}
	}
	return s.stopFunc(ctx)
}

// Wait blocks until the session terminates or ctx is canceled.
func (s *Session) Wait(ctx context.Context) (SessionResult, error) {
	select {
	case <-s.done:
		return s.result, s.err
	case <-ctx.Done():
		return SessionResult{}, ctx.Err()
	}
}
