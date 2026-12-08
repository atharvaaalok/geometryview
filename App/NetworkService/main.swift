import CryptoKit
import Foundation

/// GeometryView's network service (ADR 0020, decision 11). It holds
/// com.apple.security.network.client and may read ~/.geometryview/run.json, nothing else. The
/// importer and the OCCT workers stay offline: the helper service starts them (ADR 0023, X5, which
/// gave the app the network, for WebKit).
///
/// It joins the launcher on this computer (127.0.0.1 only) as a viewer, by the token in the
/// launcher's run.json: it sends a challenge, which the launcher answers with its proof of the
/// token and a challenge of its own; only then does it answer with its own proof. The token itself
/// is never sent there. Then it relays text between the launcher and the app. It reads nothing it
/// relays but the hellos, and never parses a model.
final class Link: NSObject, NetworkService, URLSessionWebSocketDelegate, @unchecked Sendable {
    private let connection: NSXPCConnection
    private let queue = DispatchQueue(label: "geo.network")
    private var session: URLSession?
    private var task: URLSessionWebSocketTask?
    /// The launcher joined, once it and the app have proved they hold the token: its port and token.
    private var joinedAt: (port: Int, token: String)?
    /// The launcher being joined, until it has proved it holds the token: what proves it.
    private var joining: (port: Int, token: String, challenge: String, version: String)?
    /// Extensions' sessions to the launcher's hub, and whether each has said its hello.
    private var sessions: [Int: (task: URLSessionWebSocketTask, greeted: Bool)] = [:]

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
            let challenge = Self.challenge()
            joining = (port, token, challenge, version)
            task.resume()
            let hello: [String: Any] = [
                "jsonrpc": "2.0", "id": 0, "method": "hello",
                "params": ["challenge": challenge, "viewer": ["surface": "mac", "version": version]],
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

    /// The run.json watched, and what it was when last looked at: its inode, size and time.
    private var watching: DispatchSourceTimer?
    private var lastSeen: String?

    func watch(folder: String?) {
        queue.async { [self] in
            guard watching == nil else {
                return
            }
            let run = (folder.map { URL(fileURLWithPath: $0) } ?? Self.home())
                .appendingPathComponent("run.json")
            // Looked at every two seconds: a stat, as a launcher writes it once as it starts. The
            // folder may not be there yet, which a watch of it couldn't wait for.
            let timer = DispatchSource.makeTimerSource(queue: queue)
            timer.schedule(deadline: .now(), repeating: .seconds(2), leeway: .milliseconds(500))
            timer.setEventHandler { [weak self] in self?.look(at: run) }
            timer.resume()
            watching = timer
        }
    }

    private func look(at run: URL) {
        var info = stat()
        let seen =
            stat(run.path, &info) == 0
            ? "\(info.st_ino) \(info.st_size) \(info.st_mtimespec.tv_sec).\(info.st_mtimespec.tv_nsec)"
            : nil
        defer { lastSeen = seen }
        guard let seen, seen != lastSeen, task == nil else {
            return
        }
        viewer?.launcherStarted()
    }

    private func leaveNow() {
        // Extensions' sessions go with the link, unsaid: the app, told it left, starts them again
        // on its own hub, which it couldn't if each were said to have closed first.
        for open in sessions.values {
            open.task.cancel(with: .normalClosure, reason: nil)
        }
        sessions = [:]
        joinedAt = nil
        joining = nil
        task?.cancel(with: .normalClosure, reason: nil)
        task = nil
        session?.invalidateAndCancel()
        session = nil
    }

    // MARK: Proving the token

    /// 32 random bytes, in hex.
    private static func challenge() -> String {
        SymmetricKey(size: .bits256).withUnsafeBytes { bytes in
            bytes.map { String(format: "%02x", $0) }.joined()
        }
    }

    /// Proof that `who` holds `token`, for `challenge`, as the launcher makes it (clients.mjs,
    /// proofOf): HMAC-SHA256 under the token, of who and the challenge, in hex.
    static func proof(_ token: String, _ who: String, _ challenge: String) -> String {
        HMAC<SHA256>.authenticationCode(
            for: Data("\(who):\(challenge)".utf8),
            using: SymmetricKey(data: Data(token.utf8))
        ).map { String(format: "%02x", $0) }.joined()
    }

    /// Whether two proofs are the same, in a time that doesn't depend on where they differ.
    private static func same(_ given: String, _ expected: String) -> Bool {
        let a = Array(given.utf8)
        let b = Array(expected.utf8)
        guard a.count == b.count else {
            return false
        }
        return zip(a, b).reduce(0) { $0 | ($1.0 ^ $1.1) } == 0
    }

    /// The launcher's answer to the app's challenge: its proof, which must be right, and its own
    /// challenge, which the app's proof answers. Then the app has joined. Anything else, and it
    /// leaves, the app told why.
    private func answerChallenge(_ text: String, on task: URLSessionWebSocketTask) {
        guard let joining else {
            return
        }
        let message = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any]
        let result = message?["result"] as? [String: Any]
        guard (message?["id"] as? Int) == 0, message?["error"] == nil,
            let proof = result?["proof"] as? String,
            let theirs = result?["challenge"] as? String, !theirs.isEmpty, theirs.count <= 256
        else {
            refuse(
                "GeometryView's launcher here is older than this app, which no longer joins it: "
                    + "update it with npx geometryview@latest, and start it again."
            )
            return
        }
        guard Self.same(proof, Self.proof(joining.token, "launcher", joining.challenge)) else {
            refuse(
                "What answers on port \(joining.port) didn't prove it holds the token in "
                    + "GeometryView's run.json: the app doesn't join it."
            )
            return
        }
        let hello: [String: Any] = [
            "jsonrpc": "2.0", "id": 0, "method": "hello",
            "params": [
                "proof": Self.proof(joining.token, "viewer", theirs),
                "viewer": ["surface": "mac", "version": joining.version],
            ],
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: hello) else {
            refuse("The app couldn't answer the launcher.")
            return
        }
        joinedAt = (joining.port, joining.token)
        self.joining = nil
        task.send(.string(String(decoding: data, as: UTF8.self))) { _ in }
    }

