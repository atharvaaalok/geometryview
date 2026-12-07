import AppKit
import GeometryViewEngine

/// Shown while H or G is held, so the changed meaning of a click is never a surprise.
@MainActor
final class HoldHint: NSView {
    private let chip = Chip()
    /// Counts what the hint has shown, so a notice hides only if nothing came after it.
    private var shown = 0

    override init(frame: NSRect) {
        super.init(frame: frame)
        chip.translatesAutoresizingMaskIntoConstraints = false
        addSubview(chip)
        NSLayoutConstraint.activate([
            chip.leadingAnchor.constraint(equalTo: leadingAnchor),
            chip.trailingAnchor.constraint(equalTo: trailingAnchor),
            chip.topAnchor.constraint(equalTo: topAnchor),
            chip.bottomAnchor.constraint(equalTo: bottomAnchor),
        ])
        isHidden = true
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("HoldHint is not used from Interface Builder")
    }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    /// A word of what just happened, such as "Picture copied", for a moment.
    func notice(_ text: String, seconds: Double = 1.4) {
        chip.fillColor = Palette.sheet
        chip.setContent([Chip.text(text)])
        isHidden = false
        shown += 1
        let mine = shown
        DispatchQueue.main.asyncAfter(deadline: .now() + seconds) { [weak self] in
            if self?.shown == mine {
                self?.isHidden = true
            }
        }
    }

    func show(_ tool: GeoTool) {
        shown += 1
        switch tool {
        case GeoToolHide:
            chip.fillColor = Palette.tomatoWash
            chip.setContent([
                KeyCap("H"), Chip.text("Click to hide. Click again to peel the next layer."),
            ])
            isHidden = false
        case GeoToolGhost:
            chip.fillColor = Palette.sheet
            chip.setContent([
                KeyCap("G"), Chip.text("Click to ghost. Click a ghost to bring it back."),
            ])
            isHidden = false
        default:
            isHidden = true
        }
    }
}

/// The dashed frame shown while files are dragged over the window.
@MainActor
final class DropZone: NSView {
    private let border = CAShapeLayer()

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.backgroundColor = Palette.cream.withAlphaComponent(0.7).cgColor
        layer?.cornerRadius = 18
        border.fillColor = nil
        border.strokeColor = Palette.ink.cgColor
        border.lineWidth = 2
        border.lineDashPattern = [8, 6]
        layer?.addSublayer(border)
        let label = Chip.text(
            "Drop files to open them, or a folder to connect it. Hold ⌘ to add to what is shown.",
            weight: .semibold
        )
        label.font = Typography.font(Typography.textLarge, .semibold)
        label.translatesAutoresizingMaskIntoConstraints = false
        addSubview(label)
        NSLayoutConstraint.activate([
            label.centerXAnchor.constraint(equalTo: centerXAnchor),
            label.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
        isHidden = true
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("DropZone is not used from Interface Builder")
    }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func layout() {
        super.layout()
        border.path = CGPath(
            roundedRect: bounds.insetBy(dx: 1, dy: 1),
            cornerWidth: 18,
            cornerHeight: 18,
            transform: nil
        )
        border.frame = bounds
    }
}

/// Every key the viewer understands, from the same tables the keys are read from.
@MainActor
final class ShortcutsSheet: NSView {
    var onClose: (() -> Void)?

    /// Made anew each time it is filled: a grid can't remove a row holding a merged cell, as a
    /// program's name is.
    private var grid = NSGridView()
    private let stack = NSStackView()
    /// The keys programs' commands have, under each program's name, in the same grid.
    private var programs: [ProgramKeys] = []

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.backgroundColor = Palette.paper.withAlphaComponent(0.55).cgColor

        let card = StickerCard()
        card.translatesAutoresizingMaskIntoConstraints = false
        addSubview(card)
        let title = NSTextField(labelWithString: "Shortcuts")
        title.font = Typography.font(Typography.textLarge, .semibold)
        title.textColor = Palette.ink

