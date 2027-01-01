export type JsonObject = Record<string, unknown>

export type UmeshuErrorCode =
  | 'unsupported'
  | 'invalid_argument'
  | 'not_found'
  | 'session_not_active'
  | 'internal_error'

export type UmeshuComponentKind =
  | 'wine-pe'
  | 'fex-wow64'
  | 'fex-arm64ec'
  | 'dxvk-x86'
  | 'dxvk-x86-native'
  | 'dxvk-x64'
  | 'dxvk-arm64ec'
  | 'cnc-ddraw'
  | 'turnip'
  | 'midi-soundfont'

export const UmeshuScalingModeId = { fit: 0, integer: 1, stretch: 2, fill: 3 } as const
export type UmeshuScalingMode = keyof typeof UmeshuScalingModeId
export type UmeshuTouchMode = 'direct' | 'trackpad'
export type UmeshuFastForwardMode = 'hold' | 'toggle'

export type UmeshuSessionState =
  | 'idle'
  | 'preparing'
  | 'running'
  | 'exited'
  | 'failed'

export interface UmeshuGameSettings {
  windowsVersion?: string | null
  scaling?: UmeshuScalingMode
}

/** Encode settings for the settingsJson argument of plan or launch. */
export function encodeGameSettings(settings: UmeshuGameSettings): string {
  return JSON.stringify({
    windows_version: settings.windowsVersion ?? undefined,
    scaling: settings.scaling,
  })
}

export interface UmeshuLaunchRequest {
  title: string
  gameDir: string
  sessionId?: string
  planJson?: string
  settingsJson?: string
  overridesJson?: string
  showOverlay?: boolean
}

export interface UmeshuLiveSettingsPatch {
  frameRateCap?: number
  scaling?: UmeshuScalingMode | (string & {})
  touchMode?: UmeshuTouchMode | (string & {})
  fastForwardMode?: UmeshuFastForwardMode | (string & {})
}

export interface UmeshuComponentStatus {
  kind: string
  installed: boolean
  version: string | null
  path: string | null
  detail: string | null
}

export interface UmeshuBackendInfo {
  readyForX86: boolean
  readyForX64: boolean
  missingForX86: string[]
  missingForX64: string[]
  components: UmeshuComponentStatus[]
  raw: JsonObject
}

export interface UmeshuGameFacts {
  arch: string
  engine: string
  primaryExecutable: string
  detectedLocale: string
  recommendedGraphics: string
  missingRuntimeDlls: string[]
  rawJson: string
}

export interface UmeshuPrefixInfo {
  prefixId: string
  dir: string
  initialized: boolean
  sizeBytes: number
  lastModified: Date
  saveDirs: string[]
}

export interface UmeshuSessionResult {
  diagnostics?: JsonObject
  sessionId: string
  title: string
  summary: string
  exitCode: number | null
  abnormal: boolean
  logDir: string | null
}

export interface UmeshuLifecycleEvent {
  diagnostics?: JsonObject
  type: 'lifecycle'
  sessionId: string
  state: UmeshuSessionState
  message: string | null
  winePid: number | null
}

export interface UmeshuFrameEvent {
  type: 'frame'
  sessionId: string
  frame: number
  width: number
  height: number
  contentWidth: number
  contentHeight: number
  scaling: string
}

export interface UmeshuExitEvent {
  type: 'exit'
  sessionId: string
  result: UmeshuSessionResult
}

export type UmeshuSessionEvent =
  | UmeshuLifecycleEvent
  | UmeshuFrameEvent
  | UmeshuExitEvent

export class UmeshuError extends Error {
  readonly code: UmeshuErrorCode

  constructor(code: UmeshuErrorCode, message: string) {
    super(message)
    this.name = 'UmeshuError'
    this.code = code
  }
}

const KNOWN_CODES: ReadonlySet<string> = new Set<UmeshuErrorCode>([
  'unsupported',
  'invalid_argument',
  'not_found',
  'session_not_active',
  'internal_error',
])

const ERROR_PATTERN = /^umeshu:([a-z_]+):([\s\S]*)$/

export function toUmeshuError(error: unknown): UmeshuError {
  if (error instanceof UmeshuError) return error
  const rawMessage =
    error instanceof Error
      ? error.message
      : typeof error === 'string'
        ? error
        : String(error)
  const match = ERROR_PATTERN.exec(rawMessage)
  if (match) {
    const [, candidateCode, detail] = match
    const code: UmeshuErrorCode = KNOWN_CODES.has(candidateCode)
      ? (candidateCode as UmeshuErrorCode)
      : 'internal_error'
    return new UmeshuError(code, detail || candidateCode)
  }
  const maybeCode =
    typeof error === 'object' && error !== null && 'code' in error
      ? String((error as { code?: unknown }).code)
      : ''
  if (KNOWN_CODES.has(maybeCode)) {
    return new UmeshuError(maybeCode as UmeshuErrorCode, rawMessage || maybeCode)
  }
  return new UmeshuError('internal_error', rawMessage || 'internal_error')
}

