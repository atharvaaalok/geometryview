import AppKit
import GeometryViewEngine

/// The Annotations list in the Structure card: each layer shown, which its eye hides or shows and
/// its row folds, then its items, each with its tone's mark and its title. Choosing an item focuses
/// it, and choosing it again leaves it; the item focused is drawn as selected. An item's row under
/// the pointer previews it in the view, and an item hovered there lights its row. The page's list
/// (structure.js) is the same.
@MainActor
final class AnnotationList: NSView, NSTableViewDataSource, NSTableViewDelegate,
    NSTextFieldDelegate
{
    private let engine: EngineHandle
    private let searchBox = SearchBox(placeholder: "Search annotations")
    /// The match Return last focused, among the rows the search keeps.
    private var matchIndex = -1
    private(set) var rows = AnnotationRows()
    private let table = TreeTableView()
    private let scroll = NSScrollView()
    private(set) var focus: AnnotationFocus?
    /// The item hovered in the view, its row lit.
    private var highlighted: (layer: String, item: String)?
    /// The colour of tone `tone` in the style drawn now.
    var toneColor: ((Int) -> NSColor?)?

    init(engine: EngineHandle) {
        self.engine = engine
        super.init(frame: .zero)
        let column = NSTableColumn(identifier: .init("name"))
        table.addTableColumn(column)
        table.headerView = nil
        table.rowHeight = StructureCard.rowHeight
        table.intercellSpacing = .zero
        table.backgroundColor = .clear
        table.style = .plain
        table.selectionHighlightStyle = .none
        table.dataSource = self
        table.delegate = self
        table.target = self
        table.action = #selector(rowClicked)
        table.onToggle = { [weak self] row in self?.fold(row) }
        table.onHover = { [weak self] row in self?.hover(row) }
        table.isLit = { [weak self] row in self?.isHighlighted(row) ?? false }
        table.leavesKeysToView = true
        scroll.documentView = table
        scroll.contentView.postsBoundsChangedNotifications = true
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(scrolled),
            name: NSView.boundsDidChangeNotification,
            object: scroll.contentView
        )
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        scroll.scrollerStyle = .overlay
        scroll.translatesAutoresizingMaskIntoConstraints = false
        addSubview(scroll)
        searchBox.field.delegate = self
        searchBox.translatesAutoresizingMaskIntoConstraints = false
        ChromeLayout.name(searchBox, "annotations.search")
        addSubview(searchBox)
        NSLayoutConstraint.activate([
            searchBox.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 2),
            searchBox.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -2),
            searchBox.topAnchor.constraint(equalTo: topAnchor),
            scroll.leadingAnchor.constraint(equalTo: leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: trailingAnchor),
            scroll.topAnchor.constraint(equalTo: searchBox.bottomAnchor, constant: 8),
            scroll.bottomAnchor.constraint(equalTo: bottomAnchor),
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("AnnotationList is not used from Interface Builder")
    }

    /// The engine's list of layers.
    func layersChanged(_ list: String) {
        rows.set(list: list)
        table.reloadData()
        Automation.passOverItems(self)
    }

    /// The pointer over row `index`, or off the list, as a check passes it (Automation).
    func passPointer(over index: Int?) {
        table.setHoveredRow(index ?? -1)
    }

    /// The item focused, from the engine: drawn as selected, and revealed.
    func focusChanged(_ focus: AnnotationFocus?) {
        self.focus = focus
        if let focus, let row = rows.reveal(layer: focus.layer, item: focus.item) {
            table.reloadData()
            table.scrollRowToVisible(row)
        } else {
            table.reloadData()
        }
    }

    /// The item hovered in the view, or nil: its row is lit.
    func highlight(layer: String?, item: String?) {
        highlighted = layer.flatMap { layer in item.map { (layer, $0) } }
        table.refreshHover()
    }

    /// Repaints the rows in view: the tones' colours follow the style.
    func looksChanged() {
        table.reloadData()
    }

    // MARK: Interaction

    @objc private func rowClicked() {
        let index = table.clickedRow
        guard index >= 0, index < rows.rows.count else {
            return
        }
        let row = rows.rows[index]
        let layer = rows.layers[row.layer]
        guard let item = row.item else {
            if row.heading == nil {
                fold(index)
            }
            return
        }
        guard layer.shown else {
            return
        }
        if isFocused(row) {
            engine.perform(GeoActionLeaveFocus)
        } else {
            engine.focus(layer: layer.id, item: layer.items[item].id)
        }
    }

    /// The item under the pointer here, which the view shows as its focus would.
    private func hover(_ index: Int?) {
        guard let index, index < rows.rows.count, let item = rows.rows[index].item else {
            engine.hoverItem(layer: nil, item: nil)
            return
        }
        let layer = rows.layers[rows.rows[index].layer]
        engine.hoverItem(layer: layer.id, item: layer.items[item].id)
    }

    private func isHighlighted(_ index: Int) -> Bool {
        guard let highlighted, index < rows.rows.count, let item = rows.rows[index].item else {
            return false
        }
        let layer = rows.layers[rows.rows[index].layer]
        return layer.id == highlighted.layer && layer.items[item].id == highlighted.item
    }

    private func fold(_ index: Int) {
        guard index >= 0, index < rows.rows.count, rows.rows[index].item == nil,
            rows.rows[index].heading == nil
        else {
            return
        }
        rows.toggle(rows.rows[index].layer)
        table.reloadData()
    }

    private func isFocused(_ row: AnnotationRows.Row) -> Bool {
        guard let focus, let item = row.item else {
            return false
        }
        let layer = rows.layers[row.layer]
        return focus.layer == layer.id && focus.item == layer.items[item].id
    }

    @objc private func scrolled() {
        table.syncPointer()
    }

    // MARK: Search

    func controlTextDidChange(_ notification: Notification) {
        searchChanged()
    }

    /// Searches the list for `text`, as typing it does.
    func search(for text: String) {
        searchBox.field.stringValue = text
        searchChanged()
    }

    /// The rows as the list shows them, a group's heading after `# `, for the app's checks.
    var listed: [String] {
        rows.rows.map { row in
            let layer = rows.layers[row.layer]
            if let heading = row.heading {
                return "# " + heading
            }
            return row.item.map { layer.items[$0].title } ?? layer.title
        }
    }

    private func searchChanged() {
        rows.search(searchBox.field.stringValue)
        matchIndex = -1
        searchBox.match.stringValue =
            rows.query.isEmpty ? "" : rows.found == 0 ? "no match" : "\(rows.found) found"
        table.reloadData()
    }

    func controlTextDidEndEditing(_ notification: Notification) {
        searchBox.editingEnded()
    }

    /// Escape clears the search, as on the page; Return focuses each item it keeps in turn.
    func control(_ control: NSControl, textView: NSTextView, doCommandBy selector: Selector)
        -> Bool
    {
        if selector == #selector(NSResponder.cancelOperation(_:)) {
            search(for: "")
            return true
        }
        let found = rows.rows.indices.filter { rows.rows[$0].item != nil }
        guard selector == #selector(NSResponder.insertNewline(_:)), !rows.query.isEmpty,
            !found.isEmpty
        else {
            return false
        }
        matchIndex = (matchIndex + 1) % found.count
        let row = rows.rows[found[matchIndex]]
        let layer = rows.layers[row.layer]
        if layer.shown, let item = row.item {
            engine.focus(layer: layer.id, item: layer.items[item].id)
        }
        searchBox.match.stringValue = "\(matchIndex + 1) of \(found.count)"
        table.scrollRowToVisible(found[matchIndex])
        return true
    }

    // MARK: Table

    func numberOfRows(in tableView: NSTableView) -> Int {
        rows.rows.count
    }

    func tableView(_ tableView: NSTableView, shouldSelectRow row: Int) -> Bool {
        false
    }

    func tableView(_ tableView: NSTableView, rowViewForRow row: Int) -> NSTableRowView? {
        let view = TreeRowView()
        view.isChosen = row < rows.rows.count && isFocused(rows.rows[row])
        return view
    }

    func tableView(_ tableView: NSTableView, didAdd rowView: NSTableRowView, forRow row: Int) {
        (rowView as? TreeRowView)?.isHovered = table.isHovered(row)
    }

    func tableView(
        _ tableView: NSTableView,
        viewFor tableColumn: NSTableColumn?,
        row index: Int
    ) -> NSView? {
        let cell =
            tableView.makeView(withIdentifier: TreeCell.identifier, owner: nil) as? TreeCell
            ?? TreeCell()
        let row = rows.rows[index]
        let layer = rows.layers[row.layer]
        if let heading = row.heading {
            // A group's heading: its name, muted, and how many it holds.
            cell.configure(
                name: heading,
                depth: 1,
                mark: .none,
                isDocument: false,
                disclosure: .none,
                count: "\(layer.items.filter { $0.group == heading }.count)",
                state: nil,
                actions: [],
                tone: .message
            )
        } else if let item = row.item.map({ layer.items[$0] }) {
            // An item: its tone's mark and title, and while focused on one of the places it
            // names, which.
            var count = ""
            if isFocused(row), let placement = focus?.placement,
                let placements = focus?.placements
            {
                count = "\(placement) of \(placements)"
            }
            cell.configure(
                name: item.title,
                depth: item.group.isEmpty ? 1 : 2,
                mark: .tone(toneColor?(item.tone)),
                isDocument: false,
                disclosure: .none,
                count: count,
                state: nil,
                actions: [],
                tone: layer.shown ? .normal : .struck,
                problem: item.problem && count.isEmpty
            )
        } else {
            // The layer's own row: folds its items away, and its eye hides or shows it.
            cell.configure(
                name: layer.title,
                depth: 0,
                mark: .layer,
                isDocument: true,
                disclosure: rows.isExpanded(row.layer) ? .open : .closed,
                count: layer.resolved ? "\(layer.items.count)" : "…",
                state: layer.shown ? GeoNodeShown : GeoNodeHidden,
                actions: [.hide],
                hideHelp: ("Hide this layer", "Show this layer")
            )
        }
        cell.showsActions = table.isUnderPointer(index)
        cell.onAction = { [weak self, weak cell] _ in
            guard let self, let cell else {
                return
            }
            let index = table.row(for: cell)
            guard index >= 0, index < rows.rows.count else {
                return
            }
            let layer = rows.layers[rows.rows[index].layer]
            engine.showAnnotations(layer.id, shown: !layer.shown)
        }
        return cell
    }
}

