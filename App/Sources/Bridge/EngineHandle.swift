import AppKit
import GeometryViewEngine
import QuartzCore

/// What the engine reports back to the interface.
enum EngineEvent: Sendable {
    case loading(document: UInt32, name: String)
    case progress(document: UInt32, done: UInt32, total: UInt32)
    case modelReady(document: UInt32)
    case sceneReady
    case failed(document: UInt32, message: String)
    /// The tree row a selection belongs to, so the tree can reveal it, or nil when cleared.
    case selectionChanged(document: UInt32, node: UInt32?)
    /// The part under the pointer and the face within it, or nil.
    case hoverChanged(document: UInt32, node: UInt32?, face: UInt32)
    /// The annotation item hovered, its pin, label, marks, meshes or list row: no part then is.
    case itemHovered(layer: String, item: String)
    /// An item of an extension's drawing hovered (ADR 0023), as JSON {owner, drawing, item}.
    case drawingHovered(json: String)
    /// The colours standing for each part changed, with the style or the colour mode.
    case looksChanged
    /// What is hidden or ghosted changed. The counts are of bodies with anything hidden, and with
    /// anything ghosted.
    case visibilityChanged(hidden: UInt32, ghosted: UInt32)
    /// An annotation layer's report, as JSON (Docs/api/annotations-1.md, "The report"): how its
    /// targets resolved, or why it was refused.
    case annotations(report: String)
    /// The annotation item focused, or nil once the focus is left.
    case focusChanged(AnnotationFocus?)
    /// The annotation layers shown and their items, as JSON (GeoEventAnnotationLayers), for the
    /// Annotations list.
    case annotationLayers(list: String)
    /// The detail card's content changed, or there is none: read it with `detail()`.
    case detailChanged
    /// The answer to `ask`, as JSON (GeoEventAnswer).
    case answer(ask: UInt32, json: String)
    /// The camera as drawn, as JSON, while programs asked for it (GeoEventCameraMoved).
    case cameraMoved(json: String)
    /// The person clicked in the view: what is there, as JSON, while programs asked for it
    /// (GeoEventPicked).
    case picked(json: String)
    /// What programs' commands and panels came to, as JSON (GeoEventPrograms): each command's key
    /// or why it was refused, and what was left out; or why none could be read.
    case programs(report: String)
    /// The Programs view changed, or is empty: read it with `programs()`.
    case programsChanged
    /// The person used a program's command or control: what to tell its program, as JSON.
    case programCommand(json: String)
    /// Triangle mode's selection, or the triangle under the pointer, changed: how many are selected
    /// and whether one is under the pointer. Read them with `triangle(_:)`.
    case trianglesChanged(selected: UInt32, hovered: Bool)
    /// An extension's drawing's report, as JSON, for the request it was set with (GeoEventDrawing).
    case drawing(request: UInt32, report: String)
    /// A hook point programs answer asks what to do (GeoEventHookAsk): the ask's number, the
    /// GeoHook, and what is under the pointer, as JSON.
    case hookAsk(ask: UInt32, hook: UInt32, under: String)
    /// The pointer pressed, moved or released, while programs asked to hear it (GeoEventPointer).
    case pointer(json: String)
    /// A key nothing took, while programs asked to hear keys (GeoEventKey).
    case key(json: String)
}

/// A triangle of a mesh file, picked in triangle mode (GeoTriangleInfo).
struct PickedTriangle: Equatable, Sendable {
    var document: UInt32
    /// The body's tree row, or nil.
    var node: UInt32?
    /// Its facet's number in the file, from 0, or nil when not known.
    var number: UInt32?
    /// Whether the corners are the file's own numbers, not as drawn.
    var exact: Bool
    /// In the model's units, placed as shown, in the file's order.
    var corners: [SIMD3<Double>]
    /// Unit, from the corners' order.
    var normal: SIMD3<Double>
    var area: Double

    init(_ info: GeoTriangleInfo) {
        document = info.document
        node = info.node == UInt32.max ? nil : info.node
        number = info.number == UInt32.max ? nil : info.number
        exact = info.exact
        let c = info.corners
        corners = [
            SIMD3(c.0.0, c.0.1, c.0.2), SIMD3(c.1.0, c.1.1, c.1.2), SIMD3(c.2.0, c.2.1, c.2.2),
        ]
        normal = SIMD3(info.normal.0, info.normal.1, info.normal.2)
        area = info.area
    }
}

