import Foundation

/// What the app and its network service say to each other over XPC (ADR 0020, decision 11).
///
/// The service is the only GeometryView process on a Mac that may make network connections. It
/// joins the launcher on this computer as a viewer, and relays the launcher's requests to the app
/// and the app's answers and events back, as text it never reads. It never parses a model.
@objc protocol NetworkService {
    /// Joins the launcher named in the run folder's run.json (nil: ~/.geometryview), as a viewer
    /// of `version`. Replies nil once joined, or why it could not.
    func join(folder: String?, version: String, reply: @escaping @Sendable (String?) -> Void)
    /// Sends the launcher one message: an answer or an event.
    func send(_ text: String)
    /// Leaves the launcher.
    func leave()
}

/// What the service tells the app.
@objc protocol NetworkViewer {
    /// A request from the launcher.
    func received(_ text: String)
    /// The launcher went, or the connection failed: why.
    func left(_ reason: String)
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
