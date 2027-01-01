// Package umeshu provides Go and MyGo (https://github.com/egoist/mygo) bindings
// for the Umeshu Windows compatibility layer.
//
// On macOS with Apple Silicon, Go and MyGo apps communicate with umeshu-backend
// over line-delimited JSON (NDJSON) without CGO. The runtime bundles ARM64 Wine,
// FEX, MoltenVK and the umeshu-display Vulkan Present Layer.
//
// On Android under MyGo mobile, importing this package automatically registers
// the bundled `mygo-plugin.json` Kotlin bridge (`android/UmeshuPlugin.kt`)
// backed by the `io.umeshu:umeshu-runtime` AAR, and Go code passes
// `mygo.Native(umeshu.PluginID)` as Options.Native.
package umeshu

import (
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"time"
)

// PluginID is the MyGo plugin identifier declared in mygo-plugin.json and used
// with mygo.Native(umeshu.PluginID) and mygo.Plugin{Name: umeshu.PluginID, ...}.
const PluginID = "umeshu"

// Error codes returned by Android AAR, MyGo native plugins, and umeshu-backend.
const (
	CodeUnsupported      = "unsupported"
	CodeInvalidArgument  = "invalid_argument"
	CodeNotFound         = "not_found"
	CodeSessionNotActive = "session_not_active"
	CodeInternalError    = "internal_error"
	CodeRequestError     = "request_error"
	CodeMethodNotFound   = "method_not_found"
	CodeUsageError       = "usage_error"
	CodeRuntimeError     = "runtime_error"
)

// Sentinel errors matched via errors.Is against *Error.
var (
	ErrUnsupported      = errors.New("umeshu: unsupported")
	ErrInvalidArgument  = errors.New("umeshu: invalid argument")
	ErrNotFound         = errors.New("umeshu: not found")
	ErrSessionNotActive = errors.New("umeshu: session not active")
	ErrInternal         = errors.New("umeshu: internal error")
	ErrMethodNotFound   = errors.New("umeshu: method not found")
)

// Error represents a structured error from the Umeshu backend or native plugin.
type Error struct {
	Diagnostics json.RawMessage `json:"diagnostics,omitempty"`
	Code        string          `json:"code"`
	Message     string          `json:"message"`
}

func (e *Error) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Code == "" {
		return e.Message
	}
	return fmt.Sprintf("umeshu(%s): %s", e.Code, e.Message)
}

func (e *Error) Unwrap() error {
	if e == nil {
		return nil
	}
	switch e.Code {
	case CodeUnsupported:
		return ErrUnsupported
	case CodeInvalidArgument, CodeUsageError:
		return ErrInvalidArgument
	case CodeNotFound:
		return ErrNotFound
	case CodeSessionNotActive:
		return ErrSessionNotActive
	case CodeMethodNotFound:
		return ErrMethodNotFound
	default:
		return ErrInternal
	}
}

func wrapNativeError(err error) error {
	if err == nil {
		return nil
	}
	var existing *Error
	if errors.As(err, &existing) {
		return existing
	}
	if errors.Is(err, errors.ErrUnsupported) {
		return &Error{Code: CodeUnsupported, Message: err.Error()}
	}
	// Structurally inspect *mygo.NativeError (Code, Message fields) without
	// importing github.com/egoist/mygo in go.mod.
	rv := reflect.ValueOf(err)
	if rv.Kind() == reflect.Ptr && !rv.IsNil() {
		rv = rv.Elem()
	}
	if rv.Kind() == reflect.Struct {
		codeField := rv.FieldByName("Code")
		msgField := rv.FieldByName("Message")
		if codeField.IsValid() && codeField.Kind() == reflect.String {
			code := normalizeErrorCode(codeField.String())
			msg := err.Error()
			if msgField.IsValid() && msgField.Kind() == reflect.String && msgField.String() != "" {
				msg = msgField.String()
			}
			return &Error{Code: code, Message: msg}
		}
	}
	return &Error{Code: CodeInternalError, Message: err.Error()}
}

