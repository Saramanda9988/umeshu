/**
 * TypeScript frontend client for the Umeshu MyGo plugin.
 *
 * Register the Go service in your MyGo app before calling `mygo.App.Run()`:
 *
 * ```go
 * client := umeshu.New(umeshu.Options{...})
 * mygo.Use(mygo.Plugin{
 *     Name:    umeshu.PluginID,
 *     Service: umeshu.NewService(client),
 * })
 * ```
 *
 * Then call Umeshu from any trusted webview page:
 *
 * ```ts
 * import { isSupported, detect, plan, launch } from '@umeshu/mygo'
 * ```
 */
import { call } from 'mygo-runtime'

export type JsonValue = unknown
export type JsonObject = Record<string, unknown>

export interface ComponentStatus {
  kind: string
  installed: boolean
  version?: string | null
  path?: string | null
  detail?: string | null
}

export interface BackendReadiness {
  ready_for_x86: boolean
  ready_for_x64: boolean
  missing_for_x86: string[]
  missing_for_x64: string[]
  components: ComponentStatus[]
}

export interface BackendInfo {
  backend_id: string
  display_name?: string
  version?: string
  protocol_version?: number
  platform?: string
  host_arch?: string
  wine_binary?: string | null
  wineserver_binary?: string | null
  wine_version?: string | null
  ready?: boolean
  missing_components?: string[]
  supported_guest_archs?: string[]
  readiness?: BackendReadiness | null
}

export interface GameFacts extends JsonObject {
  schema_version?: number
  arch: string
  engine: string
  primary_executable: string
  detected_locale: string
  recommended_graphics: string
  missing_runtime_dlls?: string[]
}

export const ScalingModeId = { fit: 0, integer: 1, stretch: 2, fill: 3 } as const
export type ScalingMode = keyof typeof ScalingModeId

export interface GameSettings extends JsonObject {
  windows_version?: string | null
  scaling?: ScalingMode | (string & {})
}

export type LaunchOverrides = JsonObject & Pick<GameSettings, 'windows_version' | 'scaling'>

export interface PlanRequest {
  game_dir?: string
  facts?: JsonObject
  facts_file?: string
  settings?: GameSettings
  settings_file?: string
  caps?: JsonObject
  caps_file?: string
  overrides?: LaunchOverrides
  overrides_file?: string
  plan_file?: string
}

export interface InstallComponentRequest {
  kind: string
  path: string
  sha256?: string
  version?: string
}

export interface PrefixInfo {
  prefix_id: string
  dir: string
  size_bytes: number
  last_modified_ms: number
  initialized: boolean
  save_dirs: string[]
}

export interface PrefixTarget {
  prefix_id: string
  prefix_root?: string
}

export interface PrepareRequest {
  game_dir: string
  prefix_root?: string
  plan?: JsonObject
  plan_file?: string
  dry_run?: boolean
}

export interface LaunchRequest {
  title: string
  game_dir: string
  session_id?: string
  prefix_root?: string
  plan?: JsonObject
  plan_file?: string
  settings?: GameSettings
  overrides?: LaunchOverrides
  overrides_file?: string
  log_dir?: string
  skip_prepare?: boolean
  dry_run?: boolean
  show_overlay?: boolean
}

export interface LiveSettingsPatch {
  frame_rate_cap?: number
  scaling?: ScalingMode | (string & {})
  touch_mode?: 'direct' | 'trackpad' | (string & {})
  fast_forward_mode?: 'hold' | 'toggle' | (string & {})
}

export interface SessionResult {
  diagnostics?: Record<string, unknown>
  session_id: string
  title?: string
  exit_code?: number | null
  signal?: number | null
  stopped?: boolean
  abnormal: boolean
  log_dir?: string
  report?: string
  summary?: string
}

export interface SessionEvent {
  diagnostics?: Record<string, unknown>
  type: 'lifecycle' | 'frame' | 'fps_updated' | 'control_error' | 'exit'
  session_id: string
  state?: 'idle' | 'preparing' | 'running' | 'exited' | 'failed'
  message?: string
  wine_pid?: number | null
  prefix_dir?: string
  log_dir?: string
  fps?: number | null
  frame?: number
  width?: number
  height?: number
  content_width?: number
  content_height?: number
  scaling?: string
  result?: SessionResult | null
}

const PREFIX = 'plugin:umeshu.'

export const isSupported = (): Promise<boolean> =>
  call<boolean>(`${PREFIX}IsSupported`)

export const backendInfo = (): Promise<BackendInfo> =>
  call<BackendInfo>(`${PREFIX}BackendInfo`)

export const deviceCaps = (): Promise<JsonObject> =>
  call<JsonObject>(`${PREFIX}DeviceCaps`)

export const settingsSchema = (): Promise<JsonObject> =>
  call<JsonObject>(`${PREFIX}SettingsSchema`)

export const detect = async (gameDir: string): Promise<GameFacts> => {
  const facts = await call<GameFacts>(`${PREFIX}Detect`, gameDir)
  return { ...facts, missing_runtime_dlls: facts.missing_runtime_dlls ?? [] }
}

export const plan = (req: PlanRequest): Promise<JsonObject> =>
  call<JsonObject>(`${PREFIX}Plan`, req)

export const validatePlan = (planObj: JsonObject): Promise<void> =>
  call<void>(`${PREFIX}ValidatePlan`, planObj)

export const installComponentFile = (
  req: InstallComponentRequest
): Promise<ComponentStatus> =>
  call<ComponentStatus>(`${PREFIX}InstallComponentFile`, req)

export const installComponentZip = (
  req: InstallComponentRequest
): Promise<ComponentStatus> =>
  call<ComponentStatus>(`${PREFIX}InstallComponentZip`, req)

export const removeComponent = (kind: string): Promise<void> =>
  call<void>(`${PREFIX}RemoveComponent`, kind)

export const listPrefixes = (prefixRoot = ''): Promise<PrefixInfo[]> =>
  call<PrefixInfo[]>(`${PREFIX}ListPrefixes`, prefixRoot)

export const getPrefix = (target: PrefixTarget): Promise<PrefixInfo> =>
  call<PrefixInfo>(`${PREFIX}GetPrefix`, target)

export const discoverSaveDirs = (target: PrefixTarget): Promise<string[]> =>
  call<string[]>(`${PREFIX}DiscoverSaveDirs`, target)

export const deletePrefix = (target: PrefixTarget): Promise<void> =>
  call<void>(`${PREFIX}DeletePrefix`, target)

export const resetPrefix = (target: PrefixTarget): Promise<void> =>
  call<void>(`${PREFIX}ResetPrefix`, target)

export const prepare = (req: PrepareRequest): Promise<JsonObject> =>
  call<JsonObject>(`${PREFIX}Prepare`, req)

export const launch = (req: LaunchRequest): Promise<SessionResult> =>
  call<SessionResult>(`${PREFIX}Launch`, req)

export const updateLiveSettings = (
  sessionId: string,
  patch: LiveSettingsPatch
): Promise<void> =>
  call<void>(`${PREFIX}UpdateLiveSettings`, {
    session_id: sessionId,
    patch,
  })

export const stop = (sessionId: string): Promise<void> =>
  call<void>(`${PREFIX}Stop`, sessionId)
