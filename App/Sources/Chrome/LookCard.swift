import AppKit

/// The style picker: how the model is drawn, what decides its colours and how ghosts look. It
/// opens above the toolbar and every row is also in the View menu.
@MainActor
final class LookCard: StickerCard {
    private let style = SegmentedPill(
        Look.Style.allCases.map(\.title),
        selected: 0,
        help: "Drawing style"
    )
    private let colour = SegmentedPill(
        Look.Colour.allCases.map(\.title),
        selected: 0,
        help: "What decides each part's colour"
    )
    private let ghosts = SegmentedPill(
        Look.Ghosts.allCases.map(\.title),
        selected: 0,
        help: "How ghosted parts look"
    )
    private let castShadow = SegmentedPill(["On", "Off"], selected: 0, help: "Cast shadow")
    private let grain = SegmentedPill(["On", "Off"], selected: 0, help: "Paper grain")
    private let wobble = SegmentedPill(
        ["Off", "Light", "More", "Most"],
        selected: 0,
        help: "Hand-drawn wobble"
    )
    private let colourNote = NSTextField(labelWithString: "")
    private var rowLabels: [String: NSTextField] = [:]
    /// The person's packages' styles, a row of their own, shown while there are some.
    private let extensionsRow = NSStackView()
    private var extensionsPill: SegmentedPill?
    private(set) var extensionStyles: [ExtensionStyle] = []

    private(set) var look = Look()
    var onChange: ((Look) -> Void)?

    init() {
        super.init()
        let title = NSTextField(labelWithString: "LOOK")
        title.font = Typography.font(Typography.textExtraSmall, .medium)
        title.textColor = Palette.muted
        colourNote.font = Typography.font(Typography.textExtraSmall)
        colourNote.textColor = Palette.muted

        let extensionsLabel = NSTextField(labelWithString: "Extensions")
        extensionsLabel.font = Typography.font(Typography.textSmall, .medium)
        extensionsLabel.textColor = Palette.ink
        extensionsLabel.translatesAutoresizingMaskIntoConstraints = false
        extensionsLabel.widthAnchor.constraint(equalToConstant: 92).isActive = true
        extensionsRow.addArrangedSubview(extensionsLabel)
        extensionsRow.orientation = .horizontal
        extensionsRow.spacing = 8
        extensionsRow.isHidden = true
        let stack = NSStackView(views: [
            title,
            row("Style", style),
            extensionsRow,
            row("Colour", colour),
            colourNote,
            row("Ghosts", ghosts),
            row("Shadow", castShadow),
            row("Grain", grain),
            row("Hand-drawn", wobble),
        ])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 10
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 16),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -16),
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 14),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -16),
        ])

        style.onChange = { [weak self] index in
            self?.edit { $0.choose(Look.Style.allCases[index]) }
        }
        colour.onChange = { [weak self] index in
            self?.edit { $0.colour = Look.Colour.allCases[index] }
        }
        ghosts.onChange = { [weak self] index in
            self?.edit { $0.ghosts = Look.Ghosts.allCases[index] }
        }
        castShadow.onChange = { [weak self] index in self?.edit { $0.shadow = index == 0 } }
        grain.onChange = { [weak self] index in self?.edit { $0.grain = index == 0 } }
        wobble.onChange = { [weak self] index in
            self?.edit { $0.wobble = Look.wobbleSteps[index] }
        }
    }

    private func row(_ label: String, _ control: NSView) -> NSView {
        let text = NSTextField(labelWithString: label)
        text.font = Typography.font(Typography.textSmall, .medium)
        text.textColor = Palette.ink
        text.translatesAutoresizingMaskIntoConstraints = false
        text.widthAnchor.constraint(equalToConstant: 92).isActive = true
        let row = NSStackView(views: [text, control])
        row.orientation = .horizontal
        row.spacing = 8
        rowLabels[label] = text
        return row
    }

    private func edit(_ change: (inout Look) -> Void) {
        var next = look
        change(&next)
        show(next)
        onChange?(next)
    }

    /// The person's packages' styles changed: their row is made again.
    func setExtensionStyles(_ styles: [ExtensionStyle]) {
        extensionStyles = styles
        extensionsPill?.removeFromSuperview()
        extensionsPill = nil
        if !styles.isEmpty {
            let pill = SegmentedPill(
                styles.map(\.name),
                selected: -1,
                help: "Styles from extensions"
            )
            pill.onChange = { [weak self] index in
                guard let self, index < self.extensionStyles.count else {
                    return
                }
                let chosen = self.extensionStyles[index]
                self.edit { $0.choose(chosen) }
            }
            extensionsRow.addArrangedSubview(pill)
            extensionsPill = pill
        }
        extensionsRow.isHidden = styles.isEmpty
        show(look)
    }

    /// Chooses the extension's style at `index`, as pressing it does.
    func pressExtensionStyle(at index: Int) {
        guard let pill = extensionsPill, index < extensionStyles.count, pill.selected != index
        else {
            return
        }
        pill.selected = index
        pill.onChange?(index)
    }

    /// Shows `newLook` without reporting it, for changes made elsewhere, such as the menu.
    func show(_ newLook: Look) {
        look = newLook
        let custom =
            newLook.custom.isEmpty ? nil : extensionStyles.firstIndex { $0.key == newLook.custom }
        style.selected = custom == nil ? newLook.style.rawValue : -1
        extensionsPill?.selected = custom ?? -1
        colour.selected = newLook.colour.rawValue
        ghosts.selected = Look.Ghosts.allCases.firstIndex(of: newLook.ghosts) ?? 0
        castShadow.selected = newLook.shadow ? 0 : 1
        grain.selected = newLook.grain ? 0 : 1
        wobble.selected = Look.wobbleSteps.firstIndex(of: newLook.wobble) ?? 0
        // What the style does not use is dimmed rather than hidden, so the card keeps its size and
        // nothing moves under the pointer.
        let drawn = custom.map { extensionStyles[$0] }
        let usesColour = drawn?.usesColour ?? newLook.style.usesColour
        enable("Colour", colour, usesColour)
        enable("Grain", grain, drawn?.hasGrain ?? newLook.style.hasGrain)
        enable("Hand-drawn", wobble, drawn?.canWobble ?? newLook.style.canWobble)
        colourNote.stringValue =
            usesColour
            ? newLook.colour.summary
            : "\(drawn?.name ?? newLook.style.title) draws every part alike."
    }

    private func enable(_ label: String, _ control: SegmentedPill, _ enabled: Bool) {
        control.isEnabled = enabled
        rowLabels[label]?.textColor = enabled ? Palette.ink : Palette.faint
    }
}
