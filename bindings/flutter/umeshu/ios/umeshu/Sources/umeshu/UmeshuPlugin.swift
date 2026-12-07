import Flutter

public final class UmeshuPlugin: NSObject, FlutterPlugin, UmeshuHostApi {
  public static func register(with registrar: FlutterPluginRegistrar) {
    UmeshuHostApiSetup.setUp(binaryMessenger: registrar.messenger(), api: UmeshuPlugin())
  }

  private var unsupported: PigeonError {
    PigeonError(code: "unsupported", message: "Umeshu requires Android.", details: nil)
  }

  func isSupported() async throws -> Bool {
    return false
  }

  func backendInfo() async throws -> String {
    throw unsupported
  }

  func deviceCaps() async throws -> String {
    throw unsupported
  }

  func settingsSchema() async throws -> String {
    throw unsupported
  }

  func detect(gameDir: String) async throws -> String {
    throw unsupported
  }

  func plan(factsJson: String, settingsJson: String?, overridesJson: String?) async throws -> String {
    throw unsupported
  }

  func validatePlan(planJson: String) async throws {
    throw unsupported
  }

  func installComponentFile(kind: String, path: String, sha256: String?, version: String?) async throws -> String {
    throw unsupported
  }

  func installComponentZip(kind: String, path: String, sha256: String?, version: String?) async throws -> String {
    throw unsupported
  }

  func removeComponent(kind: String) async throws {
    throw unsupported
  }

  func listPrefixes() async throws -> String {
    throw unsupported
  }

  func deletePrefix(prefixId: String) async throws {
    throw unsupported
  }

  func resetPrefix(prefixId: String) async throws {
    throw unsupported
  }

  func launch(requestJson: String) async throws -> String {
    throw unsupported
  }

  func updateLiveSettings(sessionId: String, patchJson: String) async throws {
    throw unsupported
  }

  func stop(sessionId: String) async throws {
    throw unsupported
  }
}
