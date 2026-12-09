import AppKit
import GeometryViewEngine

/// What the window offers the programs that drive it.
@MainActor
protocol ProgramsHost: AnyObject {
    /// The files open, in order.
    var openFiles: [URL] { get }
    /// A line for the person over the view, for `seconds`.
    func notice(_ text: String, seconds: Double)
    /// The look, as programs name it: the style and colours in lower case, and whether the sheet
    /// is dark.
    var lookForPrograms: (style: String, colour: String, dark: Bool, extensionKey: String) { get }
    /// Whether an annotation item is focused.
    var hasFocus: Bool { get }
    /// Shows a focus's context, as a program asks: shown, not remembered.
    func showFocusContext(_ context: GeoFocusContext)
    /// Lists the programs connected in the masthead, each with Disconnect.
    func showPrograms(_ programs: [ConnectedProgram], disconnect: @escaping (Int) -> Void)
    /// The keys programs' commands were given, under each program's name, for the shortcuts sheet
    /// and the view's keys.
    func programKeys(_ programs: [ProgramKeys])
    /// Whether programs hear keys nothing takes: the view gives every key a command could have to
    /// the engine, which says those none has.
    func keysHeard(_ heard: Bool)
    /// Programs' commands' toolbar buttons, as the engine granted them.
    func programButtons(_ buttons: [Toolbar.ProgramButton])
    /// Programs answer these hook points now; `camera` is the view as camera.get answers it.
    func hooksSet(_ points: [String], camera: [String: Any])
    /// Programs' HTML panels (ADR 0023, decision 5): shown, in place of one with the same owner and
    /// id; hidden, or all of an owner's without an id; sent a message, as JSON text; all gone.
    func showHtml(_ shown: HtmlPanels.Shown)
    func hideHtml(owner: String, id: String?)
    func postHtml(owner: String, id: String, json: String)
    func clearHtml()
    /// An AI app proposes a package (ADR 0023, decision 8): the install sheet on the Extensions
    /// page, answered `{installed, version?}` once the person chose.
    func proposeExtension(id: String, catalogue: String?) async throws -> [String: Any]
    /// An AI app asks to start a program the person starts themselves: a sheet on the Extensions
    /// page, answered `{started}` once the person chose.
    func proposeStart(name: String, command: String) async throws -> [String: Any]
}

/// A program's commands that have keys, as the shortcuts sheet lists them.
struct ProgramKeys: Equatable {
    var name: String
    var commands: [(key: String, title: String)]

    static func == (a: ProgramKeys, b: ProgramKeys) -> Bool {
        a.name == b.name && a.commands.map(\.key) == b.commands.map(\.key)
            && a.commands.map(\.title) == b.commands.map(\.title)
    }
}

/// A program connected to the launcher, as the launcher names it.
struct ConnectedProgram: Equatable {
    var id: Int
    var name: String
    var version: String
}

/// Programs on this computer that drive the app (ADR 0020, decision 11; Docs/api/protocol-1.md).
///
/// The app's network service joins the launcher as a viewer, as a page is one, when the launcher
/// asks (geometryview://connect). This answers the launcher's requests as the page answers them,
/// and sends the events programs asked for. A file a program opens reaches the app the way the
/// person's do, so the sandbox grants it: the launcher says to expect it, opens it with the app, and
/// asks when it is in. Nothing is made for programs while none asked: the engine's reports stay off.
@MainActor
final class Programs {
    weak var host: ProgramsHost?
    private let engine: EngineHandle
    private var connection: NSXPCConnection?
    private(set) var joined = false
    /// The app's own hub, in the extensions' web view (Extensions.swift), while no launcher's is:
    /// what its events are sent through. Programs' sessions are one hub's at a time.
    var ownHub: ((String) -> Void)?
    /// Whether a hub hears the app: the launcher's, or the app's own.
    private var linked: Bool { joined || ownHub != nil }
    /// Told when the app joins the launcher (true) or leaves it: the extensions inside move to
    /// that hub (Extensions.swift).
    var onHubChanged: ((Bool) -> Void)?
    /// What the launcher's hub says to an extension's session, or nil as it closes.
    var onSession: ((Int, String?) -> Void)?
    /// The person's packages' extensions, which the launcher runs in the viewer its requests go
    /// to: those to run now, each `id`, `name`, `version`, `module` and `permissions`.
    var onPackages: (([[String: Any]]) -> Void)?
    /// The launcher's word on its packages' styles, `[{key, json}]`.
    var onStyles: (([[String: Any]]) -> Void)?
    /// The Extensions page's calls on the launcher, waiting for its replies, by number.
    private var calls: [Int: CheckedContinuation<String, Never>] = [:]
    private var nextCall = 1
    /// Why the last try to join the launcher failed, until the next.
    private var joinFailure: String?
    /// Whether the app joins a launcher whenever one runs: once a file opened, or the Extensions
    /// page did (0.12). Until then, nothing of the network service starts for it.
    private var wantsLauncher = false
    /// In a check's run: when each hook ask went, and how long its answers took, in milliseconds.
    private var hooksAsked: [Int: Double] = [:]
    var hookAnswerMs: [Double] = []
    /// The hook points the hub last said it answers.
    private(set) var hookPoints: [String] = []
    /// The programs' declarations, as the hub last sent them: for a check's run to read.
    var declaredPrograms: [[String: Any]] { declared }
    /// The programs' annotation layers' ids, as the engine last listed them: for a check's run.
    var programLayers: [String] {
        (layersList["layers"] as? [[String: Any]] ?? []).compactMap { $0["id"] as? String }
            .filter(Self.isProgramLayer)
    }
    private var wanted: Set<String> = []
    private var nextAsk: UInt32 = 1
    private var asks: [UInt32: (String) -> Void] = [:]
    /// The annotation layers, as the engine last listed them.
    private var layersList: [String: Any] = ["layers": []]
    private var reportWaiters: [(layer: String?, done: (String) -> Void)] = []
    /// The owners of the drawings, appearances and views the hub set, to clear as it changes.
    private var owners: Set<String> = []
    /// Drawings' reports awaited, by the request each was set with.
    private var drawingWaiters: [UInt32: (String) -> Void] = [:]
    private var nextDrawing: UInt32 = 1
    private var focusWaiters: [(AnnotationFocus?) -> Void] = []
    private var currentFocus: AnnotationFocus?  // as the engine last said it
    private var programsWaiters: [(String) -> Void] = []
    /// The programs' commands and panels, as the launcher last sent them.
    private var declared: [[String: Any]] = []
    /// Files a program asked to open, by path, and whether each is added to what is open.
    private var expected: [String: Bool] = [:]
    /// Files a program opened that are in, or failed, and those waiting to hear which.
    private var ready: Set<String> = []
    private var failures: [String: String] = [:]
    private var openWaiters: [String: [(String?) -> Void]] = [:]

    init(engine: EngineHandle) {
        self.engine = engine
    }

    // MARK: Joining the launcher

    /// Joins the launcher running on this computer, through the network service, unless joined.
    func join() {
        guard !joined else {
            return
        }
        let service =
            (connection ?? connect()).remoteObjectProxyWithErrorHandler { [weak self] error in
                let reason = error.localizedDescription
                Task { @MainActor [self] in self?.left(reason) }
            } as? NetworkService
        let folder = ProcessInfo.processInfo.environment["GEOMETRYVIEW_HOME"]
        let version =
            Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String
            ?? "0.0.0"
        service?.join(folder: folder, version: version) { [weak self] error in
            guard let error else {
                return
            }
            Task { @MainActor [self] in self?.left(error) }
        }
    }

