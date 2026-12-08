import AppKit
import WebKit

/// Extensions inside the Mac app (ADR 0023, decision 4; milestone X5): the page's host of them,
/// in a web view no one sees, so an extension finds on the Mac what it finds on the page: the same
/// sandbox (a frame with an opaque origin, its Worker), library and API. WebKit runs it in
/// processes of its own. The web view is made with the first extension, and nothing before.
///
/// While the app has joined no launcher, the page's hub runs in the web view too, and the app's
/// handlers (Programs) are its bridge: their requests and events pass through here. An extension's
/// fetch goes to the network service, the one process with the network, which checks its origin
/// again. The host's files are the page's own, bundled in Resources/extensions.
@MainActor
final class Extensions: NSObject {
    static let scheme = "geometryview-extensions"
    /// Safe mode: Shift held as the app opened (or `--safe`), and no extension runs this time, as
    /// `?safe` on the page. Read once, at launch (AppDelegate).
    private(set) static var safeMode = false

    static func readSafeMode() {
        safeMode =
            NSEvent.modifierFlags.contains(.shift) || CommandLine.arguments.contains("--safe")
    }

    /// No WebRTC in any frame of a web view that runs extensions' code: its connections go past a
    /// page's connect-src, to any address, and WebKit doesn't take CSP's webrtc 'block'. Taken as
    /// each frame's document starts, before its own scripts run, frames it makes included.
    static func withoutWebRTC(_ controller: WKUserContentController) {
        controller.addUserScript(
            WKUserScript(
                source: """
                    for (const name of Object.getOwnPropertyNames(window).filter((n) => /^(webkit)?RTC/.test(n))) {
                      try {
                        Object.defineProperty(window, name, { value: undefined, writable: false, configurable: false });
                      } catch {}
                    }
                    """,
                injectionTime: .atDocumentStart,
                forMainFrameOnly: false
            )
        )
    }

    private let programs: Programs
    /// Where the extensions' web views keep what the page keeps in a browser: the app's own
    /// packages, their storage and the person's order, while no launcher keeps them (0.12). The
    /// host's and the Extensions page's, apart from the panels' and anything else's.
    static let dataStore = WKWebsiteDataStore(
        forIdentifier: UUID(uuidString: "6B1C3D2E-8F47-4A1B-9C5D-0E2F7A3B4C61")!
    )
    /// How many packages the app's own store keeps, as its Extensions page last said: with some,
    /// the host starts with the window, to run them.
    static var keptInStore: Int {
        get { UserDefaults.standard.integer(forKey: "extensionsKept") }
        set { UserDefaults.standard.set(newValue, forKey: "extensionsKept") }
    }
    /// The view the web view goes beneath everything in, so WebKit runs its processes at the
    /// app's priority while the window is seen, not as a page no one sees.
    private weak var container: NSView?
    private var webView: WKWebView?
    private var loaded = false
    private var waiting: [CheckedContinuation<Void, Never>] = []
    /// Told when an extension was stopped, with its name and why, for the person.
    var onStopped: ((String, String) -> Void)?
    /// The web view's start: from being made to its host ready, in milliseconds.
    private(set) var startMs: Double = 0

    init(programs: Programs, container: NSView?) {
        self.programs = programs
        self.container = container
    }

    /// Runs an extension, as `geometryViewExtensions.start` takes it on the page: `id`, `name`,
    /// `version`, `module` (its text) and `permissions`.
    func start(_ given: [String: Any]) async throws {
        if Self.safeMode {
            throw NSError(
                domain: "GeometryView",
                code: 1,
                userInfo: [NSLocalizedDescriptionKey: "Safe mode: no extension runs."]
            )
        }
        await ready()
        guard let webView,
            let data = try? JSONSerialization.data(withJSONObject: given)
        else {
            return
        }
        _ = try await webView.callAsyncJavaScript(
            "await geometryViewHost.start(JSON.parse(text)); return true",
            arguments: ["text": String(decoding: data, as: UTF8.self)],
            in: nil,
            contentWorld: .page
        )
    }

