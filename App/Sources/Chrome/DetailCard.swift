import AppKit
import GeometryViewEngine
import QuartzCore

/// A panel's content as the engine laid it out: display-list items (gallery.h) and their text.
struct DisplayPanel {
    let items: [GeoGalleryItem]
    let text: Data
    let height: CGFloat

    func text(of item: GeoGalleryItem) -> String {
        let start = Int(item.text)
        let end = min(start + Int(item.text_length), text.count)
        return start < end ? String(decoding: text[start..<end], as: UTF8.self) : ""
    }
}

/// Paints a panel's display list with Core Animation layers, its text as the gallery sets its own
/// (GalleryView.setText), so the browser's painter draws the same lines in the same places.
@MainActor
final class PanelView: NSView {
    private var rects: [CALayer] = []
    private var texts: [CATextLayer] = []

    var panel: DisplayPanel? {
        didSet {
            paint()
            window?.invalidateCursorRects(for: self)
        }
    }
    /// A click on a control, with its target; without it clicks pass on, as the detail card's do.
    var onTarget: ((UInt32) -> Void)?

    override var isFlipped: Bool { true }

    /// The control under `point`, in the panel's coordinates: the last laid out there wins, as it
    /// is drawn over the others.
    func target(at point: NSPoint) -> UInt32? {
        (panel?.items ?? []).last { item in
            item.target_kind != 0
                && CGRect(
                    x: CGFloat(item.x),
                    y: CGFloat(item.y),
                    width: CGFloat(item.width),
                    height: CGFloat(item.height)
                ).contains(point)
        }?.target
    }

    override func mouseDown(with event: NSEvent) {
        if let onTarget, let target = target(at: convert(event.locationInWindow, from: nil)) {
            onTarget(target)
        } else {
            super.mouseDown(with: event)
        }
    }

    override func resetCursorRects() {
        guard onTarget != nil else {
            return
        }
        for item in panel?.items ?? [] where item.target_kind != 0 && item.kind == GeoItemRect.rawValue {
            addCursorRect(
                CGRect(
                    x: CGFloat(item.x),
                    y: CGFloat(item.y),
                    width: CGFloat(item.width),
                    height: CGFloat(item.height)
                ),
                cursor: .pointingHand
            )
        }
    }

    init() {
        super.init(frame: .zero)
        wantsLayer = true
        layerContentsRedrawPolicy = .never
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("PanelView is not used from Interface Builder")
    }

    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        paint()
    }

    private func paint() {
        guard let root = layer else {
            return
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }
        let scale = window?.backingScaleFactor ?? 2
        var usedRects = 0
        var usedTexts = 0
        for item in panel?.items ?? [] {
            switch item.kind {
            case GeoItemRect.rawValue:
                if usedRects == rects.count {
                    let layer = CALayer()
                    layer.anchorPoint = .zero
                    root.addSublayer(layer)
                    rects.append(layer)
                }
                let layer = rects[usedRects]
                usedRects += 1
                layer.isHidden = false
                layer.frame = CGRect(
                    x: CGFloat(item.x),
                    y: CGFloat(item.y),
                    width: CGFloat(item.width),
                    height: CGFloat(item.height)
                )
                layer.cornerRadius = CGFloat(item.radius)
                layer.backgroundColor = item.fill != 0 ? GalleryView.color(item.fill) : nil
                layer.borderWidth = item.stroke != 0 ? CGFloat(item.line_width) : 0
                layer.borderColor = item.stroke != 0 ? GalleryView.color(item.stroke) : nil
            case GeoItemText.rawValue:
                if usedTexts == texts.count {
                    let layer = CATextLayer()
                    layer.anchorPoint = .zero
                    root.addSublayer(layer)
                    texts.append(layer)
                }
                let layer = texts[usedTexts]
                usedTexts += 1
                layer.isHidden = false
                GalleryView.setText(layer, item, panel?.text(of: item) ?? "", scale: scale)
            default:
                break  // a panel has no pictures or lines
            }
        }
        for layer in rects[usedRects...] { layer.isHidden = true }
        for layer in texts[usedTexts...] { layer.isHidden = true }
    }
}

/// The focused annotation item's card, in the selection card's place: what the engine lays out for
/// it (annotate/detail.h). As tall as its content, unless the window holds it shorter: then it
/// scrolls.
@MainActor
final class DetailCard: StickerCard {
    /// The content's width, as the engine lays it out: the card's 286 less its border and padding.
    static let contentWidth: CGFloat = 258
    private static let padding = NSEdgeInsets(top: 12, left: 14, bottom: 14, right: 14)

    private let panelView = PanelView()
    private let scroll = NSScrollView()
    private var height: NSLayoutConstraint!
    /// Its one control, the facts' Copy (GeoTargetDetail 0); other clicks pass on to the view.
    var onCopy: (() -> Void)?

    override init(radius: CGFloat = Metrics.radiusCard, shadow: CGFloat = Metrics.shadowCard) {
        super.init(radius: radius, shadow: shadow)
        scroll.documentView = panelView
        panelView.onTarget = { [weak self] _ in self?.onCopy?() }
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.scrollerStyle = .overlay
        scroll.translatesAutoresizingMaskIntoConstraints = false
        addSubview(scroll)
        let p = Self.padding
        height = scroll.heightAnchor.constraint(equalToConstant: 0)
        height.priority = .defaultHigh  // below what keeps the card in the window
        NSLayoutConstraint.activate([
            scroll.leadingAnchor.constraint(equalTo: leadingAnchor, constant: p.left),
            scroll.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -p.right),
            scroll.topAnchor.constraint(equalTo: topAnchor, constant: p.top),
            scroll.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -p.bottom),
            height,
        ])
        isHidden = true
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("DetailCard is not used from Interface Builder")
    }

    /// The panel to show, from its top, or none: the card hides.
    func show(_ panel: DisplayPanel?) {
        isHidden = panel == nil
        panelView.panel = panel
        fit()
        scroll.contentView.scroll(to: .zero)
        scroll.reflectScrolledClipView(scroll.contentView)
    }

    private func fit() {
        let content = (panelView.panel?.height ?? 0).rounded(.up)
        panelView.frame = NSRect(x: 0, y: 0, width: Self.contentWidth, height: content)
        height.constant = content
    }
}
