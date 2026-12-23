import type { UmeshuHost } from './specs/UmeshuHost.nitro'
import {
  type JsonObject,
  type UmeshuBackendInfo,
  type UmeshuComponentStatus,
  type UmeshuGameFacts,
  type UmeshuLaunchRequest,
  type UmeshuLiveSettingsPatch,
  type UmeshuPrefixInfo,
  type UmeshuSessionEvent,
  type UmeshuSessionResult,
  UmeshuError,
  parseBackendInfo,
  parseComponentStatus,
  parseGameFacts,
  parsePrefixInfo,
  parseSessionEvent,
  parseSessionResult,
  serializeLaunchRequest,
  toUmeshuError,
} from './models'

export type { UmeshuHost } from './specs/UmeshuHost.nitro'
export * from './models'

export type UmeshuHostLike = Pick<
  UmeshuHost,
  | 'isSupported'
  | 'backendInfo'
  | 'deviceCaps'
  | 'settingsSchema'
  | 'detect'
  | 'plan'
  | 'validatePlan'
  | 'installComponentFile'
  | 'installComponentZip'
  | 'removeComponent'
  | 'listPrefixes'
  | 'deletePrefix'
  | 'resetPrefix'
  | 'launch'
  | 'updateLiveSettings'
  | 'stop'
  | 'setEventListener'
>

export interface UmeshuPlanOptions {
  factsJson: string
  settingsJson?: string
  overridesJson?: string
}

export interface UmeshuInstallComponentOptions {
  sha256?: string
  version?: string
}

export type UmeshuEventListener = (event: UmeshuSessionEvent) => void

function parseObject(json: string): JsonObject {
  return JSON.parse(json) as JsonObject
}

declare const require: (id: string) => unknown

function createDefaultHost(): UmeshuHost | null {
  try {
    // Lazy require avoids loading react-native-nitro-modules in non-RN environments (e.g. Node tests).
    const { NitroModules } = require('react-native-nitro-modules') as typeof import('react-native-nitro-modules')
    return NitroModules.createHybridObject<UmeshuHost>('UmeshuHost')
  } catch {
    return null
  }
}

export class Umeshu {
  private static _instance: Umeshu | null = null

  static get instance(): Umeshu {
    if (!Umeshu._instance) {
      Umeshu._instance = new Umeshu()
    }
    return Umeshu._instance
  }

  private _host: UmeshuHostLike | null
  private _hostResolved: boolean
  private readonly _listeners = new Set<UmeshuEventListener>()
  private _nativeListenerBound = false

  constructor(host?: UmeshuHostLike) {
    if (host !== undefined) {
      this._host = host
      this._hostResolved = true
    } else {
      this._host = null
      this._hostResolved = false
    }
  }

  private resolveHost(): UmeshuHostLike | null {
    if (!this._hostResolved) {
      this._host = createDefaultHost()
      this._hostResolved = true
    }
    return this._host
  }

  private requireHost(): UmeshuHostLike {
    const host = this.resolveHost()
    if (!host) {
      throw new UmeshuError('unsupported', 'Umeshu requires Android.')
    }
    return host
  }

  private async call<T>(invoke: (host: UmeshuHostLike) => Promise<T>): Promise<T> {
    const host = this.requireHost()
    try {
      return await invoke(host)
    } catch (error) {
      throw toUmeshuError(error)
    }
  }

  /**
   * Subscribes to lifecycle, frame, and exit events emitted by the active
   * Android game session. Returns an unsubscribe function.
   */
  addEventListener(listener: UmeshuEventListener): () => void {
    this._listeners.add(listener)
    if (!this._nativeListenerBound) {
      const host = this.resolveHost()
      if (host) {
        this._nativeListenerBound = true
        host.setEventListener((eventJson: string) => {
          let event: UmeshuSessionEvent | null = null
          try {
            event = parseSessionEvent(parseObject(eventJson))
          } catch {
            return
          }
          if (!event) return
          for (const subscriber of this._listeners) {
            subscriber(event)
          }
        })
      }
    }
    return () => {
      this._listeners.delete(listener)
      if (this._listeners.size === 0 && this._nativeListenerBound) {
        this._nativeListenerBound = false
        this.resolveHost()?.setEventListener(undefined)
      }
    }
  }

