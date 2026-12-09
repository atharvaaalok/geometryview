import AppKit
import CryptoKit
import GeometryViewEngine
import WebKit
import XPC

/// A run that checks or pictures the app (`--snapshot`, `--chrome-check` and the like) leaves the
/// person's settings as it found them: their Recent files, their Library, their look and their
/// keys. The app's defaults are kept as it starts and put back as it quits, whether it quits by
/// itself or is ended with SIGTERM, as the picture scripts end it. Exporting and importing them
/// from outside can't be relied on: macOS keeps an app's container private from other programs.
/// They are kept in a file too, until put back, so a run that crashes, which can run no code as it
/// goes, has them put back as the app next starts, a check or not.
@MainActor
enum Automation {
    static let isRunning: Bool = {
        let flags: Set<String> = [
            "--snapshot", "--chrome-check", "--chrome-layout", "--exercise", "--gallery-check",
            "--gallery-layout", "--gallery-walk", "--gallery-settle", "--gallery-poster",
            "--gallery-watch", "--network-probe", "--programs-check", "--extensions-check",
            "--join-check", "--store-check",
        ]
        return CommandLine.arguments.contains(where: flags.contains)
    }()

    private static var kept: [String: Any]?
    private static var termination: DispatchSourceSignal?

    /// Where a run keeps the settings until it puts them back: the person's own temporary folder.
    private static var keptFile: URL? {
        Bundle.main.bundleIdentifier.map {
            FileManager.default.temporaryDirectory.appendingPathComponent(
                "\($0).kept-settings.plist"
            )
        }
    }