export function serializeLaunchRequest(
  request: UmeshuLaunchRequest
): JsonObject {
  const payload: JsonObject = {
    title: request.title,
    game_dir: request.gameDir,
    show_overlay: request.showOverlay ?? false,
  }
  if (request.sessionId !== undefined) payload.session_id = request.sessionId
  if (request.planJson !== undefined) payload.plan_json = request.planJson
  if (request.settingsJson !== undefined) {
    payload.settings_json = request.settingsJson
  }
  if (request.overridesJson !== undefined) {
    payload.overrides_json = request.overridesJson
  }
  return payload
}

export function parseComponentStatus(json: JsonObject): UmeshuComponentStatus {
  return {
    kind: String(json.kind),
    installed: Boolean(json.installed),
    version: typeof json.version === 'string' ? json.version : null,
    path: typeof json.path === 'string' ? json.path : null,
    detail: typeof json.detail === 'string' ? json.detail : null,
  }
}

export function parseBackendInfo(json: JsonObject): UmeshuBackendInfo {
  const readiness = json.readiness as JsonObject
  return {
    readyForX86: Boolean(readiness.ready_for_x86),
    readyForX64: Boolean(readiness.ready_for_x64),
    missingForX86: (readiness.missing_for_x86 as unknown[]).map(String),
    missingForX64: (readiness.missing_for_x64 as unknown[]).map(String),
    components: (readiness.components as JsonObject[]).map(
      parseComponentStatus
    ),
    raw: json,
  }
}

export function parseGameFacts(
  json: JsonObject,
  rawJson?: string
): UmeshuGameFacts {
  return {
    arch: String(json.arch),
    engine: String(json.engine),
    primaryExecutable: String(json.primary_executable),
    detectedLocale: String(json.detected_locale),
    recommendedGraphics: String(json.recommended_graphics),
    missingRuntimeDlls: ((json.missing_runtime_dlls ?? []) as unknown[]).map(String),
    rawJson: rawJson ?? JSON.stringify(json),
  }
}

export function parsePrefixInfo(json: JsonObject): UmeshuPrefixInfo {
  return {
    prefixId: String(json.prefix_id),
    dir: String(json.dir),
    initialized: Boolean(json.initialized),
    sizeBytes: Number(json.size_bytes),
    lastModified: new Date(Number(json.last_modified_ms)),
    saveDirs: (json.save_dirs as unknown[]).map(String),
  }
}

function diagnosticFields(json: JsonObject): { diagnostics?: JsonObject } {
  const value = json.diagnostics
  return value && typeof value === 'object' && !Array.isArray(value)
    ? { diagnostics: value as JsonObject }
    : {}
}

export function parseSessionResult(json: JsonObject): UmeshuSessionResult {
  return {
    sessionId: String(json.session_id),
    title: String(json.title),
    summary: String(json.summary),
    exitCode: typeof json.exit_code === 'number' ? json.exit_code : null,
    abnormal: Boolean(json.abnormal),
    ...diagnosticFields(json),
    logDir: typeof json.log_dir === 'string' ? json.log_dir : null,
  }
}

const VALID_STATES: ReadonlySet<string> = new Set<UmeshuSessionState>([
  'idle',
  'preparing',
  'running',
  'exited',
  'failed',
])

/**
 * Parses a host event JSON object. Returns `null` for event types introduced
 * by newer native hosts so older clients remain forward-compatible.
 */
export function parseSessionEvent(json: JsonObject): UmeshuSessionEvent | null {
  const type = json.type
  if (type === 'lifecycle') {
    const state = String(json.state)
    if (!VALID_STATES.has(state)) return null
    return {
      type: 'lifecycle',
      ...diagnosticFields(json),
      sessionId: String(json.session_id),
      state: state as UmeshuSessionState,
      message: typeof json.message === 'string' ? json.message : null,
      winePid: typeof json.wine_pid === 'number' ? json.wine_pid : null,
    }
  }
  if (type === 'frame') {
    return {
      type: 'frame',
      sessionId: String(json.session_id),
      frame: Number(json.frame),
      width: Number(json.width),
      height: Number(json.height),
      contentWidth: Number(json.content_width),
      contentHeight: Number(json.content_height),
      scaling: String(json.scaling),
    }
  }
  if (type === 'exit') {
    return {
      type: 'exit',
      sessionId: String(json.session_id),
      result: parseSessionResult(json.result as JsonObject),
    }
  }
  return null
}