  async isSupported(): Promise<boolean> {
    const host = this.resolveHost()
    if (!host) return false
    try {
      return await host.isSupported()
    } catch (error) {
      throw toUmeshuError(error)
    }
  }

  async backendInfo(): Promise<UmeshuBackendInfo> {
    return parseBackendInfo(parseObject(await this.call((h) => h.backendInfo())))
  }

  async deviceCaps(): Promise<JsonObject> {
    return parseObject(await this.call((h) => h.deviceCaps()))
  }

  async settingsSchema(): Promise<JsonObject> {
    return parseObject(await this.call((h) => h.settingsSchema()))
  }

  async detect(gameDir: string): Promise<UmeshuGameFacts> {
    const json = await this.call((h) => h.detect(gameDir))
    return parseGameFacts(parseObject(json), json)
  }

  async plan(options: UmeshuPlanOptions): Promise<string> {
    return this.call((h) =>
      h.plan(options.factsJson, options.settingsJson, options.overridesJson)
    )
  }

  async validatePlan(planJson: string): Promise<void> {
    await this.call((h) => h.validatePlan(planJson))
  }

  async installComponentFile(
    kind: string,
    path: string,
    options?: UmeshuInstallComponentOptions
  ): Promise<UmeshuComponentStatus> {
    const json = await this.call((h) =>
      h.installComponentFile(kind, path, options?.sha256, options?.version)
    )
    return parseComponentStatus(parseObject(json))
  }

  async installComponentZip(
    kind: string,
    path: string,
    options?: UmeshuInstallComponentOptions
  ): Promise<UmeshuComponentStatus> {
    const json = await this.call((h) =>
      h.installComponentZip(kind, path, options?.sha256, options?.version)
    )
    return parseComponentStatus(parseObject(json))
  }

  async removeComponent(kind: string): Promise<void> {
    await this.call((h) => h.removeComponent(kind))
  }

  async listPrefixes(): Promise<UmeshuPrefixInfo[]> {
    const raw = JSON.parse(await this.call((h) => h.listPrefixes())) as JsonObject[]
    return raw.map(parsePrefixInfo)
  }

  async deletePrefix(prefixId: string): Promise<void> {
    await this.call((h) => h.deletePrefix(prefixId))
  }

  async resetPrefix(prefixId: string): Promise<void> {
    await this.call((h) => h.resetPrefix(prefixId))
  }

  /**
   * Opens the Android `UmeshuGameActivity` and resolves with the session result
   * when the activity finishes.
   */
  async launch(request: UmeshuLaunchRequest): Promise<UmeshuSessionResult> {
    const payload = JSON.stringify(serializeLaunchRequest(request))
    const raw = await this.call((h) => h.launch(payload))
    return parseSessionResult(parseObject(raw))
  }

  async updateLiveSettings(
    sessionId: string,
    patch: UmeshuLiveSettingsPatch
  ): Promise<void> {
    const payload: JsonObject = {}
    if (patch.frameRateCap !== undefined) {
      payload.frame_rate_cap = patch.frameRateCap
    }
    if (patch.scaling !== undefined) payload.scaling = patch.scaling
    if (patch.touchMode !== undefined) payload.touch_mode = patch.touchMode
    if (patch.fastForwardMode !== undefined) {
      payload.fast_forward_mode = patch.fastForwardMode
    }
    await this.call((h) =>
      h.updateLiveSettings(sessionId, JSON.stringify(payload))
    )
  }

  async stop(sessionId: string): Promise<void> {
    await this.call((h) => h.stop(sessionId))
  }
}