    /// Runs the person's packages as the launcher says, and stops those it no longer says
    /// (`ExtensionHost.run`). With none to run and none run, nothing is made.
    func run(_ packages: [[String: Any]]) async {
        if (packages.isEmpty || Self.safeMode) && webView == nil {
            return
        }
        await ready()
        guard let webView, let data = try? JSONSerialization.data(withJSONObject: packages) else {
            return
        }
        _ = try? await webView.callAsyncJavaScript(
            "await geometryViewHost.run(JSON.parse(text)); return true",
            arguments: ["text": String(decoding: data, as: UTF8.self)],
            in: nil,
            contentWorld: .page
        )
    }

    /// What `script`, a function's body, gives in the host's own page: for the checks (Automation).
    func evaluateForChecks(_ script: String) async -> Any? {
        guard let webView else {
            return nil
        }
        return try? await webView.callAsyncJavaScript(script, arguments: [:], in: nil, contentWorld: .page)
    }

    /// Stops an extension: its session ends, and what it showed.
    func stop(_ id: String) {
        webView?.callAsyncJavaScript(
            "geometryViewHost.stop(id)",
            arguments: ["id": id],
            in: nil,
            in: .page,
            completionHandler: nil
        )
    }

    /// The extensions run, and those stopped, with why.
    func list() async -> [[String: Any]] {
        guard loaded, let webView,
            let value = try? await webView.callAsyncJavaScript(
                "return JSON.stringify(geometryViewHost.list())",
                arguments: [:],
                in: nil,
                contentWorld: .page
            ) as? String,
            let list = try? JSONSerialization.jsonObject(with: Data(value.utf8)) as? [[String: Any]]
        else {
            return []
        }
        return list
    }

    /// An event of the app's, to the hub in the web view.
    func event(_ text: String) {
        guard loaded else {
            return
        }
        webView?.callAsyncJavaScript(
            "geometryViewHost.event(text)",
            arguments: ["text": text],
            in: nil,
            in: .page,
            completionHandler: nil
        )
    }

    /// The app's own store changed, from its Extensions page: what it runs is read again, unless
    /// a launcher's packages run now.
    func storeChanged() {
        if webView == nil {
            // A check's run puts the settings back as it ends, the count with them: its store's
            // packages run whatever it says.
            if Self.keptInStore > 0 || Automation.checkingStore, !Self.safeMode {
                Task { await ready() }  // its packages run as the host starts
            }
            return
        }
        webView?.callAsyncJavaScript(
            "geometryViewHost.storeChanged()",
            arguments: [:],
            in: nil,
            in: .page,
            completionHandler: nil
        )
    }

    /// As the window opens: with packages in the app's own store, the host starts, to run them.
    func startWithStore() {
        storeChanged()
    }

    // MARK: The web view

    private func ready() async {
        if loaded {
            return
        }
        if webView == nil {
            makeView()
        }
        await withCheckedContinuation { waiting.append($0) }
    }

    private func makeView() {
        let started = ProcessInfo.processInfo.systemUptime
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = Self.dataStore
        // No one sees this web view, but its timers are the extensions' and their watchdog's.
        configuration.preferences.inactiveSchedulingPolicy = .none
        configuration.setURLSchemeHandler(BundledFiles(), forURLScheme: Self.scheme)
        Self.withoutWebRTC(configuration.userContentController)
        configuration.userContentController.addScriptMessageHandler(
            AppMessages { [weak self] body in await self?.answer(body) ?? Self.reply(error: "gone")
            },
            contentWorld: .page,
            name: "app"
        )
        configuration.userContentController.add(
            Relay { [weak self] body in self?.relay(body) },
            contentWorld: .page,
            name: "relay"
        )
        let view = HostView(
            frame: NSRect(x: 0, y: 0, width: 1, height: 1),
            configuration: configuration
        )
        view.setValue(false, forKey: "drawsBackground")
        view.navigationDelegate = navigation
        container?.addSubview(view, positioned: .below, relativeTo: nil)
        webView = view
        onLoaded = { [weak self] in
            guard let self else {
                return
            }
            startMs = (ProcessInfo.processInfo.systemUptime - started) * 1000
            loaded = true
            for continuation in waiting {
                continuation.resume()
            }
            waiting = []
        }
        view.load(URLRequest(url: URL(string: "\(Self.scheme)://host/extension-host.html")!))
    }

    private var onLoaded: (() -> Void)?
    private let navigation = HostNavigation()