    /// The person opened a file, or the Extensions page: from now on the app joins the launcher
    /// that runs on this computer, now and whenever one starts (its network service watches for
    /// it). Without one, nothing is said: the app's own hub serves.
    func wantLauncher() {
        // A check's run joins as it is told to, never the person's launcher: only `--join-check`
        // joins by itself, the launcher its GEOMETRYVIEW_HOME names.
        let folder = ProcessInfo.processInfo.environment["GEOMETRYVIEW_HOME"]
        if Automation.isRunning, !Automation.checkingJoin || folder == nil {
            return
        }
        if !wantsLauncher {
            wantsLauncher = true
            ((connection ?? connect()).remoteObjectProxy as? NetworkService)?.watch(folder: folder)
        }
        if !joined {
            join()
        }
    }

    // The network service saw a launcher's run.json appear or change.
    private func launcherStarted() {
        if wantsLauncher, !joined {
            join()
        }
    }

    private func connect() -> NSXPCConnection {
        let connection = NSXPCConnection(serviceName: NetworkLink.serviceName)
        connection.remoteObjectInterface = NetworkLink.interface()
        connection.exportedInterface = NetworkLink.viewerInterface()
        connection.exportedObject = ViewerEndpoint(
            received: { [weak self] text in Task { @MainActor [self] in self?.received(text) } },
            left: { [weak self] reason in Task { @MainActor [self] in self?.left(reason) } },
            session: { [weak self] session, text in
                Task { @MainActor [self] in self?.onSession?(session, text) }
            },
            started: { [weak self] in Task { @MainActor [self] in self?.launcherStarted() } }
        )
        connection.invalidationHandler = { [weak self] in
            Task { @MainActor [self] in
                self?.connection = nil
                self?.left("The network service stopped.")
            }
        }
        connection.resume()
        self.connection = connection
        return connection
    }

    /// Leaves the launcher, as if it had gone.
    func leave(_ reason: String) {
        guard joined else {
            return
        }
        (connection?.remoteObjectProxy as? NetworkService)?.leave()
        left(reason)
    }

    /// The launcher went, or could not be reached: the programs went with it, and what they asked.
    private func left(_ reason: String) {
        let wasJoined = joined
        guard wasJoined else {
            joinFailure = reason
            Automation.report("programs could not join: \(reason)")
            return  // what the app's own hub keeps stays
        }
        joined = false
        let unanswered = calls
        calls = [:]
        for call in unanswered.values {
            call.resume(
                returning: Extensions.reply(error: "GeometryView's launcher went: \(reason)")
            )
        }
        hubChanged()
        Automation.report("programs left: \(reason)")
        // Its packages' styles go with it; the app's own store's, if any, are said again.
        onStyles?([])
        onHubChanged?(false)
    }

