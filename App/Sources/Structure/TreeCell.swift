import AppKit
import GeometryViewEngine

/// A tree row's background: cream while the pointer is over the row or over its part in the view,
/// and the cobalt wash with a bar down its left edge while selected.
@MainActor
final class TreeRowView: NSTableRowView {
    var isHovered = false {
        didSet {
            if isHovered != oldValue {
                needsDisplay = true
            }
        }
    }

    override var isEmphasized: Bool {
        get { false }
        set {}
    }

    private var plate: NSRect { bounds.insetBy(dx: 6, dy: 1) }

    /// Drawn as selected without being the table's selection: a Library row for a file shown now.
    var isChosen = false {
        didSet {
            if isChosen != oldValue {
                needsDisplay = true
            }
        }
    }

    override func drawBackground(in dirtyRect: NSRect) {
        if isChosen, !isSelected {
            drawSelection(in: dirtyRect)
            return
        }
        guard isHovered, !isSelected else {
            return
        }
        Palette.cream.setFill()
        NSBezierPath(roundedRect: plate, xRadius: 6, yRadius: 6).fill()
    }

    override func drawSelection(in dirtyRect: NSRect) {
        let shape = NSBezierPath(roundedRect: plate, xRadius: 6, yRadius: 6)
        Palette.cobaltWash.setFill()
        shape.fill()
        NSGraphicsContext.saveGraphicsState()
        shape.addClip()
        Palette.cobaltMid.setFill()
        NSRect(x: plate.minX, y: plate.minY, width: 3, height: plate.height).fill()
        NSGraphicsContext.restoreGraphicsState()
    }
}

/// One tree row: a disclosure chevron, the assembly glyph or a swatch of the part's colour, the
/// name, and at the end a count, a mark for what is hidden or ghosted, or, under the pointer,
/// buttons to ghost, hide and isolate.
@MainActor
final class TreeCell: NSTableCellView {
    static let identifier = NSUserInterfaceItemIdentifier("TreeCell")

    enum Disclosure {
        case none, open, closed
    }

    /// What stands before the name: a glyph or swatch in its slot, an empty slot, or nothing, which
    /// brings the name up to the chevron.
    enum Mark {
        case document
        case assembly
        case swatch(NSColor?, small: Bool)
        case folder
        case file
        /// An annotation layer's glyph.
        case layer
        /// An annotation item's tone, as a round mark in that colour.
        case tone(NSColor?)
        case blank
        case none
    }

    enum Action {
        case ghost, hide, isolate, remove
    }

    /// How the name reads: as a name, a line of text in place of rows, something dimmed, or struck
    /// through as a hidden part's is, without its mark: an item of a hidden annotation layer.
    enum Tone {
        case normal, message, dimmed, struck
    }

    /// Called with a row button's action.
    var onAction: ((Action) -> Void)?
    /// Shows the row buttons in place of the count, while the pointer is on the row.
    var showsActions = false {
        didSet {
            if showsActions != oldValue {
                refreshEnd()
            }
        }
    }

    private let chevron = NSImageView()
    private let glyph = NSImageView()
    private let swatch = SwatchView()
    private let toneMark = ToneMark()
    private let label = NSTextField(labelWithString: "")
    private let count = NSTextField(labelWithString: "")
    private let stateMark = NSImageView()
    private let ghostButton = RowButton(icon: .ghost)
    private let hideButton = RowButton(icon: .eye)
    private let isolateButton = RowButton(icon: .scope)
    private let removeButton = RowButton(icon: .close)
    private let actions = NSStackView()
    private var shownActions: Set<Action> = []
    private var hideHelp = (hide: "Hide", show: "Show")
    private var tone = Tone.normal
    private var problem = false
    private var labelAfterGlyph: NSLayoutConstraint?
    private var labelAfterChevron: NSLayoutConstraint?
    private var labelBeforeCount: NSLayoutConstraint?
    private var labelBeforeActions: NSLayoutConstraint?
    private var labelBeforeEdge: NSLayoutConstraint?
    private var indent: NSLayoutConstraint?
    private var name = ""
    private var state: GeoNodeState?
    private static let indentStep: CGFloat = 14
    private static let chevronSize: CGFloat = 16

