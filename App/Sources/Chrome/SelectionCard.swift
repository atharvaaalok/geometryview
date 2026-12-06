import AppKit
import GeometryViewEngine

/// What is selected: its name and place in the assembly, how much of it, and what to do with it.
@MainActor
final class SelectionCard: StickerCard {
    private let kind = NSTextField(labelWithString: "")
    private let name = NSTextField(wrappingLabelWithString: "")
    private let path = NSTextField(wrappingLabelWithString: "")
    private let faces = Stat(unit: "faces")
    private let bodies = Stat(unit: "bodies")
    // Triangle mode: the last triangle clicked, corner by corner, and what to do with them.
    private let details = NSTextField(wrappingLabelWithString: "")
    private var stats = NSStackView()
    private var hideRow = NSStackView()
    private var triangleRow = NSStackView()
    private var triangles: [PickedTriangle] = []

    var onAction: ((GeoAction) -> Void)?

    init() {
        super.init()
        kind.font = Typography.font(Typography.textExtraSmall, .medium)
        kind.textColor = Palette.muted
        name.font = Typography.font(Typography.textLarge, .semibold)
        name.textColor = Palette.ink
        path.font = Typography.font(Typography.textExtraSmall)
        path.textColor = Palette.muted
        for label in [name, path] {
            label.preferredMaxLayoutWidth = 256
            label.alignment = .left
        }

        let head = NSStackView(views: [kind, name, path])
        head.orientation = .vertical
        head.alignment = .leading
        head.spacing = 3

        details.font = Typography.font(Typography.textExtraSmall)
        details.textColor = Palette.ink
        details.preferredMaxLayoutWidth = 256
        details.alignment = .left
        details.isSelectable = true
        details.isHidden = true

        stats = NSStackView(views: [faces, bodies])
        stats.orientation = .horizontal
        stats.distribution = .fillEqually
        stats.alignment = .top
        stats.spacing = 16

        let hide = PillButton(title: "Hide", help: "Hide the selection")
        let ghost = PillButton(title: "Ghost", help: "Ghost the selection")
        let isolate = PillButton(title: "Isolate", help: "Hide everything else")
        let fit = PillButton(title: "Fit to selection", help: "Frame the selection")
        for (button, action) in [
            (hide, GeoActionHideSelection), (ghost, GeoActionGhostSelection),
            (isolate, GeoActionIsolate), (fit, GeoActionFitSelection),
        ] {
            button.onPress = { [weak self] in self?.onAction?(action) }
        }
        let row = NSStackView(views: [hide, ghost, isolate])
        row.orientation = .horizontal
        row.distribution = .fillEqually
        row.spacing = 6
        hideRow = row
        let copy = PillButton(title: "Copy", help: "Copy the triangles' corners, tab-separated")
        let clear = PillButton(title: "Clear", help: "Clear the selection (Esc)")
        copy.onPress = { [weak self] in self?.copyTriangles() }
        clear.onPress = { [weak self] in self?.onAction?(GeoActionClearSelection) }
        triangleRow = NSStackView(views: [copy, clear])
        triangleRow.orientation = .horizontal
        triangleRow.distribution = .fillEqually
        triangleRow.spacing = 6
        triangleRow.isHidden = true
        let actions = NSStackView(views: [row, triangleRow, fit])
        actions.orientation = .vertical
        actions.spacing = 6
        actions.alignment = .width
        for button in [hide, ghost, isolate, fit, copy, clear] {
            button.setContentHuggingPriority(.defaultLow, for: .horizontal)
        }

        let rule = NSBox()
        rule.boxType = .custom
        rule.borderWidth = 0
        rule.fillColor = Palette.ink
        let stack = NSStackView(views: [head, rule, stats, details, actions])
        stack.orientation = .vertical
        stack.alignment = .width
        stack.spacing = 12
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            rule.heightAnchor.constraint(equalToConstant: Metrics.line),
            // Every section spans the card, so text starts at its left edge.
            head.widthAnchor.constraint(equalTo: stack.widthAnchor),
            rule.widthAnchor.constraint(equalTo: stack.widthAnchor),
            stats.widthAnchor.constraint(equalTo: stack.widthAnchor),
            details.widthAnchor.constraint(equalTo: stack.widthAnchor),
            actions.widthAnchor.constraint(equalTo: stack.widthAnchor),
            row.widthAnchor.constraint(equalTo: actions.widthAnchor),
            triangleRow.widthAnchor.constraint(equalTo: actions.widthAnchor),
            fit.widthAnchor.constraint(equalTo: actions.widthAnchor),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 14),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -14),
            stack.topAnchor.constraint(equalTo: topAnchor, constant: 12),
            stack.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -14),
        ])
        isHidden = true
    }

    /// Shows the summary, naming the focus row from `tree`, or hides the card if nothing is
    /// selected. In triangle mode, `triangles` are what is selected.
    func show(_ summary: GeoSelectionSummary, tree: TreeRows, triangles: [PickedTriangle]? = nil) {
        if let triangles {
            showTriangles(triangles, tree: tree)
            return
        }
        setTriangleLayout(false)
        guard summary.occurrences > 0 else {
            isHidden = true
            return
        }
        let mode = ["FACE", "BODY", "PART"][Int(min(summary.mode, 2))]
        kind.stringValue =
            summary.occurrences > 1 ? "\(mode) · \(summary.occurrences) BODIES" : mode
        if summary.node != UInt32.max {
            let row = TreeRow(document: summary.document, node: summary.node, depth: 0)
            name.stringValue = tree.name(of: row)
            path.stringValue = tree.path(of: row)
        } else {
            name.stringValue = "Selection"
            path.stringValue = ""
        }
        faces.value = summary.faces
        bodies.value = summary.occurrences
        isHidden = false
    }

    // ---- Triangle mode ------------------------------------------------------------------------

    private func setTriangleLayout(_ on: Bool) {
        stats.isHidden = on
        hideRow.isHidden = on
        details.isHidden = !on
        triangleRow.isHidden = !on
    }

    /// The last triangle clicked, with how many are selected and their area, or hides the card.
    private func showTriangles(_ all: [PickedTriangle], tree: TreeRows) {
        triangles = all
        guard let last = all.last else {
            isHidden = true
            return
        }
        setTriangleLayout(true)
        kind.stringValue = all.count > 1 ? "TRIANGLE · \(all.count) SELECTED" : "TRIANGLE"
        name.stringValue = last.number.map { "Triangle \(($0 + 1).formatted())" } ?? "Triangle"
        if let node = last.node {
            let row = TreeRow(document: last.document, node: node, depth: 0)
            path.stringValue = [tree.path(of: row), tree.name(of: row)]
                .filter { !$0.isEmpty }.joined(separator: " / ")
        } else {
            path.stringValue = ""
        }
        details.stringValue = Self.describe(last, of: all)
        isHidden = false
    }

    /// Corners, normal, area and sides, aligned in columns.
    static func describe(_ t: PickedTriangle, of all: [PickedTriangle]) -> String {
        let number = { (v: Double) in String(format: "%.6g", abs(v) < 1e-12 ? 0 : v) }
        let column = { (v: Double) in number(v).padding(toLength: 11, withPad: " ", startingAt: 0) }
        let point = { (p: SIMD3<Double>) in column(p.x) + column(p.y) + number(p.z) }
        var lines: [String] = []
        for (label, corner) in zip(["A", "B", "C"], t.corners) {
            lines.append("\(label)  " + point(corner))
        }
        lines.append("n  " + point(t.normal))
        let side = { (i: Int, j: Int) in
            let d = t.corners[i] - t.corners[j]
            return number((d * d).sum().squareRoot())
        }
        lines.append("AB \(side(0, 1))  BC \(side(1, 2))  CA \(side(2, 0))")
        lines.append("Area \(number(t.area))")
        if all.count > 1 {
            lines.append("All \(all.count): area \(number(all.reduce(0) { $0 + $1.area }))")
        }
        if !t.exact {
            lines.append("≈ as drawn, to the cache's precision")
        }
        return lines.joined(separator: "\n")
    }

    /// Every selected triangle, a row each, tab-separated, for a spreadsheet.
    static func table(_ all: [PickedTriangle]) -> String {
        var rows = ["triangle\tax\tay\taz\tbx\tby\tbz\tcx\tcy\tcz\tnx\tny\tnz\tarea"]
        for t in all {
            var fields = [t.number.map { String($0 + 1) } ?? ""]
            for p in t.corners + [t.normal] {
                fields += [p.x, p.y, p.z].map { String($0) }
            }
            fields.append(String(t.area))
            rows.append(fields.joined(separator: "\t"))
        }
        return rows.joined(separator: "\n") + "\n"
    }

    private func copyTriangles() {
        guard !triangles.isEmpty else {
            return
        }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(Self.table(triangles), forType: .string)
    }

    @MainActor
    private final class Stat: NSView {
        var value: UInt32 = 0 {
            didSet { number.stringValue = value.formatted() }
        }
        private let number = NSTextField(labelWithString: "0")

        init(unit: String) {
            super.init(frame: .zero)
            number.font = Typography.font(Typography.textStat, .semibold)
            number.textColor = Palette.ink
            let label = NSTextField(labelWithString: unit)
            label.font = Typography.font(Typography.textSmall, .medium)
            label.textColor = Palette.inkSoft
            let stack = NSStackView(views: [number, label])
            stack.orientation = .vertical
            stack.alignment = .leading
            stack.spacing = 0
            stack.translatesAutoresizingMaskIntoConstraints = false
            addSubview(stack)
            NSLayoutConstraint.activate([
                stack.leadingAnchor.constraint(equalTo: leadingAnchor),
                stack.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor),
                stack.topAnchor.constraint(equalTo: topAnchor),
                stack.bottomAnchor.constraint(equalTo: bottomAnchor),
            ])
        }

        @available(*, unavailable)
        required init?(coder: NSCoder) {
            fatalError("Stat is not used from Interface Builder")
        }
    }
}