    // What the host page says or asks: each answered as JSON text.
    private func answer(_ body: [String: Any]) async -> String {
        if body["hello"] != nil {
            let version =
                Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String
                ?? "0.0.0"
            // The order the app kept before 0.12, for the page's store to start from; and whether
            // its own store's packages run: not in a check's run, unless it checks them.
            return Self.reply(result: [
                "version": version,
                "order": UserDefaults.standard.stringArray(forKey: "extensionsOrder") ?? [],
                "joined": programs.joined,
                "store": !Automation.isRunning || Automation.checkingStore,
            ])
        }
        if body["ready"] != nil {
            onLoaded?()
            onLoaded = nil
            programs.ownHub = { [weak self] text in self?.event(text) }
            programs.onHubChanged = { [weak self] joined in self?.moveTo(launcher: joined) }
            programs.onSession = { [weak self] session, text in self?.relayed(session, text) }
            return Self.reply(result: true)
        }
        // The app's own store's styles, while it serves: for the look card, as the launcher's are.
        if let styles = body["styles"] as? [[String: Any]] {
            programs.onStyles?(styles)
            return Self.reply(result: true)
        }
        if let failed = body["failed"] as? String {
            Automation.report("extensions host: \(failed)")
            return Self.reply(result: true)
        }
        if let stopped = body["stopped"] as? [String: Any] {
            onStopped?(stopped["name"] as? String ?? "", stopped["why"] as? String ?? "")
            return Self.reply(result: true)
        }
        if let request = body["request"] as? [String: Any],
            let method = request["method"] as? String
        {
            return await programs.ownRequest(method, request["params"] as? [String: Any] ?? [:])
        }
        if let fetch = body["fetch"] as? [String: Any] {
            return await programs.fetch(fetch)
        }
        return Self.reply(error: "The app does not know this.")
    }

    // MARK: The launcher's hub

    // The app joined the launcher, or left it: the extensions move to that hub.
    private func moveTo(launcher: Bool) {
        webView?.callAsyncJavaScript(
            "geometryViewHost.moveTo(launcher)",
            arguments: ["launcher": launcher],
            in: nil,
            in: .page,
            completionHandler: nil
        )
    }

    // An extension's session to the launcher's hub, as the page asks, in its order.
    private func relay(_ body: [String: Any]) {
        guard let session = body["session"] as? Int else {
            return
        }
        if body["open"] != nil {
            programs.openSession(session)
        } else if let text = body["text"] as? String {
            programs.sendSession(session, text)
        } else if body["close"] != nil {
            programs.closeSession(session)
        }
    }

    // What the launcher's hub says to a session, or nil as it closes.
    private func relayed(_ session: Int, _ text: String?) {
        if let text {
            webView?.callAsyncJavaScript(
                "geometryViewHost.relayed(session, text)",
                arguments: ["session": session, "text": text],
                in: nil,
                in: .page,
                completionHandler: nil
            )
        } else {
            webView?.callAsyncJavaScript(
                "geometryViewHost.relayClosed(session)",
                arguments: ["session": session],
                in: nil,
                in: .page,
                completionHandler: nil
            )
        }
    }

    static func reply(result: Any) -> String {
        guard let data = try? JSONSerialization.data(withJSONObject: ["result": result]) else {
            return #"{"result": null}"#
        }
        return String(decoding: data, as: UTF8.self)
    }

    static func reply(error: String, code: Int? = nil) -> String {
        var answer: [String: Any] = ["error": error]
        answer["code"] = code
        guard let data = try? JSONSerialization.data(withJSONObject: answer) else {
            return #"{"error": "failed"}"#
        }
        return String(decoding: data, as: UTF8.self)
    }
}

/// The host's web view: a point beneath everything, which the pointer and assistive apps pass by.
private final class HostView: WKWebView {
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    override func isAccessibilityElement() -> Bool { false }
    override func accessibilityChildren() -> [Any]? { [] }
}

/// Says when the host page could not load, or its web content process went; and keeps the host's
/// web view on the app's own files and its extensions' frames, as a panel's is.
private final class HostNavigation: NSObject, WKNavigationDelegate {
    @MainActor
    func webView(
        _ webView: WKWebView,
        decidePolicyFor action: WKNavigationAction,
        decisionHandler: @escaping @MainActor @Sendable (WKNavigationActionPolicy) -> Void
    ) {
        decisionHandler(Extensions.ownNavigation(action) ? .allow : .cancel)
    }

