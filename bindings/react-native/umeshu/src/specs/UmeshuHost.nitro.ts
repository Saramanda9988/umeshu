import type { HybridObject } from 'react-native-nitro-modules'

/**
 * Low-level Nitro HybridObject bridging React Native to the Android Umeshu
 * runtime AAR (`io.umeshu:umeshu-runtime`). On iOS, `isSupported()` resolves to
 * `false` and all other calls reject with an `unsupported` error.
 */
export interface UmeshuHost
  extends HybridObject<{ ios: 'swift'; android: 'kotlin' }> {
  isSupported(): Promise<boolean>
  backendInfo(): Promise<string>
  deviceCaps(): Promise<string>
  settingsSchema(): Promise<string>
  detect(gameDir: string): Promise<string>
  plan(
    factsJson: string,
    settingsJson?: string,
    overridesJson?: string
  ): Promise<string>
  validatePlan(planJson: string): Promise<void>
  installComponentFile(
    kind: string,
    path: string,
    sha256?: string,
    version?: string
  ): Promise<string>
  installComponentZip(
    kind: string,
    path: string,
    sha256?: string,
    version?: string
  ): Promise<string>
  removeComponent(kind: string): Promise<void>
  listPrefixes(): Promise<string>
  deletePrefix(prefixId: string): Promise<void>
  resetPrefix(prefixId: string): Promise<void>
  launch(requestJson: string): Promise<string>
  updateLiveSettings(sessionId: string, patchJson: string): Promise<void>
  stop(sessionId: string): Promise<void>
  setEventListener(callback?: (eventJson: string) => void): void
}