    /// Whether a layer is a hub's session's, as the hub names them: c<session>:<id>.
    static func isProgramLayer(_ id: String) -> Bool {
        id.range(of: #"^c[0-9]+:"#, options: .regularExpression) != nil
    }

    /// The hub that hears the app changed: what the last one set goes with it, and the new one sets
    /// its own as it attaches. Hooks no one is left to answer would hold hover back. Its sessions'
    /// layers go too, which it alone could clear: the next hub numbers its sessions from 1 again,
    /// and would take a c1:… left here for its own c1's. So do their drawings, appearances and views.
    private func hubChanged() {
        for id in programLayers {
            engine.clearAnnotations(id)
        }
        for owner in owners {
            engine.clearDrawings(owner: owner)
            engine.clearAppearances(owner: owner)
            engine.present(owner: owner, method: "clear", params: Data("{}".utf8))
        }
        owners = []
        wanted = []
        engine.setReports(0)
        host?.keysHeard(false)
        engine.setHooks(0)
        hookPoints = []
        host?.showPrograms([], disconnect: { _ in })
        host?.clearHtml()
        if !declared.isEmpty {
            declared = []
            engine.setPrograms("[]")
        }
    }

    // MARK: Requests

    private struct Failure: Error {
        var code: Int
        var message: String
    }

    private static let invalid = { (message: String) in Failure(code: -32602, message: message) }
    private static let notOpen = Failure(code: -32004, message: "No model is open.")

    private func received(_ text: String) {
        guard let object = try? JSONSerialization.jsonObject(with: Data(text.utf8)),
            let message = object as? [String: Any]
        else {
            return
        }
        // The launcher's answer to the service's hello.
        if message["method"] == nil, (message["id"] as? Int) == 0 {
            if let error = message["error"] as? [String: Any] {
                left(error["message"] as? String ?? "refused")
            } else {
                joined = true
                hubChanged()
                Automation.report("programs joined")
                onHubChanged?(true)
            }
            return
        }
        // The launcher's reply to a call of the Extensions page's.
        if message["method"] == nil, let call = message["reply"] as? Int {
            let reply =
                (message["error"] as? String).map { Extensions.reply(error: $0) }
                ?? Extensions.reply(result: message["result"] ?? [String: Any]())
            calls.removeValue(forKey: call)?.resume(returning: reply)
            return
        }
        // The launcher's word on its packages, which needs no answer.
        if message["method"] as? String == "extensions.run", message["id"] == nil {
            let params = message["params"] as? [String: Any] ?? [:]
            onStyles?(params["styles"] as? [[String: Any]] ?? [])
            onPackages?(params["packages"] as? [[String: Any]] ?? [])
            return
        }
        guard let method = message["method"] as? String, let id = message["id"] as? Int else {
            return
        }
        let params = message["params"] as? [String: Any] ?? [:]
        let request = Request(method: method, params: params)
        Task {
            do {
                let result = try await handle(request)
                send(["id": id, "result": result])
            } catch let failure as Failure {
                send(["id": id, "error": failure.message, "code": failure.code])
            } catch {
                send(["id": id, "error": error.localizedDescription])
            }
        }
    }

    // A request's parts, which stay on the main thread.
    private struct Request: @unchecked Sendable {
        var method: String
        var params: [String: Any]
    }

    private func handle(_ request: Request) async throws -> Any {
        let params = request.params
        switch request.method {
        case "clients":
            let sessions = params["sessions"] as? [[String: Any]] ?? []
            let programs = sessions.compactMap { session -> ConnectedProgram? in
                guard let id = session["id"] as? Int else {
                    return nil
                }
                return ConnectedProgram(
                    id: id,
                    name: session["name"] as? String ?? "client",
                    version: session["version"] as? String ?? ""
                )
            }
            host?.showPrograms(programs) { [weak self] id in
                self?.send(["event": "client.disconnect", "params": ["id": id]])
            }
            return [String: Any]()

        case "programs":
            return try await showPrograms(params["programs"] as? [[String: Any]] ?? [])

        case "subscribe":
            wanted = Set(params["events"] as? [String] ?? [])
            engine.setReports(
                (wanted.contains("camera") ? GeoReportCamera.rawValue : 0)
                    | (wanted.contains("pick") ? GeoReportPicks.rawValue : 0)
                    | (wanted.contains("pointer") ? GeoReportPointer.rawValue : 0)
                    | (wanted.contains("key") ? GeoReportKeys.rawValue : 0)
            )
            host?.keysHeard(wanted.contains("key"))
            return [String: Any]()

        case "open":
            guard let given = params["path"] as? String else {
                throw Self.invalid("open needs a path.")
            }
            let path = Self.samePath(given)
            expected[path] = (params["add"] as? Bool) ?? false
            ready.remove(path)
            failures[path] = nil
            return [String: Any]()

        case "opened":
            guard let given = params["path"] as? String else {
                throw Self.invalid("opened needs a path.")
            }
            if let failure = await opened(Self.samePath(given)) {
                throw Failure(code: -32603, message: failure)
            }
            return [String: Any]()

        case "api.files":
            return ["files": (await ask(GeoAskFiles))["files"] ?? []]

        case "api.describe":
            return try await describe()

        case "files.read":
            // An open file's bytes (api/2's files.read), from the file on disk: `length` from
            // `offset`, in base64, and the file's size.
            let document = params["document"] as? Int ?? 0
            let files = (await ask(GeoAskFiles))["files"] as? [[String: Any]] ?? []
            guard
                let path = files.first(where: { $0["document"] as? Int == document })?["path"]
                    as? String
            else {
                throw Failure(code: -32004, message: "There is no file \(document) open.")
            }
            return try Self.read(
                URL(fileURLWithPath: path),
                offset: params["offset"] as? Int ?? 0,
                length: params["length"] as? Int ?? 0
            )

        case "api.structure":
            return try structureRows(
                filter: params["filter"] as? String ?? "",
                max: params["max"] as? Int ?? 10000,
                document: params["document"] as? Int
            )

        case "annotations":
            guard let text = params["text"] as? String else {
                throw Failure(code: -32603, message: "An annotation layer is sent as its text.")
            }
            return try await showLayer(text)

        case "annotations.clear":
            engine.clearAnnotations(params["id"] as? String)
            return [String: Any]()

        case "drawing.set", "appearance.set":
            // An extension's drawing or appearance (api/2's draw.set and appearance.set), as the
            // page takes them: the engine reads and checks it, and its report is the answer.
            guard let owner = params["owner"] as? String,
                let given = params["params"] as? [String: Any],
                let text = try? JSONSerialization.data(withJSONObject: given)
            else {
                throw Self.invalid("It is sent with its owner and params.")
            }
            let drawing = request.method == "drawing.set"
            owners.insert(owner)
            let number = nextDrawing
            nextDrawing = nextDrawing &+ 1 == 0 ? 1 : nextDrawing &+ 1
            let report: String = await withCheckedContinuation { continuation in
                drawingWaiters[number] = { continuation.resume(returning: $0) }
                if drawing {
                    engine.setDrawing(owner: owner, request: number, params: text)
                } else {
                    engine.setAppearance(owner: owner, request: number, params: text)
                }
            }
            return (try? JSONSerialization.jsonObject(with: Data(report.utf8))) ?? [String: Any]()

        case "extensions.propose":
            guard let id = params["id"] as? String, !id.isEmpty else {
                throw Self.invalid("Which package: its id.")
            }
            guard let host else {
                throw Failure(code: -32004, message: "No window is open.")
            }
            return try await host.proposeExtension(
                id: id,
                catalogue: params["catalogue"] as? String
            )
        case "notice":
            // A line for the person from the launcher, such as why a program they started didn't
            // take a command.
            let text = String((params["text"] as? String ?? "").prefix(400))
            let seconds = min(30, max(1, params["seconds"] as? Double ?? 10))
            host?.notice(text, seconds: seconds)
            return [:]
        case "programs.propose":
            guard let host else {
                throw Failure(code: -32004, message: "No window is open.")
            }
            return try await host.proposeStart(
                name: params["name"] as? String ?? "",
                command: params["command"] as? String ?? ""
            )
        case "html.show":
            // A program's HTML panel, as the hub checked and sized it.
            guard let owner = params["owner"] as? String, let id = params["id"] as? String,
                let html = params["html"] as? String
            else {
                throw Self.invalid("A panel is sent with its owner, id and page.")
            }
            host?.showHtml(
                HtmlPanels.Shown(
                    owner: owner,
                    id: id,
                    title: params["title"] as? String ?? "",
                    html: html,
                    sheet: params["where"] as? String == "sheet",
                    width: CGFloat(params["width"] as? Double ?? 560),
                    height: CGFloat(params["height"] as? Double ?? 240),
                    program: params["program"] as? String ?? ""
                )
            )
            return [String: Any]()

        case "html.hide":
            guard let owner = params["owner"] as? String else {
                throw Self.invalid("Panels are hidden by their owner.")
            }
            host?.hideHtml(owner: owner, id: params["id"] as? String)
            return [String: Any]()

        case "html.post":
            guard let owner = params["owner"] as? String, let id = params["id"] as? String,
                let message = params["message"],
                let data = try? JSONSerialization.data(
                    withJSONObject: message,
                    options: [.fragmentsAllowed]
                )
            else {
                throw Self.invalid("A panel's message is sent with its owner and id.")
            }
            host?.postHtml(owner: owner, id: id, json: String(decoding: data, as: UTF8.self))
            return [String: Any]()

        case "hooks.set":
            // The hook points programs answer; each is asked with a hook.ask event.
            let points = params["points"] as? [String] ?? []
            hookPoints = points
            // Hover and clicks asked only over what some answering session's scope takes in.
            if let scopes = params["scopes"] as? [Any],
                let json = try? JSONSerialization.data(withJSONObject: scopes)
            {
                engine.setHookScopes(json)
            }
            engine.setHooks(
                (points.contains("hover") ? GeoHookHover.rawValue : 0)
                    | (points.contains("click") ? GeoHookClick.rawValue : 0)
                    | (points.contains("card") ? GeoHookCard.rawValue : 0)
            )
            if Automation.checkingPrograms {
                let camera = await ask(GeoAskCamera)
                host?.hooksSet(points, camera: camera)
            }
            return [String: Any]()

        case "hook.answer":
            // A program's answer to a hook ask, its owner's, or the default's with none.
            guard let ask = params["ask"] as? Int, let answer = params["answer"] as? [String: Any],
                let text = try? JSONSerialization.data(withJSONObject: answer)
            else {
                throw Self.invalid("An answer is sent with its ask and answer.")
            }
            if let asked = hooksAsked.removeValue(forKey: ask) {
                hookAnswerMs.append((ProcessInfo.processInfo.systemUptime - asked) * 1000)
            }
            engine.answerHook(
                owner: params["owner"] as? String ?? "",
                ask: UInt32(truncatingIfNeeded: ask),
                answer: text
            )
            return [String: Any]()

        case "drawing.clear", "appearance.clear":
            guard let owner = params["owner"] as? String else {
                throw Self.invalid("They are cleared by their owner.")
            }
            if request.method == "drawing.clear" {
                engine.clearDrawings(owner: owner, id: params["id"] as? String)
            } else {
                engine.clearAppearances(owner: owner, id: params["id"] as? String)
            }
            return [String: Any]()

        // A session's views, focus and hover (api/2's views.set, views.clear, draw.focus and
        // draw.hover, checked by the hub), or "clear" for all of its own.
        case "present":
            guard let owner = params["owner"] as? String, let method = params["method"] as? String
            else {
                throw Self.invalid("A presentation has its owner and method.")
            }
            let given = params["params"] as? [String: Any] ?? [:]
            owners.insert(owner)
            engine.present(
                owner: owner,
                method: method,
                params: (try? JSONSerialization.data(withJSONObject: given)) ?? Data("{}".utf8)
            )
            return [String: Any]()

        case "annotations.list":
            return layersList

        case "focus":
            return try await focus(
                layer: params["layer"] as? String,
                item: params["item"] as? String,
                place: params["place"]
            )

        case "focus.step":
            return try await focusStep(
                by: params["by"] as? String ?? "item",
                direction: params["direction"] as? Int ?? 1,
                within: params["within"] as? [String]
            )

        case "focus.context":
            let contexts: [String: GeoFocusContext] = [
                "quiet": GeoFocusQuiet, "glass": GeoFocusGlass, "hidden": GeoFocusHidden,
            ]
            guard let name = params["context"] as? String, let context = contexts[name] else {
                throw Self.invalid("The context is quiet, glass or hidden.")
            }
            host?.showFocusContext(context)
            return [String: Any]()

        case "camera.get":
            return await ask(GeoAskCamera)

        case "camera.set":
            engine.setCamera(try Self.camera(params), fly: (params["fly"] as? Bool) ?? false)
            return [String: Any]()

        case "camera.frame":
            let box = params["box"] as? [String: Any]
            guard let low = Self.three(box?["min"]), let high = Self.three(box?["max"]) else {
                throw Self.invalid("The box is { min, max }, each three numbers.")
            }
            let from = params["from"].map(Self.three)
            if case .some(.none) = from {
                throw Self.invalid("from is three numbers.")
            }
            engine.frameBox(
                min: low,
                max: high,
                from: from ?? nil,
                fly: (params["fly"] as? Bool) ?? false,
                turn: (params["turn"] as? Bool) ?? false
            )
            return [String: Any]()

        case "camera.back":
            engine.cameraBack(fly: (params["fly"] as? Bool) ?? true)
            return [String: Any]()

        case "section":
            let planes = params["planes"] as? [[String: Any]] ?? []
            let cuts = planes.compactMap { plane -> GeoPlane? in
                guard let point = Self.three(plane["point"]),
                    let normal = Self.three(plane["normal"])
                else {
                    return nil
                }
                return GeoPlane(
                    point: (point[0], point[1], point[2]),
                    normal: (normal[0], normal[1], normal[2])
                )
            }
            guard cuts.count == planes.count, cuts.count <= 6 else {
                throw Self.invalid("A section is up to six planes, each { point, normal }.")
            }
            // A session's, its owner given (2.3), shows in place of the person's while the session
            // lives, until they change theirs.
            if let owner = params["owner"] as? String {
                owners.insert(owner)
                engine.present(
                    owner: owner,
                    method: "section",
                    params: (try? JSONSerialization.data(withJSONObject: ["planes": planes]))
                        ?? Data("{}".utf8)
                )
            } else {
                engine.setSectionPlanes(cuts)
            }
            return [String: Any]()

        case "picture":
            // Other views are drawn by gcli, in the launcher: this pictures what the person sees.
            guard params.isEmpty else {
                throw Failure(code: -32005, message: "The Mac app pictures what the person sees.")
            }
            return try await picture()

        case "pick":
            guard let x = params["x"] as? Double, let y = params["y"] as? Double, x.isFinite,
                y.isFinite
            else {
                throw Self.invalid("A pick is at { x, y }, in points.")
            }
            return withPaths(await ask(GeoAskPick, x: x, y: y))

        case "scene.query":
            // The geometry queries (ADR 0023, X10): the engine answers, from the bodies as drawn.
            guard let method = params["method"] as? String,
                let data = try? JSONSerialization.data(
                    withJSONObject: params["params"] as? [String: Any] ?? [:]
                )
            else {
                throw Self.invalid("A query is sent with its method and params.")
            }
            let answer = await query(method, data)
            if let error = answer["error"] as? [String: Any] {
                throw Failure(
                    code: error["code"] as? Int ?? -32603,
                    message: error["message"] as? String ?? "The query failed."
                )
            }
            return method == "scene.at" ? withPaths(answer) : answer

        default:
            throw Failure(code: -32601, message: "The viewer does not know \(request.method).")
        }
    }

    // MARK: Files

    /// How a file the app is handed opens: as a program asked, if it asked, else nil.
    enum Opening {
        case open, add
    }

    func claim(_ url: URL) -> Opening? {
        guard let add = expected.removeValue(forKey: Self.samePath(url.path)) else {
            return nil
        }
        return add ? .add : .open
    }

    /// Nil once the file a program opened is in, or why it could not open.
    private func opened(_ path: String) async -> String? {
        if ready.contains(path) {
            return nil
        }
        if let failure = failures[path] {
            return failure
        }
        return await withCheckedContinuation { continuation in
            openWaiters[path, default: []].append { continuation.resume(returning: $0) }
        }
    }

    private var openPaths: [String] {
        (host?.openFiles ?? []).map { Self.samePath($0.path) }
    }

    /// A path in the one form the launcher's and the app's are compared in. The launcher sends the
    /// file's real path, /private/tmp/… for a file in /tmp, while the app's own URLs, resolved,
    /// drop /private, and a sandbox may not let it resolve a file it hasn't been granted yet.
    static func samePath(_ path: String) -> String {
        let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
        let system = ["/private/tmp/", "/private/var/", "/private/etc/"]
        if system.contains(where: { resolved.hasPrefix($0) }) {
            return String(resolved.dropFirst("/private".count))
        }
        return resolved
    }

    /// What kind of model a file is, by its name, as Web/viewer/api/kinds.js says it: "step" or
    /// "stl"; nil for anything else.
    /// `length` bytes of a file from `offset`, in base64, and its size: none past its end.
    static func read(_ url: URL, offset: Int, length: Int) throws -> [String: Any] {
        do {
            let handle = try FileHandle(forReadingFrom: url)
            defer { try? handle.close() }
            let size = try handle.seekToEnd()
            var bytes = Data()
            if offset >= 0, length > 0, UInt64(offset) < size {
                try handle.seek(toOffset: UInt64(offset))
                bytes = try handle.read(upToCount: length) ?? Data()
            }
            return ["size": Int(size), "bytes": bytes.base64EncodedString()]
        } catch {
            throw Failure(
                code: -32004,
                message: "\(url.lastPathComponent) can't be read: \(error.localizedDescription)"
            )
        }
    }

    static func fileKind(_ name: String) -> String? {
        switch (name as NSString).pathExtension.lowercased() {
        case "step", "stp": return "step"
        case "stl": return "stl"
        default: return nil
        }
    }

    private func describe() async throws -> [String: Any] {
        let names = (host?.openFiles ?? []).map(\.lastPathComponent)
        guard !names.isEmpty else {
            throw Self.notOpen
        }
        var assemblies = 0
        var parts = 0
        var bodies = 0
        for document in names.indices {
            guard let model = engine.model(document: UInt32(document)) else {
                continue
            }
            var most = 0
            for node in model.nodes {
                if node.kind == GeoNodeAssembly.rawValue {
                    assemblies += 1
                } else if node.kind == GeoNodePart.rawValue {
                    parts += 1
                }
                most = max(most, Int(node.occurrence_end))
            }
            bodies += most
        }
        let scene = await ask(GeoAskScene)
        let files = ((await ask(GeoAskFiles))["files"] as? [[String: Any]] ?? []).map { file in
            var entry = file.filter {
                ["document", "name", "bytes", "hash", "path"].contains($0.key)
            }
            if let kind = Self.fileKind(file["name"] as? String ?? "") {
                entry["kind"] = kind
            }
            return entry
        }
        // The look, the projection and the focus, as the style and focus events and camera.get
        // give them (2.4), so a program learns the state it starts in.
        let camera = await ask(GeoAskCamera)
        return [
            "names": names, "assemblies": assemblies, "parts": parts, "bodies": bodies,
            "faces": scene["faces"] ?? 0, "triangles": scene["triangles"] ?? 0,
            "min": scene["min"] ?? [0, 0, 0], "max": scene["max"] ?? [0, 0, 0], "files": files,
            "style": styleNow() ?? [String: Any](),
            "projection": camera["projection"] ?? "orthographic",
            "focus": currentFocus.map(Self.json) ?? [String: Any](),
        ]
    }

    // MARK: The tree

    private static let kinds = ["assembly", "part", "body"]

    /// Rows of the tree, each with its address; those whose names contain `filter`, up to `max`.
    private func structureRows(filter: String, max: Int, document only: Int?) throws -> [String:
        Any]
    {
        let count = host?.openFiles.count ?? 0
        guard count > 0 else {
            throw Self.notOpen
        }
        let wantedName = filter.lowercased()
        var rows: [[String: Any]] = []
        var matched = 0
        for document in 0..<count where only == nil || only == document {
            guard let model = engine.model(document: UInt32(document)) else {
                continue
            }
            for node in 0..<model.count {
                let name = model.name(node)
                if !wantedName.isEmpty && !name.lowercased().contains(wantedName) {
                    continue
                }
                matched += 1
                guard rows.count < max else {
                    continue
                }
                let record = model.nodes[node]
                rows.append([
                    "document": document, "node": node,
                    "parent": record.parent == GEO_NO_NODE ? NSNull() : Int(record.parent),
                    "kind": Self.kinds[min(Int(record.kind), 2)], "name": name,
                    "path": Self.path(model, node) ?? NSNull(),
                ])
            }
        }
        return ["count": matched, "rows": rows]
    }

    /// A tree node's address: the file's ids from the root, where the file has them.
    private static func path(_ model: TreeModel, _ node: Int) -> [String]? {
        guard model.nodes.contains(where: { $0.source_id != 0 }) else {
            return nil
        }
        var path: [String] = []
        var at = node
        while at >= 0 && at < model.count {
            path.insert("#\(model.nodes[at].source_id)", at: 0)
            let parent = model.nodes[at].parent
            at = parent == GEO_NO_NODE ? -1 : Int(parent)
        }
        return path
    }

    /// A node, with its name and address, as events and picks give one.
    private func placed(document: Int, node: Int) -> [String: Any] {
        let model = engine.model(document: UInt32(document))
        let name = model.flatMap { node < $0.count ? $0.name(node) : nil } ?? ""
        let path = model.flatMap { node < $0.count ? Self.path($0, node) : nil }
        return ["document": document, "node": node, "name": name, "path": path ?? NSNull()]
    }

    private func withPaths(_ pick: [String: Any]) -> [String: Any] {
        guard let document = pick["document"] as? Int, let node = pick["node"] as? Int else {
            return pick
        }
        var answer = pick.merging(placed(document: document, node: node)) { $1 }
        if let part = pick["part"] as? Int {
            answer["partPath"] = placed(document: document, node: part)["path"]
        }
        return answer
    }

    // MARK: Layers and focus

    /// Every program's commands and panels, for the engine to read, grant keys to, and lay out:
    /// answered with what they came to.
    private func showPrograms(_ programs: [[String: Any]]) async throws -> Any {
        guard let data = try? JSONSerialization.data(withJSONObject: programs) else {
            throw Self.invalid("The programs' declarations can't be read.")
        }
        declared = programs
        let report: String = await withCheckedContinuation { continuation in
            programsWaiters.append { continuation.resume(returning: $0) }
            engine.setPrograms(String(decoding: data, as: UTF8.self))
        }
        return (try? JSONSerialization.jsonObject(with: Data(report.utf8))) as? [String: Any] ?? [:]
    }

    /// The keys the engine gave programs' commands, for the shortcuts sheet and the view, whenever
    /// it says: when programs declare, and when the app's own keys change.
    private func keysGiven(_ report: String) {
        let answer =
            (try? JSONSerialization.jsonObject(with: Data(report.utf8))) as? [String: Any] ?? [:]
        guard let entries = answer["programs"] as? [[String: Any]] else {
            return  // refused whole: the keys given before stand
        }
        host?.programKeys(
            entries.map { entry in
                let program = declared.first { $0["client"] as? Int == entry["client"] as? Int }
                let commands = program?["commands"] as? [[String: Any]] ?? []
                return ProgramKeys(
                    name: program?["name"] as? String ?? "client",
                    commands: (entry["commands"] as? [[String: Any]] ?? []).compactMap { granted in
                        guard let key = granted["key"] as? String else {
                            return nil
                        }
                        let id = granted["id"] as? String
                        let title = commands.first { $0["id"] as? String == id }?["title"]
                        return (key, title as? String ?? id ?? "")
                    }
                )
            }
        )
        // Their commands' toolbar buttons: pressed, the program is told, as by its key.
        host?.programButtons(
            entries.flatMap { entry -> [Toolbar.ProgramButton] in
                let client = entry["client"] as? Int ?? 0
                let program = declared.first { $0["client"] as? Int == client }
                let commands = program?["commands"] as? [[String: Any]] ?? []
                return (entry["commands"] as? [[String: Any]] ?? []).compactMap { granted in
                    guard let id = granted["id"] as? String,
                        let icon = (granted["toolbar"] as? String).flatMap(
                            Icons.Name.init(rawValue:)
                        )
                    else {
                        return nil
                    }
                    let title = commands.first { $0["id"] as? String == id }?["title"] as? String
                    return Toolbar.ProgramButton(
                        key: "program:\(client):\(id)",
                        icon: icon,
                        title: title ?? id
                    ) { [weak self] in
                        self?.send([
                            "event": "command", "params": ["client": client, "command": id],
                        ])
                    }
                }
            }
        )
    }

    private func showLayer(_ text: String) async throws -> Any {
        let id =
            ((try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any])?["id"]
            as? String
        let report: String = await withCheckedContinuation { continuation in
            reportWaiters.append((layer: id, done: { continuation.resume(returning: $0) }))
            engine.setAnnotations(Data(text.utf8))
        }
        return (try? JSONSerialization.jsonObject(with: Data(report.utf8))) ?? [String: Any]()
    }

    private func focus(layer: String?, item: String?, place: Any?) async throws -> [String: Any] {
        guard let layer, let item, !item.isEmpty else {
            if host?.hasFocus == true {
                engine.perform(GeoActionLeaveFocus)
                _ = await focusChange()
            }
            return [:]
        }
        var at = 0
        if let place {
            // A number, not true or false, which JSON gives as numbers too.
            guard let number = place as? Int, number >= 0,
                CFGetTypeID(place as CFTypeRef) != CFBooleanGetTypeID()
            else {
                throw Self.invalid(
                    "A place is a whole number: 1 for the first, 0 for the whole item."
                )
            }
            at = number
        }
        engine.focus(layer: layer, item: item)
        guard var focus = await focusChange() else {
            throw Self.invalid("The layer has no item \(item) that can be focused.")
        }
        if at > 0 {
            engine.focusPlace(UInt32(at))
            focus = await focusChange() ?? focus
            guard focus.placement == at else {
                throw Self.invalid("The item \(item) has no place \(at).")
            }
        }
        return Self.json(focus)
    }

    /// The next item or place, or the one before, as ] [ and } { step: items through the layers
    /// `within` (the asking program's), places through the focused item's.
    private func focusStep(by: String, direction: Int, within: [String]?) async throws
        -> [String: Any]
    {
        guard by == "item" || by == "place" else {
            throw Self.invalid("by is item or place.")
        }
        guard direction == 1 || direction == -1 else {
            throw Self.invalid("direction is 1 or -1.")
        }
        if by == "place" {
            guard host?.hasFocus == true else {
                return [:]
            }
            engine.perform(direction > 0 ? GeoActionNextPlacement : GeoActionPreviousPlacement)
            return (await focusChange()).map(Self.json) ?? [:]
        }
        let focused = currentFocus.map { (layer: $0.layer, item: $0.item) }
        guard
            let next = Self.stepFocus(
                layersList["layers"] as? [[String: Any]] ?? [],
                focused: focused,
                step: direction,
                within: within
            )
        else {
            return [:]
        }
        engine.focus(layer: next.layer, item: next.item)
        return (await focusChange()).map(Self.json) ?? [:]
    }

    /// The item `step` on from `focused`, through `layers` as the Annotations list gives them
    /// (items in the list's order): those shown and resolved, and named by `within` where given,
    /// their items one list going round. With nothing focused among them, the first, or the last
    /// stepping back; nil with nothing to step to. The engine's `]` and the web viewer step so too
    /// (Tests/data/focus-step.json, `--focus-step-check`).
    nonisolated static func stepFocus(
        _ layers: [[String: Any]],
        focused: (layer: String, item: String)?,
        step: Int,
        within: [String]?
    ) -> (layer: String, item: String)? {
        let items: [(layer: String, item: String)] = layers.filter { layer in
            layer["shown"] as? Bool == true && layer["resolved"] as? Bool == true
                && (within?.contains(layer["id"] as? String ?? "") ?? true)
        }.flatMap { layer in
            (layer["items"] as? [[String: Any]] ?? []).compactMap { item in
                guard let id = layer["id"] as? String, let name = item["id"] as? String else {
                    return nil
                }
                return (id, name)
            }
        }
        guard !items.isEmpty, step != 0 else {
            return nil
        }
        let by = abs(step) % items.count
        guard
            let at = items.firstIndex(where: {
                $0.layer == focused?.layer && $0.item == focused?.item
            })
        else {
            return items[step > 0 ? 0 : items.count - 1]
        }
        return items[step > 0 ? (at + by) % items.count : (at + items.count - by) % items.count]
    }

    /// The next focus the engine reports, or nil if it leaves or none comes within two seconds.
    private func focusChange() async -> AnnotationFocus? {
        await withCheckedContinuation { continuation in
            var done = false
            let finish = { (focus: AnnotationFocus?) in
                guard !done else {
                    return
                }
                done = true
                continuation.resume(returning: focus)
            }
            focusWaiters.append(finish)
            DispatchQueue.main.asyncAfter(deadline: .now() + 2) {
                MainActor.assumeIsolated { finish(nil) }
            }
        }
    }

    private static func json(_ focus: AnnotationFocus) -> [String: Any] {
        var fields: [String: Any] = ["layer": focus.layer, "item": focus.item]
        if let placement = focus.placement, let placements = focus.placements {
            fields["place"] = placement
            fields["places"] = placements
            fields["placement"] = placement  // as 0.9 named them
            fields["placements"] = placements
        }
        if let title = focus.title {
            fields["title"] = title
        }
        return fields
    }

    // MARK: The camera

    private static func three(_ value: Any?) -> [Double]? {
        guard let numbers = value as? [Any], numbers.count == 3 else {
            return nil
        }
        let doubles = numbers.compactMap { ($0 as? NSNumber)?.doubleValue }
        return doubles.count == 3 && doubles.allSatisfy(\.isFinite) ? doubles : nil
    }

    private static func camera(_ params: [String: Any]) throws -> GeoCamera {
        var camera = GeoCamera()
        var fields: UInt32 = 0
        func vector(_ name: String, _ field: GeoCameraField) throws -> (Double, Double, Double)? {
            guard let value = params[name] else {
                return nil
            }
            guard let v = three(value) else {
                throw invalid("\(name) is three numbers.")
            }
            fields |= field.rawValue
            return (v[0], v[1], v[2])
        }
        if let eye = try vector("eye", GeoCameraEye) {
            camera.eye = eye
        }
        if let target = try vector("target", GeoCameraTarget) {
            camera.target = target
        }
        if let up = try vector("up", GeoCameraUp) {
            camera.up = up
        }
        if let height = params["height"] {
            guard let value = (height as? NSNumber)?.doubleValue, value.isFinite, value > 0 else {
                throw invalid("height is a length.")
            }
            camera.height = value
            fields |= GeoCameraHeight.rawValue
        }
        if let fov = params["fov"] {
            guard let value = (fov as? NSNumber)?.doubleValue, value.isFinite else {
                throw invalid("fov is degrees.")
            }
            camera.fov_degrees = value
            fields |= GeoCameraFov.rawValue
        }
        if let projection = params["projection"] {
            guard let name = projection as? String, ["orthographic", "perspective"].contains(name)
            else {
                throw invalid("The projection is orthographic or perspective.")
            }
            camera.perspective = name == "perspective" ? 1 : 0
            fields |= GeoCameraProjection.rawValue
        }
        camera.fields = fields
        return camera
    }

    // MARK: Pictures

    /// What the person sees, without the view cube and scale bar, as a PNG.
    private func picture() async throws -> [String: Any] {
        guard !(host?.openFiles.isEmpty ?? true) else {
            throw Self.notOpen
        }
        let file = FileManager.default.temporaryDirectory
            .appendingPathComponent("program-picture-\(UUID().uuidString).png")
        engine.writePicture(to: file.path)
        defer { try? FileManager.default.removeItem(at: file) }
        // The engine writes it on its thread, and it appears once it is complete.
        for _ in 0..<500 {
            if let data = try? Data(contentsOf: file),
                let source = CGImageSourceCreateWithData(data as CFData, nil),
                let image = CGImageSourceCreateImageAtIndex(source, 0, nil)
            {
                return [
                    "png": data.base64EncodedString(), "width": image.width, "height": image.height,
                ]
            }
            try await Task.sleep(for: .milliseconds(20))
        }
        throw Failure(code: -32603, message: "The viewer could not draw a picture.")
    }

    // MARK: Asks

    private func ask(_ question: GeoQuestion, x: Double = 0, y: Double = 0) async -> [String: Any] {
        let number = nextAsk
        nextAsk = nextAsk == UInt32.max ? 1 : nextAsk + 1
        let json: String = await withCheckedContinuation { continuation in
            asks[number] = { continuation.resume(returning: $0) }
            engine.ask(number, question, x: x, y: y)
        }
        return (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any] ?? [:]
    }

    private func query(_ method: String, _ params: Data) async -> [String: Any] {
        let number = nextAsk
        nextAsk = nextAsk == UInt32.max ? 1 : nextAsk + 1
        let json: String = await withCheckedContinuation { continuation in
            asks[number] = { continuation.resume(returning: $0) }
            engine.query(number, method: method, params: params)
        }
        return (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any] ?? [:]
    }

    // MARK: Events

    /// Hears every engine event the window does: answers what waits on one, and tells programs
    /// what they asked to hear.
    func observe(_ event: EngineEvent) {
        switch event {
        case .answer(let ask, let json):
            asks.removeValue(forKey: ask)?(json)
        case .sceneReady:
            let paths = openPaths
            ready.formUnion(paths)
            for path in paths {
                for waiter in openWaiters.removeValue(forKey: path) ?? [] {
                    waiter(nil)
                }
            }
            emit(
                "model",
                [
                    "files": (host?.openFiles ?? []).enumerated().map { document, url in
                        var file: [String: Any] = [
                            "document": document, "name": url.lastPathComponent,
                        ]
                        if let kind = Self.fileKind(url.lastPathComponent) {
                            file["kind"] = kind
                        }
                        if url.isFileURL {
                            file["path"] = url.path
                        }
                        return file
                    }
                ]
            )
        case .failed(let document, let message):
            let paths = openPaths
            if Int(document) < paths.count {
                let path = paths[Int(document)]
                failures[path] = message
                for waiter in openWaiters.removeValue(forKey: path) ?? [] {
                    waiter(message)
                }
            }
        case .selectionChanged:
            guard linked, wanted.contains("selection") else {
                break
            }
            Task {
                let answer = await ask(GeoAskSelection, x: 1000)
                let selected = (answer["selected"] as? [[String: Any]] ?? []).map { entry in
                    var row = placed(
                        document: entry["document"] as? Int ?? 0,
                        node: entry["node"] as? Int ?? 0
                    )
                    row["face"] = entry["face"]
                    return row
                }
                emit("selection", ["count": answer["count"] ?? 0, "selected": selected])
            }
        case .itemHovered(let layer, let item):
            emit("hover", ["layer": layer, "item": item])
        case .drawingHovered(let json):
            emit("hover", (try? JSONSerialization.jsonObject(with: Data(json.utf8))) ?? [:])
        case .drawing(let request, let report):
            if request == 0 {
                // Every drawing went, as everything closed: the launcher lets its copies go.
                if linked {
                    send(["event": "drawings.cleared", "params": [String: Any]()])
                }
            } else {
                drawingWaiters.removeValue(forKey: request)?(report)
            }
        case .hoverChanged(let document, let node, let face):
            guard let node else {
                emit("hover", [:])
                break
            }
            var hover = placed(document: Int(document), node: Int(node))
            hover["face"] = Int(face)
            emit("hover", hover)
        case .picked(let json):
            emit(
                "pick",
                withPaths(
                    (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any]
                        ?? [:]
                )
            )
        case .cameraMoved(let json):
            emit(
                "camera",
                (try? JSONSerialization.jsonObject(with: Data(json.utf8))) ?? [String: Any]()
            )
        case .pointer(let json):
            var pointer =
                (try? JSONSerialization.jsonObject(with: Data(json.utf8))) as? [String: Any] ?? [:]
            pointer["under"] = withPaths(pointer["under"] as? [String: Any] ?? [:])
            emit("pointer", pointer)
        case .key(let json):
            emit(
                "key",
                (try? JSONSerialization.jsonObject(with: Data(json.utf8))) ?? [String: Any]()
            )
        case .focusChanged(let focus):
            currentFocus = focus
            for waiter in focusWaiters {
                waiter(focus)
            }
            focusWaiters = []
            emit("focus", focus.map(Self.json) ?? [:])
        case .annotations(let report):
            let layer =
                ((try? JSONSerialization.jsonObject(with: Data(report.utf8))) as? [String: Any])?[
                    "layer"
                ]
                as? String
            if let index = reportWaiters.firstIndex(where: { $0.layer == nil || $0.layer == layer })
            {
                reportWaiters.remove(at: index).done(report)
            }
        case .programs(let report):
            keysGiven(report)
            if !programsWaiters.isEmpty {
                programsWaiters.removeFirst()(report)
            }
        case .programCommand(let json):
            // Its program is told, asked or not: the launcher sends it to that program alone.
            guard linked,
                let use = (try? JSONSerialization.jsonObject(with: Data(json.utf8)))
                    as? [String: Any]
            else {
                break
            }
            send(["event": "command", "params": use])
        case .annotationLayers(let list):
            layersList =
                (try? JSONSerialization.jsonObject(with: Data(list.utf8))) as? [String: Any]
                ?? layersList
        case .trianglesChanged(let count, _):
            trianglesChanged(count: count)
        case .hookAsk(let ask, let hook, let json):
            // The launcher asks the programs that answer it, in the person's order.
            guard linked,
                var under = (try? JSONSerialization.jsonObject(with: Data(json.utf8)))
                    as? [String: Any]
            else {
                break
            }
            if hook == GeoHookCard.rawValue {
                // The card is about the selection, each placed, and the focus.
                let selection = under["selection"] as? [String: Any] ?? [:]
                let selected = (selection["selected"] as? [[String: Any]] ?? []).map { entry in
                    var row = placed(
                        document: entry["document"] as? Int ?? 0,
                        node: entry["node"] as? Int ?? 0
                    )
                    row["face"] = entry["face"]
                    return row
                }
                var params: [String: Any] = [
                    "ask": Int(ask), "point": "card",
                    "selection": ["count": selection["count"] ?? 0, "selected": selected],
                ]
                params["focus"] = under["focus"]
                if Automation.isRunning {
                    hooksAsked[Int(ask)] = ProcessInfo.processInfo.systemUptime
                }
                send(["event": "hook.ask", "params": params])
                break
            }
            let shift = under.removeValue(forKey: "shift") as? Bool ?? false
            let owners = under.removeValue(forKey: "for") as? [String]
            var params: [String: Any] = [
                "ask": Int(ask), "point": hook == GeoHookHover.rawValue ? "hover" : "click",
                "under": withPaths(under),
            ]
            if shift {
                params["shift"] = true
            }
            if let owners {
                params["for"] = owners
            }
            if Automation.isRunning {
                hooksAsked[Int(ask)] = ProcessInfo.processInfo.systemUptime
            }
            send(["event": "hook.ask", "params": params])
        default:
            break
        }
    }

    // Triangle mode's hover and selection, as last sent: each is sent again only when it changes.
    private var sentHoverTriangle: PickedTriangle?
    private var sentTriangles: (count: UInt32, last: PickedTriangle?) = (0, nil)

    /// In triangle mode: the triangle under the pointer, as `hover` with `triangle`, and what is
    /// selected, as `selection` with `triangles`.
    private func trianglesChanged(count: UInt32) {
        guard linked else {
            return
        }
        let hovered = engine.hoveredTriangle()
        if wanted.contains("hover"), hovered != sentHoverTriangle {
            sentHoverTriangle = hovered
            emit("hover", hovered.map(triangleEvent) ?? [:])
        }
        let last = count > 0 ? engine.triangle(count - 1) : nil
        guard wanted.contains("selection"),
            count != sentTriangles.count || last != sentTriangles.last
        else {
            return
        }
        sentTriangles = (count, last)
        let shown = (0..<min(count, 1000)).compactMap { engine.triangle($0) }
        emit(
            "selection",
            ["count": Int(count), "selected": [Any](), "triangles": shown.map(triangleEvent)]
        )
    }

    /// A triangle as events give one: its body, placed, and the triangle's number in the file
    /// (from 0, or null), corners, normal and area.
    private func triangleEvent(_ t: PickedTriangle) -> [String: Any] {
        var event =
            t.node.map { placed(document: Int(t.document), node: Int($0)) }
            ?? ["document": Int(t.document)]
        event["triangle"] =
            [
                "number": t.number.map { Int($0) } ?? NSNull(),
                "exact": t.exact,
                "corners": t.corners.map { [$0.x, $0.y, $0.z] },
                "normal": [t.normal.x, t.normal.y, t.normal.z],
                "area": t.area,
            ] as [String: Any]
        return event
    }

    /// The look changed.
    func styled() {
        if let params = styleNow() {
            emit("style", params)
        }
    }

    /// The look, as the style event and describe say it.
    private func styleNow() -> [String: Any]? {
        guard let look = host?.lookForPrograms else {
            return nil
        }
        var params: [String: Any] = ["style": look.style, "colour": look.colour, "dark": look.dark]
        if !look.extensionKey.isEmpty {
            params["extension"] = look.extensionKey
        }
        return params
    }

    /// Everything open closed.
    func closed() {
        emit("model", ["files": []])
    }

    /// A panel's page posted its program a message, as JSON text.
    func htmlMessage(owner: String, id: String, json: String) {
        guard linked,
            let message = try? JSONSerialization.jsonObject(
                with: Data(json.utf8),
                options: [.fragmentsAllowed]
            )
        else {
            return
        }
        send(["event": "html.message", "params": ["owner": owner, "id": id, "message": message]])
    }

    /// The person closed a program's panel.
    func htmlClosed(owner: String, id: String) {
        guard linked else {
            return
        }
        send(["event": "html.closed", "params": ["owner": owner, "id": id]])
    }

    private func emit(_ event: String, _ params: Any) {
        guard linked, wanted.contains(event) else {
            return
        }
        send(["event": event, "params": params])
    }

    private func send(_ message: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: message) else {
            return
        }
        let text = String(decoding: data, as: UTF8.self)
        if joined {
            (connection?.remoteObjectProxy as? NetworkService)?.send(text)
        } else {
            ownHub?(text)
        }
    }