    func webView(
        _ webView: WKWebView,
        didFail navigation: WKNavigation!,
        withError error: any Error
    ) {
        Automation.report("extensions host: \(error.localizedDescription)")
    }

    func webView(
        _ webView: WKWebView,
        didFailProvisionalNavigation navigation: WKNavigation!,
        withError error: any Error
    ) {
        Automation.report("extensions host: \(error.localizedDescription)")
    }

    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
        Automation.report("extensions host: its web content process ended")
    }
}

extension Extensions {
    /// Whether a web view of the app's own may go where `action` goes: its own files, and the
    /// frames its pages make from text.
    @MainActor
    static func ownNavigation(_ action: WKNavigationAction) -> Bool {
        let url = action.request.url
        let own = url?.scheme == scheme && url?.host == "host"
        let frame =
            action.targetFrame?.isMainFrame == false
            && ["about:srcdoc", "about:blank"].contains(url?.absoluteString)
        return own || frame
    }
}

extension WKScriptMessage {
    /// Whether this came from the app's own page, in its web view's top frame: a frame in it, an
    /// extension's or a panel's page, never speaks to the app but through that page.
    @MainActor
    var fromOwnPage: Bool {
        frameInfo.isMainFrame && frameInfo.securityOrigin.protocol == Extensions.scheme
    }
}

/// The relay's messages, which need no answer: taken at once, in the order they were sent.
private final class Relay: NSObject, WKScriptMessageHandler {
    private let onMessage: @MainActor ([String: Any]) -> Void

    init(_ onMessage: @escaping @MainActor ([String: Any]) -> Void) {
        self.onMessage = onMessage
    }

    @MainActor
    func userContentController(
        _ controller: WKUserContentController,
        didReceive message: WKScriptMessage
    ) {
        guard message.fromOwnPage else {
            return
        }
        onMessage(message.body as? [String: Any] ?? [:])
    }
}

/// The host page's messages, each answered with text the page parses.
final class AppMessages: NSObject, WKScriptMessageHandlerWithReply {
    private let onMessage: @MainActor ([String: Any]) async -> String

    init(_ onMessage: @escaping @MainActor ([String: Any]) async -> String) {
        self.onMessage = onMessage
    }

    @MainActor
    func userContentController(
        _ controller: WKUserContentController,
        didReceive message: WKScriptMessage
    ) async -> (Any?, String?) {
        guard message.fromOwnPage else {
            return (nil, "refused: not the app's own page")
        }
        return (await onMessage(message.body as? [String: Any] ?? [:]), nil)
    }
}

/// The host's files, from the bundle's Resources/extensions: the page's extension host, frame and
/// library, and the Mac's host pages, of extensions and of HTML panels; and the chrome's type, from
/// Resources/Fonts, for panels.
final class BundledFiles: NSObject, WKURLSchemeHandler {
    private static let types = [
        "html": "text/html", "js": "text/javascript", "css": "text/css", "ttf": "font/ttf",
    ]

    func webView(_ webView: WKWebView, start task: any WKURLSchemeTask) {
        let fonts = task.request.url?.path.hasPrefix("/fonts/") == true
        guard let url = task.request.url,
            let root = Bundle.main.resourceURL?.appendingPathComponent(
                fonts ? "Fonts" : "extensions"
            )
        else {
            task.didFailWithError(URLError(.badURL))
            return
        }
        let file = root.appendingPathComponent(
            fonts ? String(url.path.dropFirst("/fonts".count)) : url.path
        )
        .standardizedFileURL
        guard file.path.hasPrefix(root.standardizedFileURL.path + "/"),
            let data = try? Data(contentsOf: file),
            let response = HTTPURLResponse(
                url: url,
                statusCode: 200,
                httpVersion: "HTTP/1.1",
                headerFields: [
                    "Content-Type": Self.types[file.pathExtension] ?? "application/octet-stream",
                    "Cache-Control": "no-store",
                ]
            )
        else {
            task.didFailWithError(URLError(.fileDoesNotExist))
            return
        }
        task.didReceive(response)
        task.didReceive(data)
        task.didFinish()
    }

    func webView(_ webView: WKWebView, stop task: any WKURLSchemeTask) {}
}