func normalizeErrorCode(code string) string {
	switch code {
	case CodeUnsupported, "Unsupported":
		return CodeUnsupported
	case CodeInvalidArgument, "InvalidArgument", CodeUsageError:
		return CodeInvalidArgument
	case CodeNotFound, "NotFound":
		return CodeNotFound
	case CodeSessionNotActive, "SessionNotActive":
		return CodeSessionNotActive
	case CodeMethodNotFound, "NoMethod":
		return CodeMethodNotFound
	case CodeRequestError:
		return CodeRequestError
	case CodeRuntimeError:
		return CodeRuntimeError
	default:
		return CodeInternalError
	}
}

// ComponentKind identifies a replaceable Android runtime component.
type ComponentKind string

const (
	ComponentWinePE        ComponentKind = "wine-pe"
	ComponentFEXWoW64      ComponentKind = "fex-wow64"
	ComponentFEXARM64EC    ComponentKind = "fex-arm64ec"
	ComponentDXVKX86       ComponentKind = "dxvk-x86"
	ComponentDXVKX86Native ComponentKind = "dxvk-x86-native"
	ComponentDXVKX64       ComponentKind = "dxvk-x64"
	ComponentDXVKARM64EC   ComponentKind = "dxvk-arm64ec"
	ComponentCncDDraw      ComponentKind = "cnc-ddraw"
	ComponentTurnip        ComponentKind = "turnip"
	ComponentMIDISoundFont ComponentKind = "midi-soundfont"
)

// ComponentStatus describes an installed or missing runtime component (Android).
type ComponentStatus struct {
	Kind      string  `json:"kind"`
	Installed bool    `json:"installed"`
	Version   *string `json:"version,omitempty"`
	Path      *string `json:"path,omitempty"`
	Detail    *string `json:"detail,omitempty"`
}

// BackendReadiness summarizes Android architecture readiness.
type BackendReadiness struct {
	ReadyForX86   bool              `json:"ready_for_x86"`
	ReadyForX64   bool              `json:"ready_for_x64"`
	MissingForX86 []string          `json:"missing_for_x86"`
	MissingForX64 []string          `json:"missing_for_x64"`
	Components    []ComponentStatus `json:"components"`
}

// BackendInfo unifies metadata from the Android AAR and the macOS backend.
type BackendInfo struct {
	BackendID           string            `json:"backend_id"`
	DisplayName         string            `json:"display_name,omitempty"`
	Version             string            `json:"version,omitempty"`
	ProtocolVersion     int               `json:"protocol_version,omitempty"`
	Platform            string            `json:"platform,omitempty"`
	HostArch            string            `json:"host_arch,omitempty"`
	WineBinary          *string           `json:"wine_binary,omitempty"`
	WineserverBinary    *string           `json:"wineserver_binary,omitempty"`
	WineVersion         *string           `json:"wine_version,omitempty"`
	Ready               bool              `json:"ready,omitempty"`
	MissingComponents   []string          `json:"missing_components,omitempty"`
	SupportedGuestArchs []string          `json:"supported_guest_archs,omitempty"`
	Readiness           *BackendReadiness `json:"readiness,omitempty"`
	Raw                 json.RawMessage   `json:"-"`
}

// ReadyForArch reports whether the backend can launch games of arch ("x86" or "x64").
func (b BackendInfo) ReadyForArch(arch string) bool {
	if b.Readiness != nil {
		switch arch {
		case "x86":
			return b.Readiness.ReadyForX86
		case "x64":
			return b.Readiness.ReadyForX64
		default:
			return false
		}
	}
	return b.Ready
}