    init() {
        super.init(frame: .zero)
        identifier = Self.identifier
        chevron.contentTintColor = Palette.ink
        glyph.contentTintColor = Palette.ink
        stateMark.contentTintColor = Palette.muted
        label.font = Typography.font(Typography.textMedium)
        label.textColor = Palette.ink
        label.lineBreakMode = .byTruncatingTail
        label.maximumNumberOfLines = 1
        label.cell?.wraps = false
        label.cell?.usesSingleLineMode = true
        label.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        count.font = Typography.font(Typography.textSmall)
        count.textColor = Palette.muted
        count.alignment = .right
        for view in [count, stateMark, actions] as [NSView] {
            view.setContentCompressionResistancePriority(.required, for: .horizontal)
            view.setContentHuggingPriority(.required, for: .horizontal)
        }
        actions.setViews([ghostButton, hideButton, isolateButton, removeButton], in: .leading)
        actions.spacing = 1
        ghostButton.onPress = { [weak self] in self?.onAction?(.ghost) }
        hideButton.onPress = { [weak self] in self?.onAction?(.hide) }
        isolateButton.onPress = { [weak self] in self?.onAction?(.isolate) }
        removeButton.onPress = { [weak self] in self?.onAction?(.remove) }
        isolateButton.toolTip = "Show only this, framed"

        let named: [(NSView, String)] = [
            (chevron, "chevron"), (glyph, "glyph"), (swatch, "swatch"), (toneMark, "tone"),
            (label, "name"), (count, "count"),
        ]
        for (view, name) in named {
            ChromeLayout.name(view, "tree.\(name)")
        }
        let views: [NSView] = [chevron, glyph, swatch, toneMark, label, count, stateMark, actions]
        for view in views {
            view.translatesAutoresizingMaskIntoConstraints = false
            addSubview(view)
        }
        let indent = chevron.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 8)
        self.indent = indent
        let beforeCount = label.trailingAnchor.constraint(
            lessThanOrEqualTo: count.leadingAnchor,
            constant: -8
        )
        let beforeActions = label.trailingAnchor.constraint(
            lessThanOrEqualTo: actions.leadingAnchor,
            constant: -4
        )
        labelBeforeCount = beforeCount
        labelBeforeActions = beforeActions
        labelBeforeEdge = label.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor, constant: -8)
        let afterGlyph = label.leadingAnchor.constraint(equalTo: glyph.trailingAnchor, constant: 7)
        afterGlyph.isActive = true
        labelAfterGlyph = afterGlyph
        labelAfterChevron = label.leadingAnchor.constraint(equalTo: chevron.trailingAnchor, constant: 7)
        NSLayoutConstraint.activate([
            indent,
            chevron.widthAnchor.constraint(equalToConstant: Self.chevronSize),
            chevron.heightAnchor.constraint(equalToConstant: Self.chevronSize),
            chevron.centerYAnchor.constraint(equalTo: centerYAnchor),
            glyph.leadingAnchor.constraint(equalTo: chevron.trailingAnchor, constant: 3),
            glyph.centerYAnchor.constraint(equalTo: centerYAnchor),
            glyph.widthAnchor.constraint(equalToConstant: 16),
            swatch.centerXAnchor.constraint(equalTo: glyph.centerXAnchor),
            swatch.centerYAnchor.constraint(equalTo: centerYAnchor),
            toneMark.centerXAnchor.constraint(equalTo: glyph.centerXAnchor),
            toneMark.centerYAnchor.constraint(equalTo: centerYAnchor),
            label.centerYAnchor.constraint(equalTo: centerYAnchor),
            beforeCount,
            count.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -14),
            count.centerYAnchor.constraint(equalTo: centerYAnchor),
            stateMark.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -14),
            stateMark.centerYAnchor.constraint(equalTo: centerYAnchor),
            actions.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -8),
            actions.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("TreeCell is not used from Interface Builder")
    }

    /// `state` is nil for a row with no part, such as a file's or the Library's. A part's row has the
    /// ghost, hide and isolate buttons unless `actions` says otherwise; `removeHelp` names what the
    /// remove button does. `problem` marks an annotation item one of whose targets did not resolve.
    func configure(
        name: String,
        depth: Int,
        mark: Mark,
        isDocument: Bool,
        disclosure: Disclosure,
        count text: String,
        state: GeoNodeState?,
        actions shown: Set<Action>? = nil,
        tone: Tone = .normal,
        removeHelp: String = "Remove",
        hideHelp: (hide: String, show: String) = ("Hide", "Show"),
        problem: Bool = false
    ) {
        indent?.constant = 8 + CGFloat(depth) * Self.indentStep
        self.name = name
        self.state = state
        self.tone = tone
        self.problem = problem
        self.hideHelp = hideHelp
        shownActions = shown ?? (state == nil ? [] : [.ghost, .hide, .isolate])
        removeButton.toolTip = removeHelp
        let size = tone == .message ? Typography.textSmall : Typography.textMedium
        label.font = Typography.font(size, isDocument ? .semibold : .regular)
        count.stringValue = text
        chevron.isHidden = disclosure == .none
        chevron.image = disclosure == .open ? TreeGlyph.open : TreeGlyph.closed
        glyph.isHidden = true
        swatch.isHidden = true
        toneMark.isHidden = true
        switch mark {
        case .document: glyph.image = TreeGlyph.document
        case .assembly: glyph.image = TreeGlyph.assembly
        case .folder: glyph.image = TreeGlyph.folder
        case .file: glyph.image = TreeGlyph.file
        case .layer: glyph.image = TreeGlyph.layer
        case .swatch(let color, let small):
            swatch.isHidden = false
            swatch.show(color, small: small)
        case .tone(let color):
            toneMark.isHidden = false
            toneMark.show(color)
            toneMark.alphaValue = tone == .struck ? 0.4 : 1
        case .blank, .none: break
        }
        switch mark {
        case .document, .assembly, .folder, .file, .layer: glyph.isHidden = false
        default: break
        }
        if case .none = mark {
            labelAfterGlyph?.isActive = false
            labelAfterChevron?.isActive = true
        } else {
            labelAfterChevron?.isActive = false
            labelAfterGlyph?.isActive = true
        }
        refreshName()
        refreshEnd()
    }

    // A hidden row's name is faint and struck through, a ghosted one's muted.
    private func refreshName() {
        let color: NSColor
        var attributes: [NSAttributedString.Key: Any] = [:]
        switch state {
        case GeoNodeHidden:
            color = Palette.faint
            attributes[.strikethroughStyle] = NSUnderlineStyle.single.rawValue
            attributes[.strikethroughColor] = Palette.faint
        case _ where tone == .struck:
            color = Palette.faint
            attributes[.strikethroughStyle] = NSUnderlineStyle.single.rawValue
            attributes[.strikethroughColor] = Palette.faint
        case GeoNodeGhosted:
            color = Palette.muted
        default:
            color = tone == .message ? Palette.muted : tone == .dimmed ? Palette.faint : Palette.ink
        }
        attributes[.foregroundColor] = color
        attributes[.font] = label.font
        label.attributedStringValue = NSAttributedString(string: name, attributes: attributes)
    }

    // The row's end: buttons under the pointer, else a mark for what is hidden or ghosted, else
    // the count.
    private func refreshEnd() {
        let buttons = showsActions && !shownActions.isEmpty
        actions.isHidden = !buttons
        ghostButton.isHidden = !shownActions.contains(.ghost)
        hideButton.isHidden = !shownActions.contains(.hide)
        isolateButton.isHidden = !shownActions.contains(.isolate)
        removeButton.isHidden = !shownActions.contains(.remove)
        labelBeforeActions?.isActive = buttons
        let hidden = state == GeoNodeHidden
        let ghosted = state == GeoNodeGhosted
        ghostButton.isOn = ghosted
        ghostButton.toolTip = ghosted ? "Unghost" : "Ghost"
        hideButton.isOn = hidden
        hideButton.icon = hidden ? .eyeSlash : .eye
        hideButton.toolTip = hidden ? hideHelp.show : hideHelp.hide

        let mark: NSImage? =
            switch state {
            case GeoNodeHidden: TreeGlyph.hidden
            case GeoNodeGhosted: TreeGlyph.ghosted
            case GeoNodeMixed: TreeGlyph.mixed
            default: problem ? TreeGlyph.problem : nil
            }
        stateMark.image = mark
        stateMark.contentTintColor = mark == TreeGlyph.problem ? Palette.ink : Palette.muted
        stateMark.toolTip = mark == TreeGlyph.problem ? "A target did not resolve" : nil
        stateMark.isHidden = buttons || mark == nil
        count.isHidden = buttons || mark != nil || count.stringValue.isEmpty
        // With nothing at its end, the name may run to the row's edge.
        let bare = !buttons && mark == nil && count.stringValue.isEmpty
        labelBeforeCount?.isActive = !buttons && !bare
        labelBeforeEdge?.isActive = bare
    }

    func disclosureHit(_ point: NSPoint) -> Bool {
        !chevron.isHidden && chevron.frame.insetBy(dx: -4, dy: -6).contains(point)
    }
}

