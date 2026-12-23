import Foundation

final class UmeshuPlugin: MyGoPlugin {
    func call(_ method: String, _ args: [String: Any], _ reply: @escaping PluginReply) {
        if method == "isSupported" {
            reply(.success(["supported": false]))
            return
        }
        reply(.failure(PluginFailure("unsupported", "Umeshu requires Android.")))
    }
}