/// The annotation item focused: its layer's id and its own, and while the view frames one place it
/// names, which of how many.
struct AnnotationFocus: Equatable, Sendable {
    var layer: String
    var item: String
    /// The place framed, from 1, and how many the item has, once at one: places it gives, else
    /// placements of a part it names.
    var placement: Int?
    var placements: Int?
    /// The place's title, if it gives one.
    var title: String? = nil
}

/// Owns the engine's lifetime on the Swift side. All calls are non-blocking.
@MainActor
final class EngineHandle {
    private var engine: OpaquePointer?
    private let eventBox: EventBox

    /// Receives engine events on the main thread.
    var onEvent: ((EngineEvent) -> Void)? {
        didSet { eventBox.handler = onEvent }
    }

    init?() {
        let helper = HelperService.importer
        guard let library = Bundle.main.path(forResource: "default", ofType: "metallib") else {
            return nil
        }
        guard let caches = Self.cacheDirectory() else {
            return nil
        }

        let box = EventBox()
        eventBox = box
        let created = library.withCString { libraryPath in
            helper.withCString { helperPath in
                caches.withCString { cachePath -> OpaquePointer? in
                    var descriptor = GeoEngineDescriptor(
                        shader_library_path: libraryPath,
                        import_helper_path: helperPath,
                        cache_directory: cachePath,
                        event_callback: receiveEngineEvent,
                        event_context: Unmanaged.passUnretained(box).toOpaque()
                    )
                    return geo_engine_create(&descriptor)
                }
            }
        }
        guard let created else {
            return nil
        }
        engine = created
    }

    isolated deinit {
        geo_engine_destroy(engine)
    }

    private static func cacheDirectory() -> String? {
        let manager = FileManager.default
        guard
            let caches = manager.urls(for: .cachesDirectory, in: .userDomainMask).first?
                .appendingPathComponent("GeometryView", isDirectory: true)
        else {
            return nil
        }
        try? manager.createDirectory(at: caches, withIntermediateDirectories: true)
        return caches.path
    }

    func attach(layer: CAMetalLayer) {
        geo_engine_attach_layer(engine, Unmanaged.passUnretained(layer).toOpaque())
    }

    func resize(width: UInt32, height: UInt32, scale: Float) {
        geo_engine_resize(engine, width, height, scale)
    }

    func post(_ event: GeoPointerEvent) {
        var event = event
        geo_engine_post_pointer(engine, &event)
    }

    func reportLatency() {
        geo_engine_report_latency(engine)
    }

    func stats() -> GeoEngineStats {
        geo_engine_stats(engine)
    }

    func open(path: String) {
        geo_engine_open_file(engine, path)
    }

    func add(path: String) {
        geo_engine_add_file(engine, path)
    }

    /// Closes everything open, stopping its imports.
    func close() {
        geo_engine_close(engine)
    }

    func perform(_ action: GeoAction) {
        geo_engine_perform(engine, action)
    }

    func setSelectionMode(_ mode: GeoSelectionMode) {
        geo_engine_set_selection_mode(engine, mode)
    }

    func setTool(_ tool: GeoTool) {
        geo_engine_set_tool(engine, tool)
    }

    func setMouse(_ mouse: MouseSettings) {
        var settings = mouse.engineSettings
        geo_engine_set_mouse(engine, &settings)
    }

    func setSection(_ section: GeoSection) {
        var copy = section
        geo_engine_set_section(engine, &copy)
    }

    /// The gallery covers the viewport: no frames are drawn until it is uncovered.
    func setCovered(_ covered: Bool) {
        geo_engine_set_covered(engine, covered)
    }

    func setLook(_ look: Look) {
        var engineLook = look.engineLook
        geo_engine_set_look(engine, &engineLook)
    }

    /// Draws in an extension's style, over the look's own, or in the look's own again with none.
    func setStyleData(_ json: Data?) {
        guard let json, !json.isEmpty else {
            geo_engine_set_style_data(engine, nil, 0)
            return
        }
        json.withUnsafeBytes { bytes in
            geo_engine_set_style_data(
                engine,
                bytes.baseAddress?.assumingMemoryBound(to: CChar.self),
                bytes.count
            )
        }
    }