// MissingForArch lists components missing for arch ("x86" or "x64").
func (b BackendInfo) MissingForArch(arch string) []string {
	if b.Readiness != nil {
		switch arch {
		case "x86":
			return b.Readiness.MissingForX86
		case "x64":
			return b.Readiness.MissingForX64
		default:
			return nil
		}
	}
	return b.MissingComponents
}

// GameFacts contains read-only game fingerprint metadata returned by Detect.
type GameFacts struct {
	SchemaVersion       int             `json:"schema_version,omitempty"`
	Arch                string          `json:"arch"`
	Engine              string          `json:"engine"`
	PrimaryExecutable   string          `json:"primary_executable"`
	DetectedLocale      string          `json:"detected_locale"`
	RecommendedGraphics string          `json:"recommended_graphics"`
	MissingRuntimeDLLs  []string        `json:"missing_runtime_dlls,omitempty"`
	Raw                 json.RawMessage `json:"-"`
}

// UnmarshalJSON defaults omitted runtime dependencies to an empty list.
func (f *GameFacts) UnmarshalJSON(data []byte) error {
	type facts GameFacts
	decoded := facts{MissingRuntimeDLLs: []string{}}
	if err := json.Unmarshal(data, &decoded); err != nil {
		return err
	}
	*f = GameFacts(decoded)
	return nil
}

// ScalingMode is the wire name used by the planner and live settings.
type ScalingMode string

const (
	ScalingFit     = "fit"
	ScalingInteger = "integer"
	ScalingStretch = "stretch"
	ScalingFill    = "fill"
)

// NativeID returns the host C ABI value for a known scaling mode.
func (mode ScalingMode) NativeID() (uint32, bool) {
	switch mode {
	case ScalingFit:
		return 0, true
	case ScalingInteger:
		return 1, true
	case ScalingStretch:
		return 2, true
	case ScalingFill:
		return 3, true
	default:
		return 0, false
	}
}

// GameSettings can be marshaled into SettingsJSON for planning or launch.
type GameSettings struct {
	WindowsVersion *string     `json:"windows_version,omitempty"`
	Scaling        ScalingMode `json:"scaling,omitempty"`
}

// PlanRequest configures launch planning.
// On Android, pass FactsJSON (and optional SettingsJSON / OverridesJSON).
// On macOS, either FactsJSON or GameDir may be provided, along with optional
// inline JSON or file paths.
type PlanRequest struct {
	GameDir       string          `json:"game_dir,omitempty"`
	FactsJSON     json.RawMessage `json:"facts,omitempty"`
	FactsFile     string          `json:"facts_file,omitempty"`
	SettingsJSON  json.RawMessage `json:"settings,omitempty"`
	SettingsFile  string          `json:"settings_file,omitempty"`
	CapsJSON      json.RawMessage `json:"caps,omitempty"`
	CapsFile      string          `json:"caps_file,omitempty"`
	OverridesJSON json.RawMessage `json:"overrides,omitempty"`
	OverridesFile string          `json:"overrides_file,omitempty"`
	PlanFile      string          `json:"plan_file,omitempty"`
}

// InstallComponentOptions configures optional integrity verification and version metadata.
type InstallComponentOptions struct {
	SHA256  string `json:"sha256,omitempty"`
	Version string `json:"version,omitempty"`
}

// PrefixInfo describes one managed Wine prefix.
type PrefixInfo struct {
	PrefixID       string   `json:"prefix_id"`
	Dir            string   `json:"dir"`
	SizeBytes      uint64   `json:"size_bytes"`
	LastModifiedMS int64    `json:"last_modified_ms"`
	Initialized    bool     `json:"initialized"`
	SaveDirs       []string `json:"save_dirs"`
}

// LastModified returns LastModifiedMS as a UTC time.Time.
func (p PrefixInfo) LastModified() time.Time {
	return time.UnixMilli(p.LastModifiedMS).UTC()
}