    // MARK: The launcher's calls, for the Extensions page

    /// Whether a launcher is joined: if none is, one is tried, for up to 5 seconds. False where
    /// none runs, and the app's own store serves the Extensions page (0.12).
    func launcherReady() async -> Bool {
        if !joined {
            joinFailure = nil
            join()
            for _ in 0..<50 where !joined && joinFailure == nil {
                try? await Task.sleep(for: .milliseconds(100))
            }
        }
        return joined
    }

    /// Calls `method` on the launcher, which keeps the person's packages on a Mac, for the
    /// Extensions page (ExtensionsSheet.swift): its reply as JSON text, `{result}` or `{error}`.
    /// Joins the launcher first, if one runs.
    func callLauncher(_ method: String, _ params: [String: Any]) async -> String {
        guard await launcherReady() else {
            return Extensions.reply(
                error: (joinFailure ?? "GeometryView's launcher did not answer.")
                    + " On a Mac, it keeps your extensions: geometryview service on keeps one running."
            )
        }
        let call = nextCall
        nextCall += 1
        // Downloading a package may take minutes; past 10, the page hears so.
        Task { [weak self] in
            try? await Task.sleep(for: .seconds(600))
            self?.calls.removeValue(forKey: call)?.resume(
                returning: Extensions.reply(
                    error: "GeometryView's launcher did not answer \(method) in time."
                )
            )
        }
        return await withCheckedContinuation { continuation in
            calls[call] = continuation
            send(["call": call, "method": method, "params": params])
        }
    }

