import AppKit
import WebKit

/// Programs' and extensions' own HTML panels (ADR 0023, decision 5), as the page shows them
/// (Web/viewer/chrome.js's HtmlPanels): a card each in a column on the right, above the selection
/// card, or a sheet over the view. The app draws each card, its title and its program's name, so a
/// page can't pass for the app's own. The page in it runs in a web view of the card's own, in the
/// frame the page makes, sandboxed and off the network (App/Resources/extension-panel-host.html).
/// Nothing is made until the first shows.
@MainActor
final class HtmlPanels {
    struct Shown {
        var owner: String
        var id: String
        var title: String
        var html: String
        var sheet: Bool
        var width: CGFloat
        var height: CGFloat
        var program: String
    }

    /// A message a page posts, as JSON text, is passed on only so large, as the hub takes them.
    static let messageBytes = 1 << 20

    /// The side panels, from the top. Empty, it has no height.
    let column = NSStackView()
    /// Where sheets show: the window's content view.
    weak var container: NSView?
    /// A page posted its program `json`; the person closed a panel; the column changed.
    var onMessage: ((_ owner: String, _ id: String, _ json: String) -> Void)?
    var onClosed: ((_ owner: String, _ id: String) -> Void)?
    var onLayout: (() -> Void)?

    private var shown: [String: (card: HtmlPanelCard, sheet: NSView?)] = [:]
    // Shared by every panel's web view: nothing kept on disk, and the page's files from the bundle.
    private lazy var store = WKWebsiteDataStore.nonPersistent()

    init() {
        column.orientation = .vertical
        column.alignment = .leading
        column.spacing = 12
        column.setHuggingPriority(.required, for: .vertical)
    }

    /// Whether any panel shows in the column.
    var hasSide: Bool { !column.arrangedSubviews.isEmpty }

    /// Shows a panel, in place of the one with its owner and id.
    func show(_ given: Shown) {
        remove(given.owner, given.id)
        let card = HtmlPanelCard(given, store: store)
        card.onMessage = { [weak self] json in self?.onMessage?(given.owner, given.id, json) }
        card.onClose = { [weak self] in
            self?.remove(given.owner, given.id)
            self?.onClosed?(given.owner, given.id)
        }
        if given.sheet, let container {
            let sheet = HtmlSheet(card: card, width: given.width, height: given.height)
            sheet.translatesAutoresizingMaskIntoConstraints = false
            container.addSubview(sheet)
            NSLayoutConstraint.activate([
                sheet.leadingAnchor.constraint(equalTo: container.leadingAnchor),
                sheet.trailingAnchor.constraint(equalTo: container.trailingAnchor),
                sheet.topAnchor.constraint(equalTo: container.topAnchor),
                sheet.bottomAnchor.constraint(equalTo: container.bottomAnchor),
            ])
            shown[key(given.owner, given.id)] = (card, sheet)
        } else {
            column.addArrangedSubview(card)
            card.widthAnchor.constraint(equalTo: column.widthAnchor).isActive = true
            shown[key(given.owner, given.id)] = (card, nil)
            onLayout?()
        }
    }

    /// Hides `owner`'s panel `id`, or all of its panels without one.
    func hide(owner: String, id: String?) {
        for (_, panel) in shown
        where panel.card.shown.owner == owner && (id == nil || panel.card.shown.id == id) {
            remove(owner, panel.card.shown.id)
        }
    }

    /// Sends a panel's page a message, as JSON text, if it shows.
    func post(owner: String, id: String, json: String) {
        shown[key(owner, id)]?.card.post(json)
    }

    /// Every panel goes, as their programs did.
    func clear() {
        for (_, panel) in shown {
            remove(panel.card.shown.owner, panel.card.shown.id)
        }
    }

    /// The panels shown, for the app's checks: each one's owner, id, frame in the window, and
    /// whether it is a sheet.
    var report: [[String: Any]] {
        shown.values.map { panel in
            let frame = panel.card.convert(panel.card.bounds, to: nil)
            return [
                "id": panel.card.shown.id, "title": panel.card.shown.title,
                "sheet": panel.sheet != nil,
                "width": frame.width, "height": frame.height, "web": panel.card.webHeight,
            ]
        }
    }

