import AppKit
import WebKit

/// The Extensions page in the Mac app (ADR 0023, decision 8): the page's own
/// (Web/viewer/extensions-page.js) in a sheet of the window, from the bundle
/// (Resources/extensions-page-host.html). Where a launcher runs, it keeps the person's packages, as
/// the CLI does, so the page's calls go to it, through the app's link to it (`Programs`), which
/// joins it if need be. With none, the page keeps the app's own, as a browser keeps a page's
/// (extensions-store.js), in the extensions' web store: those that run inside alone, and styles.
@MainActor
final class ExtensionsSheet: NSObject {
    private let programs: Programs
    private weak var window: MainWindow?
    private var sheet: NSWindow?
    private var web: WKWebView?
    private var loaded = false
    private var waiting: [CheckedContinuation<Void, Never>] = []
    private let navigation = SheetNavigation()

    init(programs: Programs, window: MainWindow) {
        self.programs = programs
        self.window = window
    }

    var isShown: Bool { sheet?.isVisible == true }

    /// Shows the page, on `tab`: "installed", "find" or "catalogues".
    func show(tab: String = "installed") async {
        programs.wantLauncher()
        await present()
        _ = try? await web?.callAsyncJavaScript(
            "geometryViewExtensionsPage.open(tab)",
            arguments: ["tab": tab],
            contentWorld: .page
        )
        Automation.report("extensions page shown")
    }

    /// An AI app proposes a package: the install sheet, answered `{installed, version?}` once the
    /// person chose.
    func propose(id: String, catalogue: String?) async throws -> [String: Any] {
        await present()
        let answer = try await web?.callAsyncJavaScript(
            "return await geometryViewExtensionsPage.propose(id, catalogue)",
            arguments: ["id": id, "catalogue": catalogue ?? NSNull()],
            contentWorld: .page
        )
        return answer as? [String: Any] ?? ["installed": false]
    }

    /// An AI app asks to start a program the person starts themselves: answered `{started}` once
    /// the person chose.
    func proposeStart(name: String, command: String) async throws -> [String: Any] {
        await present()
        let answer = try await web?.callAsyncJavaScript(
            "return await geometryViewExtensionsPage.proposeStart(name, command)",
            arguments: ["name": name, "command": command],
            contentWorld: .page
        )
        return answer as? [String: Any] ?? ["started": false]
    }

    /// Runs `script` in the page, for a check's run, which acts there as a person would.
    func evaluate(_ script: String) async -> Any? {
        try? await web?.callAsyncJavaScript(script, arguments: [:], contentWorld: .page)
    }

    /// The page as it looks, as PNG, for a check's run.
    func snapshot() async -> Data? {
        guard let web, let image = try? await web.takeSnapshot(configuration: nil),
            let tiff = image.tiffRepresentation
        else {
            return nil
        }
        return NSBitmapImageRep(data: tiff)?.representation(using: .png, properties: [:])
    }

    func close() {
        guard let sheet else {
            return
        }
        window?.endSheet(sheet)
        sheet.orderOut(nil)
        window?.makeFirstResponder(window?.contentView)
    }

    private func present() async {
        if web == nil {
            make()
        }
        if !loaded {
            await withCheckedContinuation { waiting.append($0) }
        }
        guard let sheet, let window, !sheet.isVisible else {
            return
        }
        window.beginSheet(sheet) { _ in }
        sheet.makeFirstResponder(web)
    }

    private func make() {
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = Extensions.dataStore
        configuration.setURLSchemeHandler(BundledFiles(), forURLScheme: Extensions.scheme)
        configuration.userContentController.addScriptMessageHandler(
            AppMessages { [weak self] body in await self?.answer(body) ?? "{}" },
            contentWorld: .page,
            name: "launcher"
        )
        let size = NSSize(width: 700, height: 640)
        let web = WKWebView(frame: NSRect(origin: .zero, size: size), configuration: configuration)
        web.navigationDelegate = navigation
        web.uiDelegate = navigation
        web.autoresizingMask = [.width, .height]
        let sheet = NSWindow(
            contentRect: NSRect(origin: .zero, size: size),
            styleMask: [.titled, .resizable],
            backing: .buffered,
            defer: true
        )
        sheet.title = "Extensions"
        sheet.minSize = NSSize(width: 520, height: 420)
        sheet.contentView = web
        self.sheet = sheet
        self.web = web
        web.load(
            URLRequest(url: URL(string: "\(Extensions.scheme)://host/extensions-page-host.html")!)
        )
    }

    private func answer(_ body: [String: Any]) async -> String {
        if body["ready"] as? Bool == true {
            loaded = true
            let resumed = waiting
            waiting = []
            for continuation in resumed {
                continuation.resume()
            }
            return "{}"
        }
        if body["close"] as? Bool == true {
            close()
            return "{}"
        }
        // Which store serves the page now: the launcher's, joined (one is tried first), or the
        // app's own.
        if body["where"] != nil {
            let version =
                Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String
                ?? "0.0.0"
            let launcher = await programs.launcherReady()
            return Extensions.reply(result: [
                "where": launcher ? "launcher" : "own", "version": version,
            ])
        }
        // The app's own store changed: its packages run as it says, and how many it keeps is
        // kept, for the host to start with the window next time.
        if body["changed"] != nil {
            Extensions.keptInStore = body["kept"] as? Int ?? 0
            window?.extensions.storeChanged()
            return "{}"
        }
        guard let method = body["method"] as? String, method.hasPrefix("extensions.") else {
            return Extensions.reply(error: "The Extensions page asks only extensions' calls.")
        }
        return await programs.callLauncher(method, body["params"] as? [String: Any] ?? [:])
    }
}

/// The page stays the bundle's: a link it shows (a package's homepage) opens in the person's browser.
private final class SheetNavigation: NSObject, WKNavigationDelegate, WKUIDelegate {
    @MainActor
    func webView(
        _ webView: WKWebView,
        decidePolicyFor action: WKNavigationAction,
        decisionHandler: @escaping @MainActor @Sendable (WKNavigationActionPolicy) -> Void
    ) {
        let url = action.request.url
        if url?.scheme == Extensions.scheme && url?.host == "host" {
            decisionHandler(.allow)
            return
        }
        decisionHandler(.cancel)
        Self.openOutside(url)
    }

    @MainActor
    func webView(
        _ webView: WKWebView,
        createWebViewWith configuration: WKWebViewConfiguration,
        for action: WKNavigationAction,
        windowFeatures: WKWindowFeatures
    ) -> WKWebView? {
        Self.openOutside(action.request.url)
        return nil
    }

    @MainActor
    private static func openOutside(_ url: URL?) {
        if let url, url.scheme == "https" {
            NSWorkspace.shared.open(url)
        }
    }

    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
        Automation.report("extensions page: its web content process ended")
        webView.reload()
    }
}