/// A small square icon button for tree rows: bare until the pointer is over it, then outlined, and
/// sunk while its state is on.
@MainActor
final class RowButton: ChromeControl {
    var isOn = false {
        didSet { stateChanged() }
    }
    var icon: Icons.Name {
        didSet {
            if icon != oldValue {
                iconView.image = Icons.image(icon, size: 13)
            }
        }
    }
    private let iconView = NSImageView()
    static let size: CGFloat = 22

    init(icon: Icons.Name) {
        self.icon = icon
        super.init(frame: .zero)
        wantsLayer = true
        layer?.cornerRadius = 6
        iconView.image = Icons.image(icon, size: 13)
        iconView.contentTintColor = Palette.ink
        iconView.translatesAutoresizingMaskIntoConstraints = false
        addSubview(iconView)
        NSLayoutConstraint.activate([
            widthAnchor.constraint(equalToConstant: Self.size),
            heightAnchor.constraint(equalToConstant: Self.size),
            iconView.centerXAnchor.constraint(equalTo: centerXAnchor),
            iconView.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
        setAccessibilityRole(.button)
        stateChanged()
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("RowButton is not used from Interface Builder")
    }

    override var toolTip: String? {
        didSet { setAccessibilityLabel(toolTip) }
    }

    override func layout() {
        super.layout()
        let scale = window?.backingScaleFactor ?? 2
        layer?.borderWidth = (1.25 * scale).rounded(.up) / scale
    }

    override func stateChanged() {
        let outlined = isOn || isHovering
        let fill: NSColor = isOn ? Palette.sheetSunk : (isHovering ? Palette.sheet : .clear)
        Motion.animate {
            layer?.backgroundColor = fill.cgColor
            layer?.borderColor = outlined ? Palette.ink.cgColor : NSColor.clear.cgColor
        }
    }
}

/// A part's colour as a small ink-bordered tile, split on the diagonal into the colour and a
/// slightly darker shade of it, like a printed colour chip.
@MainActor
final class SwatchView: NSView {
    private let shade = CALayer()
    private let light = CAShapeLayer()
    private var size: NSLayoutConstraint?
    private var small = false

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.masksToBounds = true
        layer?.borderColor = Palette.ink.cgColor
        layer?.addSublayer(shade)
        layer?.addSublayer(light)
        let size = widthAnchor.constraint(equalToConstant: 12)
        self.size = size
        NSLayoutConstraint.activate([size, heightAnchor.constraint(equalTo: widthAnchor)])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("SwatchView is not used from Interface Builder")
    }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    /// Shows a colour, or a neutral tile while the colour is not yet known.
    func show(_ color: NSColor?, small: Bool) {
        self.small = small
        size?.constant = small ? 9 : 12
        let base = color ?? Palette.sheetSunk
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        light.fillColor = base.cgColor
        shade.backgroundColor = (base.blended(withFraction: 0.16, of: Palette.ink) ?? base).cgColor
        CATransaction.commit()
        needsLayout = true
    }

    override func layout() {
        super.layout()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        let scale = window?.backingScaleFactor ?? 2
        layer?.borderWidth = (1.25 * scale).rounded(.up) / scale
        layer?.cornerRadius = small ? 2 : 3
        shade.frame = bounds
        light.frame = bounds
        // The colour fills the top left, up to a line across the diagonal 55% of the way along.
        let s = bounds.width
        let path = CGMutablePath()
        path.move(to: CGPoint(x: 0, y: s))
        path.addLine(to: CGPoint(x: s, y: s))
        path.addLine(to: CGPoint(x: s, y: s - 0.1 * s))
        path.addLine(to: CGPoint(x: 0.1 * s, y: 0))
        path.addLine(to: CGPoint(x: 0, y: 0))
        path.closeSubpath()
        light.path = path
        CATransaction.commit()
    }
}

/// The tree's small drawings, from the shared icons, as template images so they take the ink colour.
@MainActor
enum TreeGlyph {
    /// Two linked hexagons: parts joined into an assembly.
    static let assembly = Icons.image(.assembly, size: 16)
    static let closed = Icons.image(.chevron, size: 12)
    static let open = Icons.image(.chevron, size: 12, turned: true)
    static let hidden = Icons.image(.eyeSlash, size: 12)
    static let ghosted = Icons.image(.ghost, size: 12)
    /// A circle, half filled: some of what is under the row is hidden or ghosted.
    static let mixed = Icons.image(.seeThrough, size: 12)
    static let document = Icons.image(.file, size: 14)
    static let folder = Icons.image(.folder, size: 14)
    static let file = Icons.image(.cube, size: 14)
    static let layer = Icons.image(.layer, size: 16)
    /// An annotation item one of whose targets did not resolve.
    static let problem = Icons.image(.alert, size: 12)
}

/// An annotation item's tone: a round mark in the tone's colour, ink-bordered as a swatch is.
@MainActor
final class ToneMark: NSView {
    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.borderColor = Palette.ink.cgColor
        NSLayoutConstraint.activate([
            widthAnchor.constraint(equalToConstant: 10),
            heightAnchor.constraint(equalToConstant: 10),
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("ToneMark is not used from Interface Builder")
    }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    func show(_ color: NSColor?) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        layer?.backgroundColor = (color ?? Palette.sheetSunk).cgColor
        CATransaction.commit()
    }

    override func layout() {
        super.layout()
        let scale = window?.backingScaleFactor ?? 2
        layer?.borderWidth = (1.25 * scale).rounded(.up) / scale
        layer?.cornerRadius = bounds.width / 2
    }
}
