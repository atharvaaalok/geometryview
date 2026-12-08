import AppKit

/// The annotation layers shown over the open files (Docs/api/annotations-1.md): files opened or
/// dropped, those beside a model, and those an AI app's tool sends. The engine reads and resolves
/// them; this finds the files, keeps the sandbox's grant to them while they show, and shows them
/// again when they change or the files they are on reopen.
///
/// The layers beside a model are its own, motor.annotations.json beside motor.step, and others
/// under its name, motor.<name>.annotations.json, as a linter writes. They are read where the app
/// may read the model's folder: one connected in the Library, which is watched, so one written
/// later shows too and one taken away goes. macOS grants a sandboxed app a file beside one the
/// person opened only when their names differ in the last extension alone (an item related to
/// it), which motor.annotations.json and motor.step don't, so a model opened from elsewhere shows
/// its layers once its folder is connected, or when a layer itself is opened or dropped.
///
/// Each file is a layer of its own: one whose id another file shown has takes -2, -3 … after it.
@MainActor
final class AnnotationLayers {
    /// The largest layer a viewer reads.
    static let maxBytes = 16 << 20

    /// Says why a layer file could not be read.
    var onFailure: ((String) -> Void)?

    private let engine: EngineHandle
    private var shown: [Shown] = []

    private struct Shown {
        var url: URL
        /// Whether its URL carried a grant this started using, to stop as it goes.
        var accessed: Bool
        /// Whether it was found beside a model rather than opened: gone, it goes quietly.
        var beside = false
        /// The id it shows under: its own, or one made unique; nil until read.
        var id: String?
    }

    init(engine: EngineHandle) {
        self.engine = engine
    }

    /// The layer files shown, to follow as they change.
    var urls: [URL] { shown.map(\.url) }

    /// The layer files opened or dropped, shown again with the files they were on: those beside
    /// the files are found again.
    var openedURLs: [URL] { shown.filter { !$0.beside }.map(\.url) }

    /// A file read as an annotation layer rather than a model: a JSON document.
    static func isLayer(_ url: URL) -> Bool {
        url.pathExtension.lowercased() == "json"
    }

    /// Whether `name` is a layer beside a model whose name without its extension is `stem`:
    /// motor.annotations.json or motor.<name>.annotations.json, the name without dots. `models`
    /// are the names in the same folder: motor.v2.annotations.json is motor.v2.step's own where
    /// that is there, not a layer named v2 on motor.step.
    nonisolated static func isBeside(_ name: String, stem: String, models: [String] = []) -> Bool {
        let suffix = ".annotations.json"
        guard name.count >= stem.count + suffix.count, name.hasPrefix(stem + "."),
            name.hasSuffix(suffix)
        else {
            return false
        }
        let between = name.dropFirst(stem.count).dropLast(suffix.count)
        if between.isEmpty {
            return true
        }
        guard between.count > 1, !between.dropFirst().contains(".") else {
            return false
        }
        let other = stem + between
        return !models.contains { model in
            let url = URL(fileURLWithPath: model)
            return ["step", "stp", "stl"].contains(url.pathExtension.lowercased())
                && url.deletingPathExtension().lastPathComponent == other
        }
    }

    /// Shows a layer file opened, dropped or sent: the grant came with its URL.
    func show(_ url: URL) {
        if let index = shown.firstIndex(where: { $0.url == url }) {
            read(at: index, quietly: false)
            return
        }
        shown.append(Shown(url: url, accessed: url.startAccessingSecurityScopedResource()))
        read(at: shown.count - 1, quietly: false)
    }