    // MARK: The app's own hub

    /// A request of the app's own hub, answered as JSON text: `{result}` or `{error, code}`. While
    /// the launcher's hub is the app's, the own hub's are refused.
    func ownRequest(_ method: String, _ params: [String: Any]) async -> String {
        guard !joined else {
            return Extensions.reply(
                error: "The launcher keeps programs' sessions now.",
                code: -32004
            )
        }
        do {
            return Extensions.reply(
                result: try await handle(Request(method: method, params: params))
            )
        } catch let failure as Failure {
            return Extensions.reply(error: failure.message, code: failure.code)
        } catch {
            return Extensions.reply(error: error.localizedDescription)
        }
    }

    /// The camera, as camera.get answers it, whichever hub hears the app: for a check's run.
    func camera() async -> [String: Any] {
        await ask(GeoAskCamera)
    }

    /// An extension's session to the launcher's hub, through the network service, while joined.
    func openSession(_ session: Int) {
        guard joined else {
            onSession?(session, nil)
            return
        }
        (connection?.remoteObjectProxy as? NetworkService)?.openSession(session)
    }

    func sendSession(_ session: Int, _ text: String) {
        (connection?.remoteObjectProxy as? NetworkService)?.sendSession(session, text)
    }

    func closeSession(_ session: Int) {
        (connection?.remoteObjectProxy as? NetworkService)?.closeSession(session)
    }