    /// Shows an annotation layer, a geometryview.annotations/1 document; one with the same id as a
    /// layer shown replaces it. Its report follows as an event.
    func setAnnotations(_ document: Data) {
        document.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_set_annotations(engine, text, bytes.count)
        }
    }

    /// Takes away the annotation layer `id`, or every layer.
    func clearAnnotations(_ id: String? = nil) {
        geo_engine_clear_annotations(engine, id)
    }

    /// Shows `owner`'s drawing (ADR 0023): draw.set's params as JSON. Its report comes as a
    /// `.drawing` event with `request`.
    func setDrawing(owner: String, request: UInt32, params: Data) {
        params.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_set_drawing(engine, owner, request, text, bytes.count)
        }
    }

    /// Takes away `owner`'s drawing `id`, or all of its drawings.
    func clearDrawings(owner: String, id: String? = nil) {
        geo_engine_clear_drawings(engine, owner, id)
    }

    /// Shows `owner`'s appearance (ADR 0023): appearance.set's params as JSON. Its report comes as
    /// a `.drawing` event with `request`, as a drawing's does.
    func setAppearance(owner: String, request: UInt32, params: Data) {
        params.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_set_appearance(engine, owner, request, text, bytes.count)
        }
    }

    /// Takes away `owner`'s appearance `id`, or all of its own.
    func clearAppearances(owner: String, id: String? = nil) {
        geo_engine_clear_appearances(engine, owner, id)
    }

    /// Which hook points programs answer, as GeoHook bits.
    func setHooks(_ hooks: UInt32) {
        geo_engine_set_hooks(engine, hooks)
    }

    /// Whom each hook point is asked of, by what is under the pointer, as JSON
    /// (geo_engine_set_hook_scopes).
    /// A session's views, focus and hover (geo_engine_present): `method` with its params as JSON,
    /// or "clear" for all of `owner`'s.
    func present(owner: String, method: String, params: Data) {
        params.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_present(engine, owner, method, text, bytes.count)
        }
    }

    func setHookScopes(_ json: Data) {
        json.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_set_hook_scopes(engine, text, bytes.count)
        }
    }

    /// `owner`'s answer to the hook ask `ask`, as JSON ("" for the default's).
    func answerHook(owner: String, ask: UInt32, answer: Data) {
        answer.withUnsafeBytes { bytes in
            let text = bytes.baseAddress?.assumingMemoryBound(to: CChar.self)
            geo_engine_answer_hook(engine, owner, ask, text, bytes.count)
        }
    }

    /// Focuses item `item` of layer `layer`; an empty item leaves the focus.
    func focus(layer: String, item: String) {
        geo_engine_focus(engine, layer, item)
    }

    /// The item whose list row is under the pointer, or nil for none.
    func hoverItem(layer: String?, item: String?) {
        geo_engine_hover_item(engine, layer ?? "", item ?? "")
    }

    func setFocusContext(_ context: GeoFocusContext) {
        geo_engine_set_focus_context(engine, context)
    }

    /// Frames the focused item's place `place`, from 1; 0 the whole item.
    func focusPlace(_ place: UInt32) {
        geo_engine_focus_place(engine, place)
    }

    /// Shows or hides the annotation layer `id`; the list of layers follows as an event.
    func showAnnotations(_ id: String, shown: Bool) {
        geo_engine_show_annotations(engine, id, shown)
    }

    /// The colour `style` marks annotation tone `tone` with (0 critical, through 5 reference).
    static func toneSwatch(style: GeoStyle, tone: Int) -> NSColor {
        let rgba = geo_tone_swatch(style, UInt32(tone))
        return NSColor(
            srgbRed: CGFloat(rgba & 0xFF) / 255,
            green: CGFloat((rgba >> 8) & 0xFF) / 255,
            blue: CGFloat((rgba >> 16) & 0xFF) / 255,
            alpha: 1
        )
    }

    /// Inks each triangle's sides, or stops.
    func setTriangles(_ shown: Bool) {
        geo_engine_set_triangles(engine, shown)
    }

    func selectNode(document: UInt32, node: UInt32, extend: Bool) {
        geo_engine_select_node(engine, document, node, extend)
    }

    func setOverlayShown(_ shown: Bool) {
        geo_engine_set_overlay_shown(engine, shown)
    }

    func setViewInsets(left: CGFloat, top: CGFloat, right: CGFloat, bottom: CGFloat) {
        geo_engine_set_view_insets(engine, Float(left), Float(top), Float(right), Float(bottom))
    }

    /// The detail card's content width, and what the card covers while an item is focused.
    func setDetail(width: CGFloat, right: CGFloat) {
        geo_engine_set_detail(engine, Float(width), 0, 0, Float(right), 0)
    }

    /// Folds the detail card to its head, or opens it whole; kept from item to item.
    func setDetailFolded(_ folded: Bool) {
        geo_engine_set_detail_folded(engine, folded)
    }

    /// The focused item's detail card as last laid out, or nil while nothing is focused.
    /// The focused item's facts as the detail card's Copy gives them: a line each, tab-separated.
    func detailFacts() -> String {
        String(cString: geo_engine_detail_facts(engine))
    }

    func detail() -> DisplayPanel? {
        var panel = GeoPanel()
        guard geo_engine_detail(engine, &panel) else {
            return nil
        }
        let items =
            panel.items.map { Array(UnsafeBufferPointer(start: $0, count: Int(panel.count))) }
            ?? []
        let text = panel.text.map { Data(bytes: $0, count: Int(panel.text_length)) } ?? Data()
        return DisplayPanel(items: items, text: text, height: CGFloat(panel.height))
    }

    // MARK: What programs declare (ADR 0020, decision 12)

    /// Every connected program's commands and panels, as the launcher sends them: answered by
    /// `.programs`, and shown by `.programsChanged`.
    func setPrograms(_ json: String) {
        var bytes = Array(json.utf8)
        bytes.withUnsafeMutableBufferPointer { buffer in
            buffer.withMemoryRebound(to: CChar.self) { chars in
                geo_engine_set_programs(engine, chars.baseAddress, chars.count)
            }
        }
    }

    /// The app's own keys, as programs' commands name keys ("f shift+h 1"), which none may take.
    func setTakenKeys(_ keys: String) {
        geo_engine_set_taken_keys(engine, keys)
    }

    /// The width the Programs view is laid out in.
    func setProgramsWidth(_ width: CGFloat) {
        geo_engine_set_programs_width(engine, Float(width))
    }

    /// The Programs view as last laid out, or nil while no program declares anything.
    func programs() -> DisplayPanel? {
        var panel = GeoPanel()
        guard geo_engine_programs(engine, &panel) else {
            return nil
        }
        let items =
            panel.items.map { Array(UnsafeBufferPointer(start: $0, count: Int(panel.count))) }
            ?? []
        let text = panel.text.map { Data(bytes: $0, count: Int(panel.text_length)) } ?? Data()
        return DisplayPanel(items: items, text: text, height: CGFloat(panel.height))
    }

    /// The person used the program's control `target` names.
    func useProgram(_ target: UInt32) {
        geo_engine_use_program(engine, target)
    }

    /// The person pressed a key a program's command was given.
    func programKey(_ key: String) {
        geo_engine_program_key(engine, key)
    }

    // MARK: For programs that drive the app (Docs/api/protocol-1.md)

    /// Asks a question, answered by `.answer` with `ask`.
    func ask(_ ask: UInt32, _ question: GeoQuestion, x: Double = 0, y: Double = 0) {
        geo_engine_ask(engine, ask, question, x, y)
    }

    /// A geometry query (ADR 0023, X10): `method` with its params as JSON, answered by `.answer`
    /// with `ask`: its result, or {"error": {"code", "message"}}.
    func query(_ ask: UInt32, method: String, params: Data) {
        params.withUnsafeBytes { bytes in
            geo_engine_query(
                engine,
                ask,
                method,
                bytes.baseAddress?.assumingMemoryBound(to: CChar.self),
                bytes.count
            )
        }
    }

    /// The reports programs asked for (GeoReport bits), which cost nothing while none are.
    func setReports(_ reports: UInt32) {
        geo_engine_set_reports(engine, reports)
    }

    func setCamera(_ camera: GeoCamera, fly: Bool) {
        var camera = camera
        geo_engine_set_camera(engine, &camera, fly)
    }

    /// Frames a box in the clear area, looking from `from` (a direction toward the eye) if given.
    /// With `turn`, the view turns about the box from then on, and cameraBack goes back to the
    /// view the first such framing left.
    func frameBox(min: [Double], max: [Double], from: [Double]?, fly: Bool, turn: Bool = false) {
        min.withUnsafeBufferPointer { low in
            max.withUnsafeBufferPointer { high in
                if let from {
                    from.withUnsafeBufferPointer { direction in
                        geo_engine_frame_box(
                            engine,
                            low.baseAddress,
                            high.baseAddress,
                            direction.baseAddress,
                            fly,
                            turn
                        )
                    }
                } else {
                    geo_engine_frame_box(engine, low.baseAddress, high.baseAddress, nil, fly, turn)
                }
            }
        }
    }

    /// Back to the view the first framing with `turn` left, turning about everything again.
    func cameraBack(fly: Bool) {
        geo_engine_camera_back(engine, fly)
    }

    /// Cuts the model with up to six planes, in millimetres; none removes the section.
    func setSectionPlanes(_ planes: [GeoPlane]) {
        planes.withUnsafeBufferPointer { buffer in
            geo_engine_set_section_planes(engine, buffer.baseAddress, UInt32(buffer.count))
        }
    }

    func writeSnapshot(to path: String) {
        geo_engine_write_snapshot(engine, path)
    }

    /// The view as a picture to share, without the view cube and scale bar: a PNG at `path`, which
    /// appears once it is complete.
    func writePicture(to path: String) {
        geo_engine_write_picture(engine, path)
    }

    func selection() -> GeoSelectionSummary {
        geo_engine_selection(engine)
    }

    /// Triangle mode's selected triangle at `index`, in the order clicked.
    func triangle(_ index: UInt32) -> PickedTriangle? {
        var info = GeoTriangleInfo()
        return geo_engine_triangle(engine, index, &info) ? PickedTriangle(info) : nil
    }

    /// The triangle under the pointer, in triangle mode.
    func hoveredTriangle() -> PickedTriangle? {
        triangle(UInt32.max)
    }

    /// Every triangle selected, in the order clicked.
    func selectedTriangles() -> [PickedTriangle] {
        var all: [PickedTriangle] = []
        var index: UInt32 = 0
        while let triangle = triangle(index) {
            all.append(triangle)
            index += 1
        }
        return all
    }

    func hoverNode(document: UInt32, node: UInt32?) {
        geo_engine_hover_node(engine, document, node ?? UInt32.max)
    }

    /// The document's tree, or nil until its model has arrived.
    func model(document: UInt32) -> TreeModel? {
        geo_engine_copy_model(engine, document).map(TreeModel.init)
    }

    /// Whether what lies under a tree node is shown, hidden, ghosted or a mix.
    func nodeState(document: UInt32, node: UInt32) -> GeoNodeState {
        geo_engine_node_state(engine, document, node)
    }

    /// Hides, shows, ghosts, unghosts or isolates everything under a tree node.
    func nodeAction(document: UInt32, node: UInt32, action: GeoNodeAction) {
        geo_engine_node_action(engine, document, node, action)
    }

    /// The colour standing for an occurrence under the current look, or nil before it is known.
    /// `occurrence` counts within the document.
    func swatch(document: UInt32, occurrence: UInt32) -> NSColor? {
        let rgba = geo_engine_swatch(engine, document, occurrence)
        guard rgba != 0 else {
            return nil
        }
        return NSColor(
            srgbRed: CGFloat(rgba & 0xFF) / 255,
            green: CGFloat((rgba >> 8) & 0xFF) / 255,
            blue: CGFloat((rgba >> 16) & 0xFF) / 255,
            alpha: 1
        )
    }
}

