import Foundation

/// GeometryView's network service: the only GeometryView process on a Mac that may make network
/// connections (ADR 0020, decision 11). It holds com.apple.security.network.client and may read
/// ~/.geometryview, nothing else; the app, the importer and the OCCT workers stay offline.
///
/// It joins the launcher on this computer (127.0.0.1 only) as a viewer, with the token in the
/// launcher's run.json, and relays text between the launcher and the app. It reads nothing it
/// relays, and never parses a model.
final class Link: NSObject, NetworkService, URLSessionWebSocketDelegate, @unchecked Sendable {
    private let connection: NSXPCConnection
    private let queue = DispatchQueue(label: "geo.network")
    private var session: URLSession?
    private var task: URLSessionWebSocketTask?

    init(_ connection: NSXPCConnection) {
        self.connection = connection
    }

    private var viewer: NetworkViewer? {
        connection.remoteObjectProxyWithErrorHandler { _ in } as? NetworkViewer
    }

    func join(folder: String?, version: String, reply: @escaping @Sendable (String?) -> Void) {
        queue.async { [self] in
            leaveNow()
            let home = folder.map { URL(fileURLWithPath: $0) } ?? Self.home()
            let run = home.appendingPathComponent("run.json")
            guard let data = try? Data(contentsOf: run, options: .uncached), data.count < 4096,
                let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                let port = object["port"] as? Int, (1...65535).contains(port),
                let token = object["token"] as? String, !token.isEmpty, token.count <= 256
            else {
                reply(
                    "GeometryView isn't running on this computer: start it with npx geometryview."
                )
                return
            }
            let delegateQueue = OperationQueue()
            delegateQueue.underlyingQueue = queue
            delegateQueue.maxConcurrentOperationCount = 1
            let configuration = URLSessionConfiguration.ephemeral
            configuration.connectionProxyDictionary = [:]
            let session = URLSession(
                configuration: configuration,
                delegate: self,
                delegateQueue: delegateQueue
            )
            let task = session.webSocketTask(with: URL(string: "ws://127.0.0.1:\(port)/viewer")!)
            task.maximumMessageSize = 64 << 20
            self.session = session
            self.task = task
            task.resume()
            let hello: [String: Any] = [
                "jsonrpc": "2.0", "id": 0, "method": "hello",
                "params": ["token": token, "viewer": ["surface": "mac", "version": version]],
            ]
            let text = String(
                decoding: try! JSONSerialization.data(withJSONObject: hello),
                as: UTF8.self
            )
            task.send(.string(text)) { error in
                reply(error.map { "Could not reach GeometryView: \($0.localizedDescription)" })
            }
            receive(task)
        }
    }

    func send(_ text: String) {
        queue.async { [self] in
            task?.send(.string(text)) { _ in }
        }
    }

    func leave() {
        queue.async { [self] in leaveNow() }
    }

    private func leaveNow() {
        task?.cancel(with: .normalClosure, reason: nil)
        task = nil
        session?.invalidateAndCancel()
        session = nil
    }

    private func receive(_ task: URLSessionWebSocketTask) {
        task.receive { [self] result in
            guard task === self.task else { return }
            switch result {
            case .success(.string(let text)):
                viewer?.received(text)
                receive(task)
            case .success:
                receive(task)
            case .failure(let error):
                leaveNow()
                viewer?.left(error.localizedDescription)
            }
        }
    }

    // The person's own home, which the sandbox lets this read the run folder of, not the
    // container's.
    private static func home() -> URL {
        guard let entry = getpwuid(getuid()), let directory = entry.pointee.pw_dir else {
            return URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent(".geometryview")
        }
        return URL(fileURLWithPath: String(cString: directory)).appendingPathComponent(
            ".geometryview"
        )
    }
}

final class Listener: NSObject, NSXPCListenerDelegate {
    func listener(_ listener: NSXPCListener, shouldAcceptNewConnection connection: NSXPCConnection)
        -> Bool
    {
        let link = Link(connection)
        connection.exportedInterface = NetworkLink.interface()
        connection.exportedObject = link
        connection.remoteObjectInterface = NetworkLink.viewerInterface()
        connection.invalidationHandler = { link.leave() }
        connection.resume()
        return true
    }
}

let delegate = Listener()
let listener = NSXPCListener.service()
listener.delegate = delegate
listener.resume()