    /// An extension's fetch, through the network service: JSON text, as ownRequest answers.
    func fetch(_ request: [String: Any]) async -> String {
        guard let data = try? JSONSerialization.data(withJSONObject: request),
            let service = (connection ?? connect()).remoteObjectProxyWithErrorHandler({ _ in })
                as? NetworkService
        else {
            return Extensions.reply(error: "fetch: the network service is not there.")
        }
        let answer: String = await withCheckedContinuation { continuation in
            service.fetch(String(decoding: data, as: UTF8.self)) {
                continuation.resume(returning: $0)
            }
        }
        guard
            let object = try? JSONSerialization.jsonObject(with: Data(answer.utf8))
                as? [String: Any]
        else {
            return Extensions.reply(error: "fetch: no answer.")
        }
        if let error = object["error"] as? String {
            return Extensions.reply(error: error)
        }
        return Extensions.reply(result: object)
    }
}

/// Hears the network service, on its queue, and passes what it says on.
private final class ViewerEndpoint: NSObject, NetworkViewer, Sendable {
    private let onReceived: @Sendable (String) -> Void
    private let onLeft: @Sendable (String) -> Void
    private let onSession: @Sendable (Int, String?) -> Void
    private let onStarted: @Sendable () -> Void

    init(
        received: @escaping @Sendable (String) -> Void,
        left: @escaping @Sendable (String) -> Void,
        session: @escaping @Sendable (Int, String?) -> Void,
        started: @escaping @Sendable () -> Void
    ) {
        onReceived = received
        onLeft = left
        onSession = session
        onStarted = started
    }