/// A document's assembly tree. It keeps the file mapped, so it stays readable after the document
/// closes, until this is released.
final class TreeModel {
    private let model: OpaquePointer
    let count: Int
    let nodes: UnsafeBufferPointer<GeoNode>
    private let names: UnsafePointer<CChar>?

    init(_ model: OpaquePointer) {
        self.model = model
        count = Int(geo_model_node_count(model))
        nodes = UnsafeBufferPointer(start: geo_model_nodes(model), count: count)
        names = geo_model_names(model)
    }

    deinit {
        geo_model_release(model)
    }

    func name(_ node: Int) -> String {
        let record = nodes[node]
        guard let names, record.name_length > 0 else {
            return ""
        }
        let start = UnsafeRawPointer(names + Int(record.name_offset))
        let bytes = UnsafeRawBufferPointer(start: start, count: Int(record.name_length))
        return String(decoding: bytes, as: UTF8.self)
    }

    /// Nodes whose names contain `query`, ignoring case, in tree order.
    func search(_ query: String, limit: Int = 4096) -> (matches: [Int], total: Int) {
        var results = [UInt32](repeating: 0, count: limit)
        let total = query.withCString { text in
            geo_model_search(model, text, &results, UInt32(limit))
        }
        return (results.prefix(min(Int(total), limit)).map(Int.init), Int(total))
    }
}