        stack.addArrangedSubview(title)
        fillGrid()
        KeyMap.shared.onChange = { [weak self] in self?.fillGrid() }

        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 14
        stack.translatesAutoresizingMaskIntoConstraints = false
        card.addSubview(stack)
        NSLayoutConstraint.activate([
            card.centerXAnchor.constraint(equalTo: centerXAnchor),
            card.centerYAnchor.constraint(equalTo: centerYAnchor),
            stack.leadingAnchor.constraint(equalTo: card.leadingAnchor, constant: 20),
            stack.trailingAnchor.constraint(equalTo: card.trailingAnchor, constant: -20),
            stack.topAnchor.constraint(equalTo: card.topAnchor, constant: 18),
            stack.bottomAnchor.constraint(equalTo: card.bottomAnchor, constant: -18),
        ])
        isHidden = true
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("ShortcutsSheet is not used from Interface Builder")
    }

    override func mouseDown(with event: NSEvent) {
        onClose?()
    }

    /// The rows, with keys read from the key map, so a rebound key shows as it is now.
    private func fillGrid() {
        grid.removeFromSuperview()
        grid = NSGridView()
        grid.rowSpacing = 8
        grid.columnSpacing = 12
        stack.addArrangedSubview(grid)
        let keys = KeyMap.shared
        let cap = { (action: KeyAction) in keys.chord(for: action)?.label ?? "—" }
        let entries: [([String], String)] = [
            (["Click"], "Select. Shift or ⌘ adds"),
            (
                [cap(.faceMode), cap(.bodyMode), cap(.partMode)],
                "Clicks select faces, bodies or parts"
            ),
            ([cap(.triangleMode)], "Clicks select a mesh's triangles"),
            ([cap(.holdHide), "Click"], "Hide what you click"),
            ([cap(.holdGhost), "Click"], "Ghost, or bring back a ghost"),
            ([cap(.showAll)], "Show everything, ghosts included"),
            ([cap(.unghostAll)], "Unghost everything"),
            ([cap(.isolate)], "Isolate the selection"),
            (["⌘", "Z"], "Undo, with ⇧ to redo"),
            ([cap(.fit)], "Fit to view"),
            ([cap(.toggleProjection)], "Orthographic or perspective"),
            ([cap(.seeThrough)], "See through the housing"),
            ([cap(.triangles)], "Show the triangles, or hide them"),
            ([cap(.section)], "Section across X"),
            ([cap(.clearSelection)], "Close a card, leave a focus, or clear the selection"),
            (
                [cap(.nextItem)],
                "Focus the next annotation item, with \(cap(.previousItem)) the one before"
            ),
            (
                [cap(.nextPlacement)],
                "Frame the next place the item names, with \(cap(.previousPlacement)) back"
            ),
            (["⌘", "W"], "Close the file"),
            (["⌘", "["], "Back, with ] to go forward"),
            (["⌘", "C"], "Copy a picture of the view"),
            (["⌘", "S"], "Save a picture of the view"),
            (["⌃⌘", "S"], "Hide or show the sidebar"),
            ([cap(.shortcuts)], "This sheet"),
        ]
        for (keyLabels, meaning) in entries {
            let caps = NSStackView(views: keyLabels.map { KeyCap($0) })
            caps.spacing = 4
            grid.addRow(with: [caps, Chip.text(meaning)])
        }
        grid.column(at: 0).xPlacement = .trailing
        for program in programs where !program.commands.isEmpty {
            let name = NSTextField(labelWithString: program.name)
            name.font = Typography.font(Typography.textMedium, .semibold)
            name.textColor = Palette.ink
            let row = grid.addRow(with: [name, NSGridCell.emptyContentView])
            row.mergeCells(in: NSRange(location: 0, length: 2))
            row.cell(at: 0).xPlacement = .leading
            row.topPadding = 6
            for (key, title) in program.commands {
                let cap =
                    key.hasPrefix("shift+") ? "⇧" + key.dropFirst(6).uppercased() : key.uppercased()
                grid.addRow(with: [KeyCap(cap), Chip.text(title)])
            }
        }
    }

    /// The keys programs' commands were given, in the programs' order.
    func setPrograms(_ programs: [ProgramKeys]) {
        guard programs != self.programs else {
            return
        }
        self.programs = programs
        fillGrid()
    }
}