    /// Leaves the launcher being joined, and tells the app why, as the launcher's own refusal
    /// would: the answer to its hello, an error.
    private func refuse(_ why: String) {
        NSLog("GeometryView's network service doesn't join the launcher: %@", why)
        leaveNow()
        let answer: [String: Any] = [
            "jsonrpc": "2.0", "id": 0, "error": ["code": -32001, "message": why],
        ]
        if let data = try? JSONSerialization.data(withJSONObject: answer) {
            viewer?.received(String(decoding: data, as: UTF8.self))
        }
    }

    // MARK: Extensions' sessions

    func openSession(_ id: Int) {
        queue.async { [self] in
            guard let joinedAt, let session, sessions[id] == nil else {
                viewer?.sessionClosed(id)
                return
            }
            let task = session.webSocketTask(
                with: URL(string: "ws://127.0.0.1:\(joinedAt.port)/client")!
            )
            task.maximumMessageSize = 64 << 20
            sessions[id] = (task, false)
            task.resume()
            receive(task, session: id)
        }
    }

    func sendSession(_ id: Int, _ text: String) {
        queue.async { [self] in
            guard let open = sessions[id], let joinedAt else {
                return
            }
            var text = text
            if !open.greeted {
                // Its hello, which the launcher takes with its token: the one message read here.
                guard
                    var hello = (try? JSONSerialization.jsonObject(with: Data(text.utf8)))
                        as? [String: Any],
                    hello["method"] as? String == "hello"
                else {
                    closeNow(id)
                    return
                }
                // The token only for an extension's session, as it says it is: the hub takes it
                // as one, and offers it what an extension inside is offered, no more.
                var params = hello["params"] as? [String: Any] ?? [:]
                if params["inside"] is [String: Any] {
                    params["token"] = joinedAt.token
                }
                hello["params"] = params
                guard let data = try? JSONSerialization.data(withJSONObject: hello) else {
                    closeNow(id)
                    return
                }
                text = String(decoding: data, as: UTF8.self)
                sessions[id]?.greeted = true
            }
            open.task.send(.string(text)) { _ in }
        }
    }