/// The foot of the Annotations list: how the rest of the model shows while an item is focused,
/// quiet, glass or hidden, remembered across launches.
@MainActor
final class ContextFooter: NSView {
    static let contexts: [GeoFocusContext] = [GeoFocusQuiet, GeoFocusGlass, GeoFocusHidden]
    private static let key = "annotations.context"

    var onChange: ((GeoFocusContext) -> Void)?
    private let rule = NSView()
    private let label = NSTextField(labelWithString: "Around a focused item")
    private let pill = SegmentedPill(
        ["Quiet", "Glass", "Hidden"],
        selected: 0,
        help: "How the rest shows while an item is focused"
    )

    /// The context last chosen here.
    static var saved: GeoFocusContext {
        let name = UserDefaults.standard.string(forKey: key)
        return contexts[["quiet", "glass", "hidden"].firstIndex { $0 == name } ?? 0]
    }

    override init(frame: NSRect) {
        super.init(frame: frame)
        rule.wantsLayer = true
        rule.layer?.backgroundColor = Palette.rule.cgColor
        label.font = Typography.font(Typography.textSmall, .medium)
        label.textColor = Palette.ink
        ChromeLayout.name(label, "structure.contextLabel")
        ChromeLayout.name(pill, "structure.context")
        pill.selected = Self.contexts.firstIndex(of: Self.saved) ?? 0
        pill.onChange = { [weak self] index in
            UserDefaults.standard.set(["quiet", "glass", "hidden"][index], forKey: Self.key)
            self?.onChange?(Self.contexts[index])
        }
        for view in [rule, label, pill] as [NSView] {
            view.translatesAutoresizingMaskIntoConstraints = false
            addSubview(view)
        }
        NSLayoutConstraint.activate([
            rule.leadingAnchor.constraint(equalTo: leadingAnchor),
            rule.trailingAnchor.constraint(equalTo: trailingAnchor),
            rule.topAnchor.constraint(equalTo: topAnchor),
            rule.heightAnchor.constraint(equalToConstant: Metrics.line),
            label.leadingAnchor.constraint(equalTo: leadingAnchor),
            label.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor),
            label.topAnchor.constraint(equalTo: rule.bottomAnchor, constant: 10),
            pill.leadingAnchor.constraint(equalTo: leadingAnchor),
            pill.topAnchor.constraint(equalTo: label.bottomAnchor, constant: 8),
            pill.bottomAnchor.constraint(equalTo: bottomAnchor),
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("ContextFooter is not used from Interface Builder")
    }

    /// Shows `context` as chosen, without remembering it: an AI app's tool asked for it.
    func show(_ context: GeoFocusContext) {
        pill.selected = Self.contexts.firstIndex(of: context) ?? 0
    }
}