    /// Keeps the settings as they are; called before anything can change them. First puts back
    /// what a run that crashed kept.
    static func keepSettings() {
        guard let domain = Bundle.main.bundleIdentifier, let file = keptFile else {
            return
        }
        if let data = try? Data(contentsOf: file) {
            // Never an empty domain: written back, it would wipe them.
            if let settings = try? PropertyListSerialization.propertyList(from: data, format: nil)
                as? [String: Any], !settings.isEmpty
            {
                UserDefaults.standard.setPersistentDomain(settings, forName: domain)
                CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication)
                report("settings put back as a run that crashed found them")
            }
            try? FileManager.default.removeItem(at: file)
        }
        guard isRunning else {
            return
        }
        // Nothing read, nothing put back: an empty domain written back would wipe them.
        kept = UserDefaults.standard.persistentDomain(forName: domain)
        report("settings \(fingerprint(kept))")
        if let kept,
            let data = try? PropertyListSerialization.data(
                fromPropertyList: kept,
                format: .binary,
                options: 0
            )
        {
            try? data.write(to: file, options: .atomic)
        }
        signal(SIGTERM, SIG_IGN)
        let source = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
        source.setEventHandler {
            MainActor.assumeIsolated {
                restoreSettings()
            }
            exit(0)
        }
        source.resume()
        termination = source
        // A run that dies of an uncaught exception, as a check that trips on a file can, puts them
        // back too, as it goes: otherwise what its clicks chose would stay.
        NSSetUncaughtExceptionHandler { _ in
            MainActor.assumeIsolated {
                Automation.restoreSettings()
            }
        }
    }

    /// Puts the settings back as they were kept, every key the run added or changed included.
    static func restoreSettings() {
        guard let kept, let domain = Bundle.main.bundleIdentifier else {
            return
        }
        UserDefaults.standard.setPersistentDomain(kept, forName: domain)
        CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication)
        if let file = keptFile {
            try? FileManager.default.removeItem(at: file)
        }
    }

    /// The settings' count of keys and a hash of them, so that runs can be checked to leave them as
    /// they were without showing what they are.
    private static func fingerprint(_ settings: [String: Any]?) -> String {
        guard let settings,
            let data = try? PropertyListSerialization.data(
                fromPropertyList: settings,
                format: .xml,
                options: 0
            )
        else {
            return "none"
        }
        let digest = SHA256.hash(data: data).prefix(6).map { String(format: "%02x", $0) }.joined()
        return "\(settings.count) keys \(digest)"
    }

    /// Says what a run did that a picture can't show, on standard output, which `open --stdout`
    /// gives to a file.
    static func report(_ line: String) {
        if isRunning {
            print(line)
            fflush(stdout)
        }
    }

    /// `--network-probe <port>`: whether the app, and a helper started as the importer is, can
    /// reach 127.0.0.1:<port>. The app may, for WebKit (ADR 0023, X5); the helper may not: it is the
    /// helper service's child, in its sandbox, which has no network (ADR 0020, decision 11's rule).
    /// The helper is a probe bundled into test copies alone, beside the importer and signed as it
    /// is. Returns whether it was asked for.
    static func probeNetwork() -> Bool {
        let arguments = CommandLine.arguments
        guard let at = arguments.firstIndex(of: "--network-probe"),
            let port = arguments.dropFirst(at + 1).first.flatMap(UInt16.init)
        else {
            return false
        }
        report("network app: \(connecting(to: port))")
        let connection = xpc_connection_create(HelperService.name, nil)
        xpc_connection_set_event_handler(connection) { _ in }
        xpc_connection_resume(connection)
        defer { xpc_connection_cancel(connection) }
        let output = Pipe()
        let started = startProbe(connection, port: port, output: output.fileHandleForWriting)
        // Its write end closed here, the probe's is the last: reading ends as it does.
        try? output.fileHandleForWriting.close()
        guard case .success(let id) = started else {
            if case .failure(let error) = started {
                report("network helper: could not start: \(error.message)")
            }
            return true
        }
        let said = String(
            decoding: output.fileHandleForReading.readDataToEndOfFile(),
            as: UTF8.self
        )
        let wait = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(wait, "op", "wait")
        xpc_dictionary_set_uint64(wait, "id", id)
        _ = xpc_connection_send_message_with_reply_sync(connection, wait)
        report("network helper: \(said.trimmingCharacters(in: .whitespacesAndNewlines))")
        return true
    }

    private struct ProbeFailure: Error {
        var message: String
    }

    // Asks the helper service to start the probe, its output to `output`: its id. The message, and
    // the copy of `output` it holds, are gone when this returns.
    private static func startProbe(_ connection: xpc_connection_t, port: UInt16, output: FileHandle)
        -> Result<UInt64, ProbeFailure>
    {
        let start = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_string(start, "op", "start")
        xpc_dictionary_set_string(start, "name", "geometryview-netprobe")
        let list = xpc_array_create(nil, 0)
        xpc_array_append_value(list, xpc_string_create(String(port)))
        xpc_dictionary_set_value(start, "arguments", list)
        let given = xpc_dictionary_create(nil, nil, 0)
        xpc_dictionary_set_fd(given, "fd", output.fileDescriptor)
        xpc_dictionary_set_int64(given, "number", Int64(STDOUT_FILENO))
        let descriptors = xpc_array_create(nil, 0)
        xpc_array_append_value(descriptors, given)
        xpc_dictionary_set_value(start, "descriptors", descriptors)
        let reply = xpc_connection_send_message_with_reply_sync(connection, start)
        guard xpc_get_type(reply) == XPC_TYPE_DICTIONARY else {
            return .failure(ProbeFailure(message: "the service did not answer"))
        }
        if let error = xpc_dictionary_get_string(reply, "error") {
            return .failure(ProbeFailure(message: String(cString: error)))
        }
        return .success(xpc_dictionary_get_uint64(reply, "id"))
    }

    private static var programsUsed = false
    private static var hooksUsed = false

    /// With `--programs-check`, the detail card's texts as it shows them, joined by `|`: a
    /// program's card is headed by its name (Launcher/test/app.test.mjs).
    static func sayDetail(_ panel: DisplayPanel?) {
        guard checkingPrograms, let panel else {
            return
        }
        let texts = panel.items.filter { $0.kind == GeoItemText.rawValue }.map {
            panel.text(of: $0)
        }
        report("detail card: " + texts.joined(separator: "|"))
    }

    /// With `--programs-check` or `--join-check`, once a program's command has a toolbar button
    /// (a package's Run, before its program runs, in a join's): presses it, with the mouse events
    /// a click makes (Launcher/test/app.test.mjs).
    private static var buttonPressed = false
    static func pressProgramButton(
        _ buttons: [Toolbar.ProgramButton],
        in window: NSWindow,
        toolbar: Toolbar
    ) {
        guard checkingPrograms || checkingJoin, !buttonPressed, let first = buttons.first else {
            return
        }
        buttonPressed = true
        Task {
            window.contentView?.layoutSubtreeIfNeeded()
            guard let pill = toolbar.view(for: first.key), !pill.isHidden else {
                report("programs toolbar: no button for \(first.key)")
                return
            }
            let location = pill.convert(NSPoint(x: pill.bounds.midX, y: pill.bounds.midY), to: nil)
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = NSEvent.mouseEvent(
                    with: type,
                    location: location,
                    modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    eventNumber: 0,
                    clickCount: 1,
                    pressure: type == .leftMouseDown ? 1 : 0
                )
                if let event {
                    window.sendEvent(event)
                }
            }
            report("programs pressed the toolbar's \(first.title)")
        }
    }

    // MARK: Extensions inside the app

    static var checkingExtensions: Bool { CommandLine.arguments.contains("--extensions-check") }
    private static var busyStarted: Double?

    /// An extension stopped, in a check's run: with how long after the busy one started.
    static func extensionStopped(_ name: String, _ why: String) {
        let after = busyStarted.map {
            String(format: " (%.1f s after it started)", ProcessInfo.processInfo.systemUptime - $0)
        }
        report("extensions stopped: \(name): \(why)\(after ?? "")")
    }

    /// `--extensions-check <listed origin> <other origin>`, with a model opened: runs extensions
    /// inside the app as the page runs them (Launcher/test/app.test.mjs), and reports what each
    /// found its sandbox allows, how long they took to start, how long hover's answers took while
    /// the pointer swept the model, and a busy one stopped. Then it joins the launcher, if one
    /// runs, and reports hover's answers again, the extension moved to the launcher's hub; and
    /// leaves it, the extension moved back.
    /// An extension's HTML panel: its page tries every way out, and says what it found; messages
    /// go to it and back, timed; the card is measured in the window, and goes with its extension.
    private static func checkPanel(_ window: MainWindow, other: String) async {
        let page = """
            <link rel="stylesheet" href="\(other)/css"><script>
              const found = { origin: self.origin, rtc: typeof RTCPeerConnection };
              try { parent.document; found.parent = "reached"; } catch (e) { found.parent = e.name; }
              fetch("\(other)/fetch").then(() => { found.fetch = "reached"; }, () => { found.fetch = "refused"; });
              new Image().src = "\(other)/img";
              try { found.open = String(window.open("\(other)/open")); } catch (e) { found.open = e.name; }
              geometryView.onmessage = (message) => {
                if (message.ping !== undefined) geometryView.post({ pong: message.ping });
                if (message.leave) location.href = "\(other)/navigate";
              };
              document.fonts.ready.then(() => setTimeout(() => {
                found.fonts = document.fonts.check("12px 'Plex Mono'");
                found.ink = getComputedStyle(document.documentElement).getPropertyValue("--gv-ink").trim();
                geometryView.post({ found });
              }, 300));
            </script><meta http-equiv="refresh" content="1;url=\(other)/refresh"><p style="margin:0">Controls</p>
            """
        let pageText = String(
            decoding: (try? JSONSerialization.data(withJSONObject: [page])) ?? Data(),
            as: UTF8.self
        )
        try? await window.extensions.start([
            "id": "dev.geometryview.panel", "name": "panel", "version": "1.0",
            "module": """
            const page = \(pageText)[0];
            export async function activate(viewer) {
              const trips = [];
              let found = null;
              viewer.on("html.message", ({ message }) => {
                if (message.found) found = message.found;
                if (message.pong !== undefined) trips.push(performance.now() - message.pong);
              });
              await viewer.request("html.show", { id: "controls", title: "Controls", html: page, height: 160 });
              for (let i = 0; i < 100 && !found; ++i) await new Promise((d) => setTimeout(d, 50));
              for (let i = 0; i < 21; ++i) {
                await viewer.request("html.post", { id: "controls", message: { ping: performance.now() } });
                await new Promise((d) => setTimeout(d, 30));
              }
              for (let i = 0; i < 100 && trips.length < 21; ++i) await new Promise((d) => setTimeout(d, 50));
              await viewer.request("html.post", { id: "controls", message: { leave: true } });
              await viewer.request("html.show", { id: "sheet", title: "A sheet", html: "<p>Over the view</p>",
                                                  where: "sheet", width: 400, height: 200 });
              await new Promise((d) => setTimeout(d, 1500));
              trips.sort((a, b) => a - b);
              const trip = Math.round(trips[Math.floor(trips.length / 2)] * 100) / 100;
              await viewer.request("panels.set", { id: "said", title: "Said", rows: [{ kind: "text",
                text: JSON.stringify({ ...found, trips: trips.length, trip }) }] });
            }
            """,
        ])
        for _ in 0..<200 {
            let panel = window.programs.declaredPrograms.flatMap {
                $0["panels"] as? [[String: Any]] ?? []
            }
            .first { $0["id"] as? String == "said" }
            if let text = (panel?["rows"] as? [[String: Any]])?.first?["text"] as? String {
                report("extensions panel: \(text)")
                break
            }
            try? await Task.sleep(for: .milliseconds(50))
        }
        // Its picture, asked for: the window's snapshot can't draw a web view.
        if CommandLine.arguments.contains("--extensions-pictures"),
            let png = await window.htmlPanels.picture()
        {
            report("extensions panel picture: \(png.base64EncodedString())")
        }
        // No WebRTC in the frame that holds the page either: none in any frame of its web view.
        let rtc = await window.htmlPanels.evaluateForChecks(
            "return typeof RTCPeerConnection + '/' + typeof webkitRTCPeerConnection"
        )
        report("extensions panel rtc: \(rtc as? String ?? "unknown")")
        let shown = window.htmlPanels.report
        if let data = try? JSONSerialization.data(withJSONObject: shown, options: [.sortedKeys]) {
            report("extensions panel shown: \(String(decoding: data, as: UTF8.self))")
        }
        window.extensions.stop("dev.geometryview.panel")
        for _ in 0..<100 where !window.htmlPanels.report.isEmpty {
            try? await Task.sleep(for: .milliseconds(50))
        }
        report(
            window.htmlPanels.report.isEmpty ? "extensions panel gone" : "extensions panel stayed"
        )
    }

    static func checkExtensions(_ window: MainWindow) {
        let arguments = CommandLine.arguments
        guard let at = arguments.firstIndex(of: "--extensions-check"), arguments.count > at + 2
        else {
            return
        }
        let listed = arguments[at + 1]
        let other = arguments[at + 2]
        Task {
            // The model, in.
            for _ in 0..<200 {
                let described = await window.programs.ownRequest("describe", [:])
                if !described.contains("\"error\"") {
                    break
                }
                try? await Task.sleep(for: .milliseconds(100))
            }
            report("extensions: the model is in")
            let started = ProcessInfo.processInfo.systemUptime
            do {
                try await window.extensions.start([
                    "id": "dev.geometryview.checks", "name": "checks", "version": "1.0",
                    "module": checksModule(listed: listed, other: other),
                    "permissions": ["network": [listed]],
                ])
            } catch {
                report("extensions failed: \(error.localizedDescription)")
                return
            }
            let ms = (ProcessInfo.processInfo.systemUptime - started) * 1000
            report(
                String(
                    format: "extensions started: %.0f ms, the web view %.0f ms",
                    ms,
                    window.extensions.startMs
                )
            )
            for _ in 0..<100 {
                let panel = window.programs.declaredPrograms.flatMap {
                    $0["panels"] as? [[String: Any]] ?? []
                }
                .first { $0["id"] as? String == "checks" }
                if let text = (panel?["rows"] as? [[String: Any]])?.first?["text"] as? String {
                    report("extensions checks: \(text)")
                    break
                }
                try? await Task.sleep(for: .milliseconds(50))
            }
            window.extensions.stop("dev.geometryview.checks")
            // No WebRTC in the host's page, as in each frame it makes.
            let rtc = await window.extensions.evaluateForChecks(
                "return typeof RTCPeerConnection + '/' + typeof webkitRTCPeerConnection"
            )
            report("extensions host rtc: \(rtc as? String ?? "unknown")")
            // What a package from a catalogue may not reach, asked of the network service as the
            // page asks it for one: an address on this computer, and a name only its network
            // answers. Refused before any request.
            for (url, origin) in [("\(listed)/packaged", listed), ("https://router./packaged", "https://router.")] {
                let answer = await window.programs.fetch([
                    "url": url, "method": "GET", "headers": [[String]](), "origins": [origin], "own": false,
                ])
                let said = (try? JSONSerialization.jsonObject(with: Data(answer.utf8))) as? [String: Any]
                report("extensions packaged fetch: \(said?["error"] as? String ?? "reached")")
            }
            await checkPanel(window, other: other)
            // Hover answered by an extension, the pointer sweeping the model where nothing covers it.
            try? await window.extensions.start([
                "id": "dev.geometryview.hover", "name": "hover", "version": "1.0",
                "module": """
                export async function activate(viewer) {
                  viewer.handle("hook.hover", ({ under }) => under.partPath
                    ? { show: [{ target: { occurrence: under.partPath }, colour: "#2060d0", lit: true }] } : {});
                  await viewer.request("layers.set", { schema: "geometryview.annotations/1", id: "seen",
                                                       title: "Seen", items: [] });
                  await viewer.request("hooks.set", { points: ["hover"] });
                }
                """,
            ])
            await sweep(window)
            reportHover("extensions hover", window.programs.hookAnswerMs)
            // A busy one: stopped in its sixth second.
            try? await window.extensions.start([
                "id": "dev.busy", "name": "busy", "version": "1.0",
                "module": "export function activate() { setTimeout(() => { for (;;) {} }, 100); }",
            ])
            busyStarted = ProcessInfo.processInfo.systemUptime
            report("extensions busy: started")
            try? await Task.sleep(for: .seconds(7))
            // Through the launcher's hub: hover moves there as the app joins it.
            window.programs.join()
            for _ in 0..<200
            where !window.programs.hookPoints.contains("hover") || !window.programs.joined {
                try? await Task.sleep(for: .milliseconds(50))
            }
            guard window.programs.joined, window.programs.hookPoints.contains("hover") else {
                report("extensions moved: no launcher's hub answered")
                return
            }
            report("extensions moved to the launcher's hub")
            await reportLayers(window, "extensions layers on the launcher's hub")
            window.programs.hookAnswerMs = []
            await sweep(window)
            reportHover("extensions hover through the launcher", window.programs.hookAnswerMs)
            // A package, as the launcher runs one: it doesn't go with the others to the app's own
            // hub, which keeps no packages, but stops, saying why.
            await window.extensions.run([
                [
                    "id": "dev.packaged", "name": "packaged", "version": "1.0",
                    "module": "export function activate() {}",
                ]
            ])
            // And back, as the app leaves it.
            window.programs.leave("the check left")
            for _ in 0..<200 where !window.programs.hookPoints.contains("hover") {
                try? await Task.sleep(for: .milliseconds(50))
            }
            // It is told why as the others start again, one after another.
            var packaged: [String: Any]?
            for _ in 0..<100 where (packaged?["why"] as? String ?? "").isEmpty {
                packaged = await window.extensions.list().first {
                    $0["id"] as? String == "dev.packaged"
                }
                if (packaged?["why"] as? String ?? "").isEmpty {
                    try? await Task.sleep(for: .milliseconds(50))
                }
            }
            report(
                "extensions packaged after leaving: \(packaged?["state"] as? String ?? "none"): "
                    + "\(packaged?["why"] as? String ?? "")"
            )
            report(
                window.programs.hookPoints.contains("hover")
                    ? "extensions moved back to the app's own hub"
                    : "extensions moved back: none answered"
            )
            await reportLayers(window, "extensions layers back on the app's own hub")
        }
    }

    /// The programs' layers shown, once the one an extension sets as it starts has come: a hub's
    /// sessions' alone, none another hub's left.
    private static func reportLayers(_ window: MainWindow, _ what: String) async {
        for _ in 0..<100 where window.programs.programLayers.isEmpty {
            try? await Task.sleep(for: .milliseconds(50))
        }
        try? await Task.sleep(for: .milliseconds(500))
        report("\(what): \(window.programs.programLayers.joined(separator: " "))")
    }

    private static func reportHover(_ what: String, _ answers: [Double]) {
        let times = answers.sorted()
        guard let most = times.last else {
            report("\(what): none asked")
            return
        }
        let at = { (q: Double) in times[min(times.count - 1, Int(Double(times.count) * q))] }
        report(
            String(
                format: "%@: %d asked, median %.2f ms, 90%% %.2f ms, most %.2f ms, %d over 4 ms",
                what,
                times.count,
                at(0.5),
                at(0.9),
                most,
                times.filter { $0 > 4 }.count
            )
        )
    }

    // The pointer across the view's clear area, row by row, a move every 16 ms, as a person's would
    // come: over the model, which fits there, and so across many of its parts.
    private static func sweep(_ window: MainWindow) async {
        guard let view = window.contentView,
            let clear = await window.programs.camera()["clear"] as? [String: Any]
        else {
            report("extensions sweep: no camera")
            return
        }
        let inset = { (side: String) in clear[side] as? Double ?? 0 }
        let left = inset("left")
        let width = view.bounds.width - left - inset("right")
        let bottom = inset("bottom")
        let height = view.bounds.height - bottom - inset("top")
        for step in 0..<360 {
            let row = step / 40
            let t = Double(step % 40) / 39
            let x = left + width * (0.2 + 0.6 * (row % 2 == 0 ? t : 1 - t))
            let y = bottom + height * (0.2 + 0.6 * Double(row) / 8)
            let event = NSEvent.mouseEvent(
                with: .mouseMoved,
                location: NSPoint(x: x, y: y),
                modifierFlags: [],
                timestamp: ProcessInfo.processInfo.systemUptime,
                windowNumber: window.windowNumber,
                context: nil,
                eventNumber: 0,
                clickCount: 0,
                pressure: 0
            )
            if let event {
                window.sendEvent(event)
            }
            try? await Task.sleep(for: .milliseconds(16))
        }
        try? await Task.sleep(for: .milliseconds(300))
    }

    // An extension that says what its sandbox allows, in a panel of its own.
    private static func checksModule(listed: String, other: String) -> String {
        """
        export async function activate(viewer) {
          const r = { protocol: viewer.welcome.protocol, surface: viewer.welcome.host.surface, origin: self.origin };
          try { indexedDB.open("library"); r.idb = "opened"; } catch (e) { r.idb = e.name; }
          try { await navigator.storage.getDirectory(); r.opfs = "opened"; } catch (e) { r.opfs = e.name; }
          try { await fetch("\(other)/no"); r.other = "reached"; } catch (e) { r.other = "refused"; }
          try { r.listed = await (await fetch("\(listed)/yes")).text(); } catch (e) { r.listed = e.message; }
          try { await viewer.request("open", { path: "/etc/hosts" }); r.open = "opened"; } catch (e) { r.open = e.code; }
          try { await WebAssembly.instantiate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0])); r.wasm = "ran"; } catch (e) { r.wasm = e.name; }
          try { r.eval = new Function("return 'ran'")(); } catch (e) { r.eval = e.name; }
          r.nested = typeof Worker + "/" + typeof RTCPeerConnection;
          try {
            const described = await viewer.request("describe");
            r.parts = described.parts;
            r.paths = (described.files ?? []).filter((file) => file && "path" in file).length;
          } catch (e) { r.parts = e.message; }
          const trips = [];
          for (let i = 0; i < 21; ++i) { const t = performance.now(); await viewer.request("layers.list"); trips.push(performance.now() - t); }
          r.trip = Number(trips.sort((a, b) => a - b)[10].toFixed(2));
          await viewer.request("panels.set", { id: "checks", title: "Checks", rows: [{ kind: "text", text: JSON.stringify(r) }] });
        }
        """
    }

    /// Whether this run is `--programs-check`'s.
    static var checkingPrograms: Bool { CommandLine.arguments.contains("--programs-check") }
    /// With `--join-check`, the app joins a launcher by itself as the person's does, which other
    /// checks' runs never do: the launcher they are pointed at starts after it.
    static var checkingJoin: Bool { CommandLine.arguments.contains("--join-check") }
    /// With `--store-check [catalogue]`, the app's own store, with no launcher: its packages run,
    /// as a check's run otherwise runs none; given a catalogue, Dusk is installed from it there.
    static var checkingStore: Bool { CommandLine.arguments.contains("--store-check") }
    /// Whether this is a test's copy of the app, under a bundle id of its own: never the person's
    /// own, in any build. Only a test's copy presses Install on a sheet or empties its store.
    static var testCopy: Bool { Bundle.main.bundleIdentifier != "com.aalok.geometryview" }

    /// With `--programs-check`, once a program answers hover and clicks: moves the pointer to the
    /// middle of the clear area and clicks there, as a person would, so the program is asked both
    /// (Launcher/test/app.test.mjs). `camera` is camera.get's answer, in points.
    static func useHooks(
        _ points: [String],
        camera: [String: Any],
        in window: NSWindow,
        viewport: ViewportView
    ) {
        guard checkingPrograms, !hooksUsed, points.contains("hover"), points.contains("click"),
            let size = camera["viewport"] as? [String: Any],
            let clear = camera["clear"] as? [String: Any],
            let width = size["width"] as? Double, let height = size["height"] as? Double
        else {
            return
        }
        hooksUsed = true
        let inset = { (side: String) in clear[side] as? Double ?? 0 }
        let x = inset("left") + (width - inset("left") - inset("right")) / 2
        let y = inset("top") + (height - inset("top") - inset("bottom")) / 2
        let location = viewport.convert(
            NSPoint(x: x, y: viewport.bounds.height - y),
            to: nil
        )
        Task {
            for type in [NSEvent.EventType.mouseMoved, .leftMouseDown, .leftMouseUp] {
                let event = NSEvent.mouseEvent(
                    with: type,
                    location: location,
                    modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    eventNumber: 0,
                    clickCount: type == .mouseMoved ? 0 : 1,
                    pressure: type == .leftMouseDown ? 1 : 0
                )
                if let event {
                    window.sendEvent(event)
                }
                try? await Task.sleep(for: .milliseconds(type == .mouseMoved ? 300 : 20))
            }
            // And a key GeometryView doesn't use, which programs that hear keys are told of.
            for type in [NSEvent.EventType.keyDown, .keyUp] {
                let event = NSEvent.keyEvent(
                    with: type,
                    location: .zero,
                    modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    characters: "j",
                    charactersIgnoringModifiers: "j",
                    isARepeat: false,
                    keyCode: 38
                )
                if let event {
                    window.sendEvent(event)
                }
            }
            report("programs hooked: clicked the view")
        }
    }
    private static var itemPassed = false
    private static var factsCopied = false
    /// The card's fold, pressed once Copy was: 1 once folding, 2 once opening, 3 once open again.
    private static var foldStep = 0
    private static var styleChosen = false

    /// With `--programs-check`, as the person's packages' styles change: reports those the look
    /// card lists, and the first time it lists "Night studio", presses it, as a person would
    /// (Launcher/test/app.test.mjs). Its look is remembered only until the run puts the settings
    /// back.
    static func useExtensionStyles(_ card: LookCard) {
        guard checkingPrograms || checkingStore else {
            return
        }
        report("styles listed: " + card.extensionStyles.map(\.name).joined(separator: "|"))
        guard !styleChosen,
            let index = card.extensionStyles.firstIndex(where: { $0.name == "Night studio" })
        else {
            return
        }
        styleChosen = true
        card.pressExtensionStyle(at: index)
        report("styles chose Night studio")
    }

    /// With `--programs-check`, as an AI app proposes a package: once the install sheet shows,
    /// reports what it says and presses Install, as a person would (Launcher/test/app.test.mjs).
    /// Only in a test's copy of the app: the person's own leaves the sheet to the person.
    static func useProposal(_ sheet: ExtensionsSheet) {
        guard checkingPrograms || checkingStore else {
            return
        }
        guard testCopy else {
            report("extensions sheet: only a test's copy of the app presses Install")
            return
        }
        Task {
            for _ in 0..<200 {
                try? await Task.sleep(for: .milliseconds(100))
                let text =
                    await sheet.evaluate(
                        "return document.querySelector('.install-sheet')?.innerText ?? ''"
                    ) as? String ?? ""
                guard !text.isEmpty else {
                    continue
                }
                let lines = text.split(whereSeparator: \.isNewline)
                report("extensions sheet: " + lines.joined(separator: " | "))
                if CommandLine.arguments.contains("--extensions-pictures"),
                    let png = await sheet.snapshot()
                {
                    report("extensions sheet picture: " + png.base64EncodedString())
                }
                _ = await sheet.evaluate(
                    "document.querySelector('.install-sheet .confirm').click()"
                )
                report("extensions sheet: pressed Install")
                return
            }
            report("extensions sheet: never shown")
        }
    }

    /// With `--store-check <catalogue>`: the Extensions page, with no launcher, uses the app's own
    /// store, whose default catalogue is the one given; Dusk is proposed from it, and Install
    /// pressed (useProposal). The look card's styles are reported as they change.
    static func checkStore(_ window: MainWindow) {
        let arguments = CommandLine.arguments
        guard checkingStore, let at = arguments.firstIndex(of: "--store-check"),
            at + 1 < arguments.count, arguments[at + 1].hasPrefix("http"),
            let quoted = try? JSONSerialization.data(withJSONObject: [arguments[at + 1]])
        else {
            return
        }
        let url = String(decoding: quoted, as: UTF8.self).dropFirst().dropLast()
        // It starts from an empty store, which only a test's copy of the app may: never the
        // person's own.
        guard testCopy else {
            report("store check: only a test's copy of the app runs it")
            return
        }
        Task {
            await Extensions.dataStore.removeData(
                ofTypes: WKWebsiteDataStore.allWebsiteDataTypes(),
                modifiedSince: .distantPast
            )
            report("store check: emptied")
            let sheet = window.extensionsSheet
            await sheet.show(tab: "find")
            _ = await sheet.evaluate("geometryViewExtensionsPage.useCatalogue(\(url))")
            useProposal(sheet)
            do {
                let answer = try await sheet.propose(id: "com.example.dusk", catalogue: nil)
                let why = (answer["why"] as? String).map { ": \($0)" } ?? ""
                report("store check: installed \(answer["installed"] as? Bool == true)\(why)")
            } catch {
                report("store check: \(error.localizedDescription)")
            }
        }
    }

    /// Where the detail card's Copy puts an item's facts: during `--programs-check`, a pasteboard of
    /// the check's own, so a test run leaves the person's clipboard as it was.
    static var pasteboard: NSPasteboard {
        CommandLine.arguments.contains("--programs-check")
            ? NSPasteboard(name: NSPasteboard.Name("com.aalok.geometryview.check")) : .general
    }

    /// With `--programs-check`, once a focused item's card has facts: presses its Copy, and reports
    /// what the pasteboard then holds, tabs and line ends written `\t` and `\n`. Then presses its
    /// fold control, as a person would, and reports the folded card's lines, `|` between them; then
    /// presses it again, and reports the card open, its Copy back.
    static func copyFacts(_ card: DetailCard, panel: DisplayPanel?) {
        guard CommandLine.arguments.contains("--programs-check"), let panel else {
            return
        }
        let copy = panel.items.contains(where: {
            $0.target_kind == GeoTargetDetail.rawValue && $0.target == 0  // Copy
        })
        if !factsCopied {
            guard copy else {
                return
            }
            factsCopied = true
            card.onCopy?()
            let copied = pasteboard.string(forType: .string) ?? ""
            let shown = copied.replacingOccurrences(of: "\t", with: "\\t")
                .replacingOccurrences(of: "\n", with: "\\n")
            report("facts copied: " + shown)
            foldStep = 1
            card.onFold?()
        } else if foldStep == 1, !copy {
            foldStep = 2
            let lines = panel.items.filter { $0.kind == GeoItemText.rawValue }.map {
                panel.text(of: $0)
            }
            report("card folded: " + lines.joined(separator: "|"))
            card.onFold?()
        } else if foldStep == 2, copy {
            foldStep = 3
            report("card opened")
        }
    }

    /// With `--programs-check`, once a layer lists two items: the pointer passes over the second's
    /// row and off the list, as a person's would, so the program hears the item hovered and then
    /// nothing (Launcher/test/app.test.mjs).
    static func passOverItems(_ list: AnnotationList) {
        guard CommandLine.arguments.contains("--programs-check"), !itemPassed else {
            return
        }
        let items = list.rows.rows.indices.filter { list.rows.rows[$0].item != nil }
        guard items.count >= 2 else {
            return
        }
        itemPassed = true
        Task {
            list.passPointer(over: items[1])
            try? await Task.sleep(for: .milliseconds(200))
            list.passPointer(over: nil)
            report("programs passed over an item")
            // The list as it shows, a group's heading after `# `; then as a search leaves it.
            report("annotations listed: " + list.listed.joined(separator: "|"))
            list.search(for: "again")
            report("annotations searched: " + list.listed.joined(separator: "|"))
            list.search(for: "")
        }
    }

    /// With `--programs-check`, once a program's panel shows: presses its first control that is
    /// not a command, then the first key a command was given, with the events a person's click and
    /// key make, and reports what the view holds and what was pressed (Launcher/test/app.test.mjs).
    static func usePrograms(_ view: PanelView, in window: NSWindow, viewport: ViewportView) {
        guard CommandLine.arguments.contains("--programs-check"), !programsUsed,
            let panel = view.panel,
            let control = panel.items.first(where: {
                $0.target_kind != 0 && $0.target & (1 << 23) == 0 && $0.kind == GeoItemRect.rawValue
            })
        else {
            return
        }
        programsUsed = true
        let targets = Set(panel.items.filter { $0.target_kind != 0 }.map(\.target))
        report("programs view: \(targets.count) controls, \(Int(panel.height.rounded())) high")
        Task {
            // The card may still be moving into place as the panel first shows: the click waits
            // until the control's centre is the panel's, as a person's would land on what they see.
            var location = NSPoint.zero
            var waited = 0
            while waited <= 2000 {
                window.contentView?.layoutSubtreeIfNeeded()
                location = view.convert(
                    NSPoint(
                        x: CGFloat(control.x + control.width / 2),
                        y: CGFloat(control.y + control.height / 2)
                    ),
                    to: nil
                )
                // hitTest takes its superview's coordinates: the window's, for the content view.
                if window.contentView?.hitTest(location) === view {
                    break
                }
                try? await Task.sleep(for: .milliseconds(50))
                waited += 50
            }
            report("programs control in place after \(waited) ms")
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = NSEvent.mouseEvent(
                    with: type,
                    location: location,
                    modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    eventNumber: 0,
                    clickCount: 1,
                    pressure: type == .leftMouseDown ? 1 : 0
                )
                if let event {
                    window.sendEvent(event)
                }
            }
            report("programs pressed a control")
            guard let key = viewport.programKeys.sorted().first else {
                return
            }
            let shift = key.hasPrefix("shift+")
            let typed = shift ? String(key.dropFirst(6)).uppercased() : key
            window.makeFirstResponder(viewport)
            for type in [NSEvent.EventType.keyDown, .keyUp] {
                let event = NSEvent.keyEvent(
                    with: type,
                    location: .zero,
                    modifierFlags: shift ? .shift : [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    characters: typed,
                    charactersIgnoringModifiers: typed,
                    isARepeat: false,
                    keyCode: 0
                )
                if let event {
                    window.sendEvent(event)
                }
            }
            report("programs pressed \(key)")
        }
    }

    /// `--programs-check <name>`: presses Disconnect beside the program of that name once it is
    /// listed, with the mouse events a click makes, to show the masthead takes the click and the
    /// launcher lets the program go (Launcher/test/app.test.mjs).
    static func pressDisconnect(
        of programs: [ConnectedProgram],
        in window: NSWindow,
        at point: @escaping (Int) -> NSPoint?
    ) {
        let arguments = CommandLine.arguments
        guard let at = arguments.firstIndex(of: "--programs-check"),
            let name = arguments.dropFirst(at + 1).first,
            let index = programs.firstIndex(where: { $0.name == name })
        else {
            return
        }
        Task {
            window.contentView?.layoutSubtreeIfNeeded()
            guard let location = point(index) else {
                report("programs pressed: no Disconnect")
                return
            }
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                let event = NSEvent.mouseEvent(
                    with: type,
                    location: location,
                    modifierFlags: [],
                    timestamp: ProcessInfo.processInfo.systemUptime,
                    windowNumber: window.windowNumber,
                    context: nil,
                    eventNumber: 0,
                    clickCount: 1,
                    pressure: type == .leftMouseDown ? 1 : 0
                )
                if let event {
                    window.sendEvent(event)
                }
            }
            report("programs pressed Disconnect: \(name)")
        }
    }

    // What connecting to 127.0.0.1:port gives: "connected", or the error.
    private static func connecting(to port: UInt16) -> String {
        let socket = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard socket >= 0 else {
            return String(cString: strerror(errno))
        }
        defer { close(socket) }
        var address = sockaddr_in()
        address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        address.sin_family = sa_family_t(AF_INET)
        address.sin_port = port.bigEndian
        address.sin_addr.s_addr = UInt32(0x7F00_0001).bigEndian
        let result = withUnsafePointer(to: &address) { pointer in
            pointer.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(socket, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        return result == 0 ? "connected" : String(cString: strerror(errno))
    }
}
