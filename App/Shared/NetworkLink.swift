import Foundation

/// What the app and its network service say to each other over XPC (ADR 0020, decision 11).
///
/// The service joins the launcher on this computer as a viewer, and relays the launcher's requests
/// to the app and the app's answers and events back, as text it never reads. It never parses a
/// model. The launcher's token, in run.json, stays in it: the app never has it.
@objc protocol NetworkService {
    /// Joins the launcher named in the run folder's run.json (nil: ~/.geometryview), as a viewer
    /// of `version`. Replies nil once joined, or why it could not.
    func join(folder: String?, version: String, reply: @escaping @Sendable (String?) -> Void)
    /// Sends the launcher one message: an answer or an event.
    func send(_ text: String)
    /// Leaves the launcher.
    func leave()
    /// Watches the run folder's run.json (nil: ~/.geometryview): while no launcher is joined, the
    /// app is told each time it appears or changes, as a launcher starts (0.12).
    func watch(folder: String?)
    /// Fetches for an extension inside the app (ADR 0023, X5): `request` is JSON, `{url, method,
    /// headers: [[name, value]], body (base64 or null), origins, own}`; the reply is JSON, `{status,
    /// statusText, headers, body (base64)}` or `{error}`. Only to an origin of `origins` (https,
    /// or http on this computer), and to one on this computer or its network only if `own`, a
    /// package the person added from a folder of their own; without cookies, following no redirect.
    func fetch(_ request: String, reply: @escaping @Sendable (String) -> Void)
    /// Opens an extension's session to the launcher's hub, while joined (ADR 0023, X5): the
    /// extensions inside the app are the hub's, as its programs are. Its first message is its
    /// hello, which the service gives the token; what the hub says comes back by `session`.
    func openSession(_ session: Int)
    /// Sends an extension's session one message.
    func sendSession(_ session: Int, _ text: String)
    /// Closes an extension's session.
    func closeSession(_ session: Int)
}

/// What the service tells the app.
@objc protocol NetworkViewer {
    /// A request from the launcher.
    func received(_ text: String)
    /// The launcher went, or the connection failed: why.
    func left(_ reason: String)
    /// A message to an extension's session, from the launcher's hub.
    func sessionReceived(_ session: Int, _ text: String)
    /// An extension's session closed.
    func sessionClosed(_ session: Int)
    /// A launcher's run.json appeared or changed while none was joined: one may have started.
    func launcherStarted()
}

enum NetworkLink {
    static let serviceName = "com.aalok.geometryview.network"

    static func interface() -> NSXPCInterface {
        NSXPCInterface(with: NetworkService.self)
    }

    static func viewerInterface() -> NSXPCInterface {
        NSXPCInterface(with: NetworkViewer.self)
    }
}