    func launcherStarted() {
        onStarted()
    }

    func received(_ text: String) {
        onReceived(text)
    }

    func left(_ reason: String) {
        onLeft(reason)
    }

    func sessionReceived(_ session: Int, _ text: String) {
        onSession(session, text)
    }

    func sessionClosed(_ session: Int) {
        onSession(session, nil)
    }
}

/// `--focus-step-check < Tests/data/focus-step.json`: runs the cases the engine and the web viewer
/// share for stepping the focus, and exits 0 if all pass. Needs no window.
enum FocusStepCheck {
    static var isRequested: Bool { CommandLine.arguments.contains("--focus-step-check") }

    static func run() -> Int32 {
        let data = FileHandle.standardInput.readDataToEndOfFile()
        guard let shared = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
            let cases = shared["cases"] as? [[String: Any]]
        else {
            print("focus-step-check: no cases on standard input")
            return 2
        }
        var failures = 0
        for test in cases {
            let layers = (test["layers"] as? [[String: Any]] ?? []).map { layer in
                var listed = layer
                listed["items"] = (layer["items"] as? [String] ?? []).map { ["id": $0] }
                return listed
            }
            let focus = test["focus"] as? [String: String]
            let next = Programs.stepFocus(
                layers,
                focused: focus.map { (layer: $0["layer"] ?? "", item: $0["item"] ?? "") },
                step: test["step"] as? Int ?? 0,
                within: test["within"] as? [String]
            )
            let expected = test["is"] as? [String: String]
            if next?.layer != expected?["layer"] || next?.item != expected?["item"] {
                print("focus-step-check: FAILED \(test["name"] as? String ?? "?")")
                failures += 1
            }
        }
        print("focus-step-check: \(cases.count - failures) of \(cases.count) passed")
        return failures == 0 ? 0 : 1
    }
}
