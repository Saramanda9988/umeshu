import Foundation
import NitroModules

private struct UmeshuUnsupportedError: LocalizedError {
  var errorDescription: String? {
    "umeshu:unsupported:Umeshu requires Android."
  }
}

final class HybridUmeshuHost: HybridUmeshuHostSpec {
  private func unsupported<T>() -> Promise<T> {
    return Promise.rejected(withError: UmeshuUnsupportedError())
  }

  func isSupported() throws -> Promise<Bool> {
    return Promise.resolved(withResult: false)
  }

  func backendInfo() throws -> Promise<String> {
    return unsupported()
  }

  func deviceCaps() throws -> Promise<String> {
    return unsupported()
  }

  func settingsSchema() throws -> Promise<String> {
    return unsupported()
  }

  func detect(gameDir: String) throws -> Promise<String> {
    return unsupported()
  }

  func plan(factsJson: String, settingsJson: String?, overridesJson: String?) throws -> Promise<String> {
    return unsupported()
  }

  func validatePlan(planJson: String) throws -> Promise<Void> {
    return unsupported()
  }

  func installComponentFile(kind: String, path: String, sha256: String?, version: String?) throws -> Promise<String> {
    return unsupported()
  }

  func installComponentZip(kind: String, path: String, sha256: String?, version: String?) throws -> Promise<String> {
    return unsupported()
  }

  func removeComponent(kind: String) throws -> Promise<Void> {
    return unsupported()
  }

  func listPrefixes() throws -> Promise<String> {
    return unsupported()
  }

  func deletePrefix(prefixId: String) throws -> Promise<Void> {
    return unsupported()
  }

  func resetPrefix(prefixId: String) throws -> Promise<Void> {
    return unsupported()
  }

  func launch(requestJson: String) throws -> Promise<String> {
    return unsupported()
  }

  func updateLiveSettings(sessionId: String, patchJson: String) throws -> Promise<Void> {
    return unsupported()
  }

  func stop(sessionId: String) throws -> Promise<Void> {
    return unsupported()
  }

  func setEventListener(callback: ((_ eventJson: String) -> Void)?) throws -> Void {
    // iOS has no Umeshu runtime; no session events are emitted.
  }
}