    /// The first panel's page as it shows, a PNG, for the app's checks.
    func picture() async -> Data? {
        guard let card = shown.values.first?.card else {
            return nil
        }
        return await card.picture()
    }

    /// What `script`, a function's body, gives in the first panel's web view, in the frame that
    /// holds its page: for the app's checks.
    func evaluateForChecks(_ script: String) async -> Any? {
        await shown.values.first?.card.evaluateForChecks(script)
    }

    private func key(_ owner: String, _ id: String) -> String { "\(owner) \(id)" }

    private func remove(_ owner: String, _ id: String) {
        guard let panel = shown.removeValue(forKey: key(owner, id)) else {
            return
        }
        panel.card.close()
        if let sheet = panel.sheet {
            sheet.removeFromSuperview()
        } else {
            column.removeArrangedSubview(panel.card)
            panel.card.removeFromSuperview()
            onLayout?()
        }
    }
}

/// A panel's card: its title and program's name, Close, and the page.
@MainActor
final class HtmlPanelCard: StickerCard {
    let shown: HtmlPanels.Shown
    var onMessage: ((String) -> Void)?
    var onClose: (() -> Void)?
    private let web: WKWebView
    private var ready = false
    private var waiting: [String] = []
    private let navigation = PanelNavigation()

    init(_ shown: HtmlPanels.Shown, store: WKWebsiteDataStore) {
        self.shown = shown
        let configuration = WKWebViewConfiguration()
        configuration.websiteDataStore = store
        configuration.setURLSchemeHandler(BundledFiles(), forURLScheme: Extensions.scheme)
        Extensions.withoutWebRTC(configuration.userContentController)
        let relay = PanelRelay()
        configuration.userContentController.add(relay, name: "panel")
        web = WKWebView(frame: .zero, configuration: configuration)
        super.init()
        relay.card = self
        web.navigationDelegate = navigation
        web.setValue(false, forKey: "drawsBackground")
        web.translatesAutoresizingMaskIntoConstraints = false

        let title = NSTextField(
            wrappingLabelWithString: shown.title.isEmpty ? shown.program : shown.title
        )
        title.font = Typography.font(Typography.textMedium, .semibold)
        title.textColor = Palette.ink
        title.preferredMaxLayoutWidth = 220
        let program = NSTextField(labelWithString: shown.program)
        program.font = Typography.font(Typography.textExtraSmall, .medium)
        program.textColor = Palette.muted
        program.lineBreakMode = .byTruncatingTail
        let close = PillButton(
            icon: .close,
            style: .ghostly,
            help: "Close \(shown.title.isEmpty ? "the panel" : shown.title)"
        )
        close.onPress = { [weak self] in self?.onClose?() }
        for view in [title, program, close, web] as [NSView] {
            view.translatesAutoresizingMaskIntoConstraints = false
            addSubview(view)
        }
        title.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        let height = web.heightAnchor.constraint(equalToConstant: shown.height)
        height.priority = .defaultHigh  // below what keeps the card in the window
        NSLayoutConstraint.activate([
            title.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 12),
            title.topAnchor.constraint(equalTo: topAnchor, constant: 9),
            title.trailingAnchor.constraint(lessThanOrEqualTo: close.leadingAnchor, constant: -6),
            program.leadingAnchor.constraint(equalTo: title.leadingAnchor),
            program.topAnchor.constraint(equalTo: title.bottomAnchor, constant: 1),
            program.trailingAnchor.constraint(lessThanOrEqualTo: close.leadingAnchor, constant: -6),
            close.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -8),
            close.topAnchor.constraint(equalTo: topAnchor, constant: 6),
            close.widthAnchor.constraint(equalToConstant: 24),
            close.heightAnchor.constraint(equalToConstant: 24),
            web.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 10),
            web.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -10),
            web.topAnchor.constraint(equalTo: program.bottomAnchor, constant: 6),
            web.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -10),
            web.heightAnchor.constraint(greaterThanOrEqualToConstant: 40),
            height,
        ])
        web.load(
            URLRequest(url: URL(string: "\(Extensions.scheme)://host/extension-panel-host.html")!)
        )
    }

    /// The page's height, as laid out.
    var webHeight: CGFloat { web.frame.height }

    /// What `script`, a function's body, gives in the frame that holds the page: for the checks.
    func evaluateForChecks(_ script: String) async -> Any? {
        try? await web.callAsyncJavaScript(script, arguments: [:], in: nil, contentWorld: .page)
    }

    /// The page as it shows, a PNG.
    func picture() async -> Data? {
        guard let image = try? await web.takeSnapshot(configuration: nil),
            let tiff = image.tiffRepresentation,
            let bitmap = NSBitmapImageRep(data: tiff)
        else {
            return nil
        }
        return bitmap.representation(using: .png, properties: [:])
    }

    /// Sends the page a message, once it is ready.
    func post(_ json: String) {
        guard ready else {
            waiting.append(json)
            return
        }
        web.callAsyncJavaScript(
            "geometryViewPanel.post(json)",
            arguments: ["json": json],
            in: nil,
            in: .page
        )
    }

    /// The page goes: its web view stops, and its handler is let go.
    func close() {
        web.stopLoading()
        web.configuration.userContentController.removeScriptMessageHandler(forName: "panel")
    }

    fileprivate func received(_ body: Any) {
        guard let body = body as? [String: Any] else {
            return
        }
        if body["ready"] as? Bool == true, !ready {
            web.callAsyncJavaScript(
                "await geometryViewPanel.show(start)",
                arguments: ["start": ["html": shown.html, "title": shown.title]],
                in: nil,
                in: .page
            ) { [weak self] _ in
                guard let self else {
                    return
                }
                self.ready = true
                for json in self.waiting {
                    self.post(json)
                }
                self.waiting = []
            }
        } else if let json = body["json"] as? String, json.utf8.count <= HtmlPanels.messageBytes {
            onMessage?(json)
        } else if let failed = body["failed"] as? String {
            NSLog("%@'s panel %@: %@", shown.program, shown.id, failed)
        }
    }
}

