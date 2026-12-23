package umeshu

import (
	"context"
	"encoding/json"
)

// Service exposes Umeshu operations with JSON-friendly signatures suitable for
// MyGo IPC binding:
//
//	// Option 1: Direct binding (generates strongly typed TypeScript client)
//	mygo.Bind(umeshu.NewService(client))
//
//	// Option 2: MyGo plugin (paired with @umeshu/mygo JS package)
//	mygo.Use(mygo.Plugin{Name: umeshu.PluginID, Service: umeshu.NewService(client)})
type Service struct {
	client *Client
}

// NewService wraps a Client as a bindable MyGo service.
func NewService(client *Client) *Service {
	return &Service{client: client}
}

func (s *Service) IsSupported(ctx context.Context) (bool, error) {
	return s.client.IsSupported(ctx)
}

func (s *Service) BackendInfo(ctx context.Context) (BackendInfo, error) {
	return s.client.BackendInfo(ctx)
}

func (s *Service) DeviceCaps(ctx context.Context) (json.RawMessage, error) {
	return s.client.DeviceCaps(ctx)
}

func (s *Service) SettingsSchema(ctx context.Context) (json.RawMessage, error) {
	return s.client.SettingsSchema(ctx)
}

func (s *Service) Detect(ctx context.Context, gameDir string) (GameFacts, error) {
	return s.client.Detect(ctx, gameDir)
}

func (s *Service) Plan(ctx context.Context, req PlanRequest) (json.RawMessage, error) {
	return s.client.Plan(ctx, req)
}

func (s *Service) ValidatePlan(ctx context.Context, planJSON json.RawMessage) error {
	return s.client.ValidatePlan(ctx, planJSON)
}

// InstallComponentRequest carries parameters for component install RPCs.
type InstallComponentRequest struct {
	Kind    ComponentKind `json:"kind"`
	Path    string        `json:"path"`
	SHA256  string        `json:"sha256,omitempty"`
	Version string        `json:"version,omitempty"`
}

func (s *Service) InstallComponentFile(ctx context.Context, req InstallComponentRequest) (ComponentStatus, error) {
	return s.client.InstallComponentFile(ctx, req.Kind, req.Path, InstallComponentOptions{
		SHA256:  req.SHA256,
		Version: req.Version,
	})
}

func (s *Service) InstallComponentZip(ctx context.Context, req InstallComponentRequest) (ComponentStatus, error) {
	return s.client.InstallComponentZip(ctx, req.Kind, req.Path, InstallComponentOptions{
		SHA256:  req.SHA256,
		Version: req.Version,
	})
}

func (s *Service) RemoveComponent(ctx context.Context, kind ComponentKind) error {
	return s.client.RemoveComponent(ctx, kind)
}

func (s *Service) ListPrefixes(ctx context.Context, prefixRoot string) ([]PrefixInfo, error) {
	return s.client.ListPrefixes(ctx, prefixRoot)
}

// PrefixTarget identifies one managed Wine prefix.
type PrefixTarget struct {
	PrefixID   string `json:"prefix_id"`
	PrefixRoot string `json:"prefix_root,omitempty"`
}

func (s *Service) GetPrefix(ctx context.Context, target PrefixTarget) (PrefixInfo, error) {
	return s.client.GetPrefix(ctx, target.PrefixID, target.PrefixRoot)
}

func (s *Service) DiscoverSaveDirs(ctx context.Context, target PrefixTarget) ([]string, error) {
	return s.client.DiscoverSaveDirs(ctx, target.PrefixID, target.PrefixRoot)
}

func (s *Service) DeletePrefix(ctx context.Context, target PrefixTarget) error {
	return s.client.DeletePrefix(ctx, target.PrefixID, target.PrefixRoot)
}

func (s *Service) ResetPrefix(ctx context.Context, target PrefixTarget) error {
	return s.client.ResetPrefix(ctx, target.PrefixID, target.PrefixRoot)
}

func (s *Service) Prepare(ctx context.Context, req PrepareRequest) (json.RawMessage, error) {
	return s.client.Prepare(ctx, req)
}

// Launch launches a game and waits until the session finishes, returning its summary.
// Live session events can be observed concurrently via Client.OnEvent and forwarded
// to pages with mygo.NewEvent[umeshu.SessionEvent].
func (s *Service) Launch(ctx context.Context, req LaunchRequest) (SessionResult, error) {
	sess, err := s.client.Launch(ctx, req)
	if err != nil {
		return SessionResult{}, err
	}
	return sess.Wait(ctx)
}

// LiveSettingsRequest targets a running session with a live settings patch.
type LiveSettingsRequest struct {
	SessionID string            `json:"session_id"`
	Patch     LiveSettingsPatch `json:"patch"`
}

func (s *Service) UpdateLiveSettings(ctx context.Context, req LiveSettingsRequest) error {
	return s.client.UpdateLiveSettings(ctx, req.SessionID, req.Patch)
}

func (s *Service) Stop(ctx context.Context, sessionID string) error {
	return s.client.Stop(ctx, sessionID)
}