    /// Shows the layers beside `model` that the app may read. Most models have none, and most
    /// folders can't be read, so what can't be is passed over quietly.
    func showBeside(_ model: URL) {
        let folder = model.deletingLastPathComponent()
        let stem = model.deletingPathExtension().lastPathComponent
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: folder.path) else {
            return
        }
        for name in names.sorted() where Self.isBeside(name, stem: stem, models: names) {
            showFound(folder.appendingPathComponent(name))
        }
    }

    /// Shows a layer file again, if it is one shown: it changed on disk. One found beside a model
    /// that is gone takes its layer with it.
    func changed(_ path: String) -> Bool {
        guard let index = shown.firstIndex(where: { $0.url.path == path }) else {
            return false
        }
        if shown[index].beside, !FileManager.default.fileExists(atPath: path) {
            if let id = shown[index].id {
                engine.clearAnnotations(id)
            }
            shown.remove(at: index)
            return true
        }
        read(at: index, quietly: false)
        return true
    }

    /// Shows a layer file that appeared beside one of `models`; false if it is none, or can't be
    /// read.
    func appeared(_ path: String, beside models: [URL]) -> Bool {
        let name = (path as NSString).lastPathComponent
        let folder = (path as NSString).deletingLastPathComponent
        let here = (try? FileManager.default.contentsOfDirectory(atPath: folder)) ?? []
        guard
            models.contains(where: { model in
                let stem = model.deletingPathExtension().lastPathComponent
                return model.deletingLastPathComponent().path == folder
                    && Self.isBeside(name, stem: stem, models: here)
            })
        else {
            return false
        }
        return showFound(URL(fileURLWithPath: path))
    }

    /// Forgets every layer: what they were on closed.
    func reset() {
        for layer in shown where layer.accessed {
            layer.url.stopAccessingSecurityScopedResource()
        }
        shown = []
    }

    /// Shows a layer found beside a model, unless it shows already; false if it can't be read.
    @discardableResult
    private func showFound(_ url: URL) -> Bool {
        guard !shown.contains(where: { $0.url == url }) else {
            return false
        }
        shown.append(Shown(url: url, accessed: false, beside: true))
        guard read(at: shown.count - 1, quietly: true) else {
            shown.removeLast()
            return false
        }
        return true
    }

    /// Reads a layer file shown and hands it to the engine; false if it could not be read.
    @discardableResult
    private func read(at index: Int, quietly: Bool) -> Bool {
        let url = shown[index].url
        let failure: String
        do {
            let size = try url.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
            if size <= Self.maxBytes {
                engine.setAnnotations(unique(try Data(contentsOf: url), at: index))
                return true
            }
            failure = "\(url.lastPathComponent) is larger than a layer can be (16 MB)."
        } catch {
            failure = "\(url.lastPathComponent) could not be read."
        }
        if !quietly {
            onFailure?(failure)
        }
        return false
    }

    /// The layer at `index` under an id no other file shown has: its own, else with -2, -3 …
    /// after it. A layer that took another id takes the one it had away; one that can't be read
    /// keeps it, and the engine says what is wrong with it.
    private func unique(_ data: Data, at index: Int) -> Data {
        guard var layer = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
            let own = layer["id"] as? String
        else {
            return data
        }
        let others = shown.indices.filter { $0 != index }.compactMap { shown[$0].id }
        let id = Self.uniqueId(own, taken: Set(others))
        if let before = shown[index].id, before != id {
            engine.clearAnnotations(before)
        }
        shown[index].id = id
        guard id != own else {
            return data
        }
        layer["id"] = id
        return (try? JSONSerialization.data(withJSONObject: layer)) ?? data
    }

    /// The id a layer shows under: its own, unless another file shown has it, then with -2, -3 …
    /// after it. One in the form a program's layers take on the viewer, c1:…, is the file's:
    /// file-c1:…, so no program's layer replaces it, and it no program's.
    nonisolated static func uniqueId(_ own: String, taken: Set<String>) -> String {
        let base = fileId(own)
        var id = base
        var next = 2
        while taken.contains(id) {
            id = "\(base.prefix(60))-\(next)"
            next += 1
        }
        return id
    }

    /// A layer file's own id as it shows: file-c1:… for one in a program's form, c1:….
    nonisolated static func fileId(_ own: String) -> String {
        own.range(of: #"^c[0-9]+:"#, options: .regularExpression) != nil
            ? String("file-\(own)".prefix(64)) : own
    }
}

/// `--beside-check < Tests/data/beside-layers.json`: runs the cases the web viewer shares for the
/// layers beside a model and the ids they take, and exits 0 if all pass. Needs no window.
enum BesideCheck {
    static var isRequested: Bool { CommandLine.arguments.contains("--beside-check") }

    static func run() -> Int32 {
        let data = FileHandle.standardInput.readDataToEndOfFile()
        guard let shared = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
            let beside = shared["beside"] as? [[String: Any]],
            let unique = shared["unique"] as? [[String: Any]]
        else {
            print("beside-check: no cases on standard input")
            return 2
        }
        var failures = 0
        for test in beside {
            let name = test["name"] as? String ?? ""
            let stem = test["stem"] as? String ?? ""
            let models = test["models"] as? [String] ?? []
            if AnnotationLayers.isBeside(name, stem: stem, models: models) != test["is"] as? Bool {
                print("beside-check: FAILED \(name) beside \(stem)")
                failures += 1
            }
        }
        for test in unique {
            let own = test["id"] as? String ?? ""
            let id = AnnotationLayers.uniqueId(own, taken: Set(test["taken"] as? [String] ?? []))
            if id != test["is"] as? String {
                print("beside-check: FAILED \(own) took \(id)")
                failures += 1
            }
        }
        let count = beside.count + unique.count
        print("beside-check: \(count - failures) of \(count) passed")
        return failures == 0 ? 0 : 1
    }
}
