import Foundation

/// The annotation layers shown and their items, as the engine lists them
/// (GeoEventAnnotationLayers), in rows: each layer's own, then its items unless it is folded, each
/// group's under its heading. A search keeps the items whose title, label, group or id has it, in
/// every layer, folded or not. The page's AnnotationRows (structure.js) is the same.
struct AnnotationRows {
    struct Item {
        var id: String
        var title: String
        /// Its mark's tone: 0 critical, through 5 reference.
        var tone: Int
        /// One of its targets did not resolve.
        var problem: Bool
        /// The heading it is listed under; empty for none. The engine lists a group's items
        /// together, after those of none.
        var group: String = ""
        var label: String = ""

        /// Whether `query`, in lower case, is in its title, label, group or id.
        func matches(_ query: String) -> Bool {
            [title, label, group, id].contains { $0.lowercased().contains(query) }
        }
    }

    struct Layer {
        var id: String
        var title: String
        var shown: Bool
        /// Its report is in: every target resolved, or reported.
        var resolved: Bool
        var items: [Item]
    }

    /// A row: a layer's own, a group's heading, or one of its items.
    struct Row {
        var layer: Int
        var item: Int?
        var heading: String? = nil
    }

    static let tones = ["critical", "caution", "accent", "note", "partner", "reference"]

    private(set) var layers: [Layer] = []
    private(set) var rows: [Row] = []
    /// Ids of layers folded away.
    private var folded: Set<String> = []
    /// What the list is searched for, in lower case; empty for everything.
    private(set) var query = ""

    /// Takes the engine's list, keeping which layers are folded.
    mutating func set(list: String) {
        let object = try? JSONSerialization.jsonObject(with: Data(list.utf8))
        let entries = (object as? [String: Any])?["layers"] as? [[String: Any]] ?? []
        layers = entries.map { layer in
            let items = layer["items"] as? [[String: Any]] ?? []
            return Layer(
                id: layer["id"] as? String ?? "",
                title: layer["title"] as? String ?? "",
                shown: layer["shown"] as? Bool ?? true,
                resolved: layer["resolved"] as? Bool ?? false,
                items: items.map { item in
                    Item(
                        id: item["id"] as? String ?? "",
                        title: item["title"] as? String ?? "",
                        tone: Self.tones.firstIndex(of: item["tone"] as? String ?? "") ?? 3,
                        problem: item["problem"] as? Bool ?? false,
                        group: item["group"] as? String ?? "",
                        label: item["label"] as? String ?? ""
                    )
                }
            )
        }
        folded.formIntersection(layers.map(\.id))
        rebuild()
    }

    func isExpanded(_ layer: Int) -> Bool {
        layer < layers.count && (!query.isEmpty || !folded.contains(layers[layer].id))
    }

    /// Keeps the items `text` is in, or every item again when it is empty.
    mutating func search(_ text: String) {
        query = text.trimmingCharacters(in: .whitespaces).lowercased()
        rebuild()
    }

    /// How many items the search keeps.
    var found: Int { rows.filter { $0.item != nil }.count }

    mutating func toggle(_ layer: Int) {
        guard layer < layers.count else {
            return
        }
        let id = layers[layer].id
        if folded.remove(id) == nil {
            folded.insert(id)
        }
        rebuild()
    }

    /// The row of item `item` of layer `layer`, unfolding its layer.
    mutating func reveal(layer id: String, item: String) -> Int? {
        guard let layer = layers.firstIndex(where: { $0.id == id }) else {
            return nil
        }
        if folded.remove(id) != nil {
            rebuild()
        }
        return rows.firstIndex { row in
            row.layer == layer && row.item.map { layers[layer].items[$0].id == item } == true
        }
    }

    private mutating func rebuild() {
        rows = []
        for (index, layer) in layers.enumerated() {
            rows.append(Row(layer: index, item: nil))
            guard isExpanded(index) else {
                continue
            }
            var group = ""
            for (i, item) in layer.items.enumerated() where query.isEmpty || item.matches(query) {
                if !item.group.isEmpty && item.group != group {
                    rows.append(Row(layer: index, item: nil, heading: item.group))
                }
                group = item.group
                rows.append(Row(layer: index, item: i))
            }
        }
    }
}