/// A panel in a sheet: its card in the middle of the window, over the rest made faint.
@MainActor
private final class HtmlSheet: NSView {
    init(card: HtmlPanelCard, width: CGFloat, height: CGFloat) {
        super.init(frame: .zero)
        wantsLayer = true
        layer?.backgroundColor = Palette.paper.withAlphaComponent(0.55).cgColor
        card.translatesAutoresizingMaskIntoConstraints = false
        addSubview(card)
        let wide = card.widthAnchor.constraint(equalToConstant: width)
        wide.priority = .defaultHigh
        NSLayoutConstraint.activate([
            card.centerXAnchor.constraint(equalTo: centerXAnchor),
            card.centerYAnchor.constraint(equalTo: centerYAnchor),
            card.widthAnchor.constraint(lessThanOrEqualTo: widthAnchor, constant: -48),
            card.heightAnchor.constraint(lessThanOrEqualTo: heightAnchor, constant: -48),
            wide,
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("HtmlSheet is not used from Interface Builder")
    }

    // The view under it takes no clicks while it shows.
    override func mouseDown(with event: NSEvent) {}
    override func scrollWheel(with event: NSEvent) {}
}

/// The page's messages, to its card: a handler of its own, so the card isn't held by its web view.
private final class PanelRelay: NSObject, WKScriptMessageHandler {
    weak var card: HtmlPanelCard?

    @MainActor
    func userContentController(
        _ controller: WKUserContentController,
        didReceive message: WKScriptMessage
    ) {
        guard message.fromOwnPage else {
            return
        }
        card?.received(message.body)
    }
}

/// A panel's web view goes nowhere but the app's own files and the panel's frames: the frame's
/// policy keeps its page from navigating anywhere, and this keeps it so in the app too.
private final class PanelNavigation: NSObject, WKNavigationDelegate {
    @MainActor
    func webView(
        _ webView: WKWebView,
        decidePolicyFor action: WKNavigationAction,
        decisionHandler: @escaping @MainActor @Sendable (WKNavigationActionPolicy) -> Void
    ) {
        decisionHandler(Extensions.ownNavigation(action) ? .allow : .cancel)
    }
}