/// Runs on the engine thread. It must stay at file scope: a closure written inside `EngineHandle` would
/// inherit main-actor isolation, and calling it from another thread is a runtime trap.
private func receiveEngineEvent(context: UnsafeMutableRawPointer?, event: UnsafePointer<GeoEvent>?)
{
    guard let context, let event = event?.pointee else {
        return
    }
    let box = Unmanaged<EventBox>.fromOpaque(context).takeUnretainedValue()
    let message = event.message.map { String(cString: $0) } ?? ""
    let translated: EngineEvent?
    switch event.kind {
    case GeoEventLoading: translated = .loading(document: event.document, name: message)
    case GeoEventProgress:
        translated = .progress(document: event.document, done: event.done, total: event.total)
    case GeoEventModelReady: translated = .modelReady(document: event.document)
    case GeoEventSceneReady: translated = .sceneReady
    case GeoEventFailed: translated = .failed(document: event.document, message: message)
    case GeoEventSelectionChanged:
        translated = .selectionChanged(
            document: event.document,
            node: event.node == UInt32.max ? nil : event.node
        )
    case GeoEventHoverChanged where !message.isEmpty:
        let fields = (try? JSONSerialization.jsonObject(with: Data(message.utf8))) as? [String: Any]
        if let layer = fields?["layer"] as? String, let item = fields?["item"] as? String {
            translated = .itemHovered(layer: layer, item: item)
        } else if fields?["drawing"] != nil {
            translated = .drawingHovered(json: message)
        } else {
            translated = .hoverChanged(document: 0, node: nil, face: 0)
        }
    case GeoEventHoverChanged:
        translated = .hoverChanged(
            document: event.document,
            node: event.node == UInt32.max ? nil : event.node,
            face: event.done
        )
    case GeoEventLooksChanged: translated = .looksChanged
    case GeoEventVisibilityChanged:
        translated = .visibilityChanged(hidden: event.done, ghosted: event.total)
    case GeoEventAnnotations: translated = .annotations(report: message)
    case GeoEventFocusChanged:
        let object = try? JSONSerialization.jsonObject(with: Data(message.utf8))
        let fields = object as? [String: Any]
        if let layer = fields?["layer"] as? String, let item = fields?["item"] as? String {
            translated = .focusChanged(
                AnnotationFocus(
                    layer: layer,
                    item: item,
                    placement: fields?["place"] as? Int,
                    placements: fields?["places"] as? Int,
                    title: fields?["title"] as? String
                )
            )
        } else {
            translated = .focusChanged(nil)
        }
    case GeoEventAnnotationLayers: translated = .annotationLayers(list: message)
    case GeoEventDetailChanged: translated = .detailChanged
    case GeoEventAnswer: translated = .answer(ask: event.done, json: message)
    case GeoEventCameraMoved: translated = .cameraMoved(json: message)
    case GeoEventPicked: translated = .picked(json: message)
    case GeoEventPrograms: translated = .programs(report: message)
    case GeoEventProgramsChanged: translated = .programsChanged
    case GeoEventProgramCommand: translated = .programCommand(json: message)
    case GeoEventTrianglesChanged:
        translated = .trianglesChanged(selected: event.done, hovered: event.total != 0)
    case GeoEventDrawing: translated = .drawing(request: event.done, report: message)
    case GeoEventHookAsk: translated = .hookAsk(ask: event.done, hook: event.total, under: message)
    case GeoEventPointer: translated = .pointer(json: message)
    case GeoEventKey: translated = .key(json: message)
    default: translated = nil
    }
    if let translated {
        box.deliver(translated)
    }
}

/// Carries events from the engine thread to the main thread.
private final class EventBox: @unchecked Sendable {
    // Only touched on the main thread, which is why the type can be Sendable.
    nonisolated(unsafe) var handler: ((EngineEvent) -> Void)?

    func deliver(_ event: EngineEvent) {
        DispatchQueue.main.async { [self] in
            handler?(event)
        }
    }
}