// PrepareRequest configures macOS prefix preparation (`umeshu-backend prepare`).
type PrepareRequest struct {
	GameDir    string          `json:"game_dir"`
	PrefixRoot string          `json:"prefix_root,omitempty"`
	PlanJSON   json.RawMessage `json:"plan,omitempty"`
	PlanFile   string          `json:"plan_file,omitempty"`
	DryRun     bool            `json:"dry_run,omitempty"`
}

// LaunchRequest configures a game launch on macOS or Android.
type LaunchRequest struct {
	Title         string          `json:"title"`
	GameDir       string          `json:"game_dir"`
	SessionID     string          `json:"session_id,omitempty"`
	PrefixRoot    string          `json:"prefix_root,omitempty"`
	PlanJSON      json.RawMessage `json:"plan,omitempty"`
	PlanFile      string          `json:"plan_file,omitempty"`
	SettingsJSON  json.RawMessage `json:"settings,omitempty"`
	OverridesJSON json.RawMessage `json:"overrides,omitempty"`
	OverridesFile string          `json:"overrides_file,omitempty"`
	LogDir        string          `json:"log_dir,omitempty"`
	SkipPrepare   bool            `json:"skip_prepare,omitempty"`
	DryRun        bool            `json:"dry_run,omitempty"`
	ShowOverlay   bool            `json:"show_overlay,omitempty"`
}

// LiveSettingsPatch adjusts display, input, or frame-rate settings on a running session.
type LiveSettingsPatch struct {
	FrameRateCap    *int   `json:"frame_rate_cap,omitempty"`
	Scaling         string `json:"scaling,omitempty"`
	TouchMode       string `json:"touch_mode,omitempty"`
	FastForwardMode string `json:"fast_forward_mode,omitempty"`
}

// SessionState enumerates lifecycle states reported by a game session.
type SessionState string

const (
	StateIdle      SessionState = "idle"
	StatePreparing SessionState = "preparing"
	StateRunning   SessionState = "running"
	StateExited    SessionState = "exited"
	StateFailed    SessionState = "failed"
)

// SessionResult summarizes a finished game session.
type SessionResult struct {
	Diagnostics json.RawMessage `json:"diagnostics,omitempty"`
	SessionID   string          `json:"session_id"`
	Title       string          `json:"title,omitempty"`
	ExitCode    *int            `json:"exit_code,omitempty"`
	Signal      *int            `json:"signal,omitempty"`
	Stopped     bool            `json:"stopped,omitempty"`
	Abnormal    bool            `json:"abnormal"`
	LogDir      string          `json:"log_dir,omitempty"`
	Report      string          `json:"report,omitempty"`
	Summary     string          `json:"summary,omitempty"`
}

// SessionEvent is emitted while a game session runs.
//
// Event types:
//   - "lifecycle" (State, Message, WinePID, PrefixDir, LogDir)
//   - "frame" (Frame, Width, Height, ContentWidth, ContentHeight, Scaling)
//   - "fps_updated" (FPS)
//   - "control_error" (Message)
//   - "exit" (Result)
type SessionEvent struct {
	Diagnostics   json.RawMessage `json:"diagnostics,omitempty"`
	Type          string          `json:"type"`
	SessionID     string          `json:"session_id"`
	State         SessionState    `json:"state,omitempty"`
	Message       string          `json:"message,omitempty"`
	WinePID       *int            `json:"wine_pid,omitempty"`
	PrefixDir     string          `json:"prefix_dir,omitempty"`
	LogDir        string          `json:"log_dir,omitempty"`
	FPS           *int            `json:"fps,omitempty"`
	Frame         uint64          `json:"frame,omitempty"`
	Width         int             `json:"width,omitempty"`
	Height        int             `json:"height,omitempty"`
	ContentWidth  int             `json:"content_width,omitempty"`
	ContentHeight int             `json:"content_height,omitempty"`
	Scaling       string          `json:"scaling,omitempty"`
	Result        *SessionResult  `json:"result,omitempty"`
	Raw           json.RawMessage `json:"-"`
}
