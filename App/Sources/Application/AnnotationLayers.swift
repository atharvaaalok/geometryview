import AppKit

/// The annotation layers shown over the open files (Docs/api/annotations-1.md): files opened or
/// dropped, the one beside a model, and those an AI app's tool sends. The engine reads and resolves
/// them; this finds the files, keeps the sandbox's grant to them while they show, and shows them
/// again when they change or the files they are on reopen.
///
/// The layer beside a model is read where the app may read the model's folder: one connected in
/// the Library. macOS grants a sandboxed app a file beside one the person opened only when their
/// names differ in the last extension alone (an item related to it), which motor.annotations.json
/// and motor.step don't, so a model opened from elsewhere shows its layer once its folder is
/// connected, or when the layer itself is opened or dropped.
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
    }

    init(engine: EngineHandle) {
        self.engine = engine
    }

    /// The layer files shown, to follow as they change.
    var urls: [URL] { shown.map(\.url) }

    /// A file read as an annotation layer rather than a model: a JSON document.
    static func isLayer(_ url: URL) -> Bool {
        url.pathExtension.lowercased() == "json"
    }

    /// The layer beside a model, which shows with it: motor.step's is motor.annotations.json.
    static func beside(_ model: URL) -> URL {
        model.deletingPathExtension().appendingPathExtension("annotations.json")
    }

    /// Shows a layer file opened, dropped or sent: the grant came with its URL.
    func show(_ url: URL) {
        if let layer = shown.first(where: { $0.url == url }) {
            read(layer.url, quietly: false)
            return
        }
        shown.append(Shown(url: url, accessed: url.startAccessingSecurityScopedResource()))
        read(url, quietly: false)
    }

    /// Shows the layer beside `model`, if there is one the app may read. Most models have none,
    /// so a layer that can't be read is passed over quietly.
    func showBeside(_ model: URL) {
        let url = Self.beside(model)
        guard !shown.contains(where: { $0.url == url }), read(url, quietly: true) else {
            return
        }
        shown.append(Shown(url: url, accessed: false))
    }

    /// Shows a layer file again, if it is one shown: it changed on disk.
    func changed(_ path: String) -> Bool {
        guard let layer = shown.first(where: { $0.url.path == path }) else {
            return false
        }
        read(layer.url, quietly: false)
        return true
    }

    /// Forgets every layer: what they were on closed.
    func reset() {
        for layer in shown where layer.accessed {
            layer.url.stopAccessingSecurityScopedResource()
        }
        shown = []
    }

    /// Reads a layer file and hands it to the engine; false if it could not be read.
    @discardableResult
    private func read(_ url: URL, quietly: Bool) -> Bool {
        let failure: String
        do {
            let size = try url.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
            if size <= Self.maxBytes {
                engine.setAnnotations(try Data(contentsOf: url))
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
}