    func closeSession(_ id: Int) {
        queue.async { [self] in
            sessions.removeValue(forKey: id)?.task.cancel(with: .normalClosure, reason: nil)
        }
    }

    private func closeNow(_ id: Int) {
        sessions.removeValue(forKey: id)?.task.cancel(with: .normalClosure, reason: nil)
        viewer?.sessionClosed(id)
    }

    private func receive(_ task: URLSessionWebSocketTask, session id: Int) {
        task.receive { [self] result in
            guard sessions[id]?.task === task else { return }
            switch result {
            case .success(.string(let text)):
                viewer?.sessionReceived(id, text)
                receive(task, session: id)
            case .success:
                receive(task, session: id)
            case .failure:
                closeNow(id)
            }
        }
    }

    private func receive(_ task: URLSessionWebSocketTask) {
        task.receive { [self] result in
            guard task === self.task else { return }
            switch result {
            case .success(.string(let text)) where joining != nil:
                answerChallenge(text, on: task)
                if task === self.task {
                    receive(task)
                }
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

    // MARK: Extensions' fetches

    /// An answer, read as it comes, and a request's body.
    private static let mostFetchBytes = 64 << 20
    /// What an extension's fetch may ask: these methods, and no header a browser keeps for itself.
    private static let fetchMethods: Set<String> = [
        "GET", "HEAD", "POST", "PUT", "PATCH", "DELETE",
    ]
    private static let forbiddenHeaders: Set<String> = [
        "accept-charset", "accept-encoding", "access-control-request-headers",
        "access-control-request-method", "connection", "content-length", "cookie", "cookie2",
        "date",
        "dnt", "expect", "host", "keep-alive", "origin", "referer", "set-cookie", "te", "trailer",
        "transfer-encoding", "upgrade", "via",
    ]
    private let fetchTasks = FetchTasks(most: mostFetchBytes)
    private lazy var fetches: URLSession = {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpCookieAcceptPolicy = .never
        configuration.httpShouldSetCookies = false
        configuration.urlCache = nil
        configuration.timeoutIntervalForRequest = 60
        return URLSession(configuration: configuration, delegate: fetchTasks, delegateQueue: nil)
    }()

    private static func allowedHeader(_ name: String) -> Bool {
        let name = name.lowercased()
        return !forbiddenHeaders.contains(name) && !name.hasPrefix("proxy-")
            && !name.hasPrefix("sec-")
    }

    func fetch(_ request: String, reply: @escaping @Sendable (String) -> Void) {
        let answer = { @Sendable (object: [String: Any]) in
            let data =
                (try? JSONSerialization.data(withJSONObject: object))
                ?? Data(#"{"error": "failed"}"#.utf8)
            reply(String(decoding: data, as: UTF8.self))
        }
        guard
            let object = try? JSONSerialization.jsonObject(with: Data(request.utf8))
                as? [String: Any],
            let text = object["url"] as? String, let url = URL(string: text),
            let origin = Self.origin(of: url),
            (object["origins"] as? [String] ?? []).contains(origin)
        else {
            answer(["error": "fetch: not an origin this extension may reach."])
            return
        }
        // One on this computer or its network only for a package the person added from a folder
        // of their own, or one started by hand, as the page says.
        guard object["own"] as? Bool == true || !Self.local(host: url.host ?? "") else {
            answer([
                "error": "fetch: \(origin) is on this computer or its network: only a package you add "
                    + "from a folder of your own may reach it."
            ])
            return
        }
        let method = (object["method"] as? String ?? "GET").uppercased()
        guard Self.fetchMethods.contains(method) else {
            answer(["error": "fetch: \(method) is not offered."])
            return
        }
        var asked = URLRequest(url: url)
        asked.httpMethod = method
        asked.httpShouldHandleCookies = false
        for pair in object["headers"] as? [[String]] ?? []
        where pair.count == 2 && Self.allowedHeader(pair[0]) {
            asked.addValue(pair[1], forHTTPHeaderField: pair[0])
        }
        if let body = object["body"] as? String {
            guard let bytes = Data(base64Encoded: body), bytes.count <= Self.mostFetchBytes else {
                answer(["error": "fetch: a request's body is 64 MB at most."])
                return
            }
            asked.httpBody = bytes
        }
        fetchTasks.start(fetches.dataTask(with: asked)) { result in
            let response: HTTPURLResponse
            let data: Data
            switch result {
            case .failure(let why):
                answer(["error": "fetch: \(why.text)"])
                return
            case .success(let answered):
                (response, data) = answered
            }
            if (300..<400).contains(response.statusCode) {
                answer([
                    "error": "fetch: it was redirected, which an extension's fetch doesn't follow."
                ])
                return
            }
            let headers = response.allHeaderFields.compactMap { key, value -> [String]? in
                guard let key = key as? String else { return nil }
                return [key, "\(value)"]
            }
            answer([
                "status": response.statusCode,
                "statusText": HTTPURLResponse.localizedString(forStatusCode: response.statusCode),
                "headers": headers, "body": data.base64EncodedString(),
            ])
        }
    }

    // An origin an extension may name: https, or http on this computer.
    private static func origin(of url: URL) -> String? {
        guard let scheme = url.scheme?.lowercased(), let host = url.host?.lowercased() else {
            return nil
        }
        let local = ["localhost", "127.0.0.1", "::1"].contains(host)
        guard scheme == "https" || (scheme == "http" && local) else {
            return nil
        }
        let shown = host.contains(":") ? "[\(host)]" : host
        return url.port.map { "\(scheme)://\(shown):\($0)" } ?? "\(scheme)://\(shown)"
    }

    /// Names only a network of one's own answers, as Web/viewer/api/manifest.js lists them.
    private static let localSuffixes = [
        "localhost", "local", "localdomain", "internal", "intranet", "lan", "home", "home.arpa",
        "corp", "private", "test", "invalid",
    ]

    /// Whether a host is on this computer or a network of its own rather than the internet, as
    /// Web/viewer/api/manifest.js's localOrigin says: a name of one label or under a local suffix;
    /// an IPv4 address that isn't the internet's, in any form a resolver reads (0x7f.1 is
    /// 127.0.0.1); an IPv6 address that isn't, or holds such an IPv4 address. A trailing dot
    /// counts for nothing; anything unreadable counts as local.
    static func local(host given: String) -> Bool {
        var host = given.lowercased()
        if host.hasPrefix("["), host.hasSuffix("]") {
            host = String(host.dropFirst().dropLast())
        }
        while host.hasSuffix(".") {
            host.removeLast()
        }
        if host.isEmpty {
            return true
        }
        if host.contains(":") {
            var address = in6_addr()
            let bare = String(host.split(separator: "%", maxSplits: 1).first ?? "")
            guard inet_pton(AF_INET6, bare, &address) == 1 else {
                return true
            }
            return local(v6: withUnsafeBytes(of: &address) { Array($0) })
        }
        var address = in_addr()
        if inet_aton(host, &address) == 1 {
            let value = UInt32(bigEndian: address.s_addr)
            return local(v4: [UInt8(value >> 24), UInt8(value >> 16 & 0xff), UInt8(value >> 8 & 0xff)])
        }
        if !host.contains(".") {
            return true
        }
        return localSuffixes.contains { host == $0 || host.hasSuffix("." + $0) }
    }

    // An IPv4 address's first three numbers.
    private static func local(v4 numbers: [UInt8]) -> Bool {
        let (a, b, c) = (numbers[0], numbers[1], numbers[2])
        return a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && (64...127).contains(b))
            || (a == 169 && b == 254) || (a == 172 && (16...31).contains(b)) || (a == 192 && b == 168)
            || (a == 192 && b == 0 && (c == 0 || c == 2)) || (a == 192 && b == 88 && c == 99)
            || (a == 198 && (b == 18 || b == 19)) || (a == 198 && b == 51 && c == 100)
            || (a == 203 && b == 0 && c == 113)
    }

    // An IPv6 address's sixteen bytes.
    private static func local(v6 bytes: [UInt8]) -> Bool {
        let group = { (i: Int) in Int(bytes[2 * i]) << 8 | Int(bytes[2 * i + 1]) }
        let zero = { (from: Int, to: Int) in (from..<to).allSatisfy { group($0) == 0 } }
        let holds = { (at: Int) in local(v4: Array(bytes[at..<at + 3])) }
        if zero(0, 6) {
            return true  // unspecified, loopback, and IPv4-compatible
        }
        if zero(0, 5) && group(5) == 0xffff {
            return holds(12)  // IPv4-mapped
        }
        if group(0) == 0x64 && group(1) == 0xff9b {
            return zero(2, 6) ? holds(12) : group(2) == 1  // NAT64, and its local use
        }
        if group(0) == 0x2002 {
            return holds(2)  // 6to4
        }
        if group(0) == 0x100 && zero(1, 4) {
            return true  // discard
        }
        if group(0) == 0x2001 && (group(1) == 0xdb8 || (group(1) == 2 && group(2) == 0)) {
            return true  // documentation, benchmarking
        }
        if group(0) == 0x3fff && group(1) < 0x1000 {
            return true  // documentation
        }
        let first = group(0)
        return first & 0xfe00 == 0xfc00 || first & 0xffc0 == 0xfe80 || first & 0xffc0 == 0xfec0
            || first & 0xff00 == 0xff00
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

struct FetchFailure: Error {
    let text: String
}

/// Each extension fetch's answer as it comes, stopped past the most; and a redirect's own answer
/// handed back, which fetch then refuses.
final class FetchTasks: NSObject, URLSessionDataDelegate, @unchecked Sendable {
    typealias Done = @Sendable (Result<(HTTPURLResponse, Data), FetchFailure>) -> Void
    private let lock = NSLock()
    private var running: [Int: (data: Data, done: Done)] = [:]
    private let most: Int

    init(most: Int) {
        self.most = most
    }

    func start(_ task: URLSessionDataTask, done: @escaping Done) {
        lock.withLock { running[task.taskIdentifier] = (Data(), done) }
        task.resume()
    }

    private func finish(
        _ task: URLSessionTask,
        _ result: Result<(HTTPURLResponse, Data), FetchFailure>
    ) {
        let done = lock.withLock { running.removeValue(forKey: task.taskIdentifier)?.done }
        done?(result)
    }

    private var tooLarge: FetchFailure {
        FetchFailure(text: "an answer is \(most >> 20) MB at most.")
    }

    func urlSession(
        _ session: URLSession,
        task: URLSessionTask,
        willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest,
        completionHandler: @escaping (URLRequest?) -> Void
    ) {
        completionHandler(nil)
    }

    func urlSession(
        _ session: URLSession,
        dataTask: URLSessionDataTask,
        didReceive response: URLResponse,
        completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
    ) {
        if response.expectedContentLength > Int64(most) {
            finish(dataTask, .failure(tooLarge))
            completionHandler(.cancel)
            return
        }
        completionHandler(.allow)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        let over = lock.withLock { () -> Bool in
            running[dataTask.taskIdentifier]?.data.append(data)
            return (running[dataTask.taskIdentifier]?.data.count ?? 0) > most
        }
        if over {
            finish(dataTask, .failure(tooLarge))
            dataTask.cancel()
        }
    }

    func urlSession(
        _ session: URLSession,
        task: URLSessionTask,
        didCompleteWithError error: (any Error)?
    ) {
        if let error {
            finish(task, .failure(FetchFailure(text: error.localizedDescription)))
            return
        }
        guard let response = task.response as? HTTPURLResponse else {
            finish(task, .failure(FetchFailure(text: "no answer")))
            return
        }
        let data = lock.withLock { running[task.taskIdentifier]?.data } ?? Data()
        finish(task, .success((response, data)))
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
