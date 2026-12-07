import AppKit
import CryptoKit
import GeometryViewEngine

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
            "--gallery-watch", "--network-probe", "--programs-check",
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

    /// `--network-probe <port>`: whether the app, and a helper spawned as the importer is, can
    /// reach 127.0.0.1:<port>. Neither may: only the network service has the network (ADR 0020,
    /// decision 11). The helper is a probe bundled into test copies alone, signed as the helpers are,
    /// so it runs in the sandbox they inherit. Returns whether it was asked for.
    static func probeNetwork() -> Bool {
        let arguments = CommandLine.arguments
        guard let at = arguments.firstIndex(of: "--network-probe"),
            let port = arguments.dropFirst(at + 1).first.flatMap(UInt16.init)
        else {
            return false
        }
        report("network app: \(connecting(to: port))")
        guard let probe = Bundle.main.path(forAuxiliaryExecutable: "geometryview-netprobe") else {
            report("network helper: no probe")
            return true
        }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: probe)
        process.arguments = [String(port)]
        let output = Pipe()
        process.standardOutput = output
        do {
            try process.run()
            process.waitUntilExit()
            let said = String(
                decoding: output.fileHandleForReading.readDataToEndOfFile(),
                as: UTF8.self
            )
            report("network helper: \(said.trimmingCharacters(in: .whitespacesAndNewlines))")
        } catch {
            report("network helper: \(error.localizedDescription)")
        }
        return true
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

    /// With `--programs-check`, once a program's command has a toolbar button: presses it, with
    /// the mouse events a click makes (Launcher/test/app.test.mjs).
    private static var buttonPressed = false
    static func pressProgramButton(
        _ buttons: [Toolbar.ProgramButton],
        in window: NSWindow,
        toolbar: Toolbar
    ) {
        guard checkingPrograms, !buttonPressed, let first = buttons.first else {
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

    /// Whether this run is `--programs-check`'s.
    static var checkingPrograms: Bool { CommandLine.arguments.contains("--programs-check") }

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
            report("programs hooked: clicked the view")
        }
    }
    private static var itemPassed = false
    private static var factsCopied = false

    /// Where the detail card's Copy puts an item's facts: during `--programs-check`, a pasteboard of
    /// the check's own, so a test run leaves the person's clipboard as it was.
    static var pasteboard: NSPasteboard {
        CommandLine.arguments.contains("--programs-check")
            ? NSPasteboard(name: NSPasteboard.Name("com.aalok.geometryview.check")) : .general
    }

    /// With `--programs-check`, once a focused item's card has facts: presses its Copy, and reports
    /// what the pasteboard then holds, tabs and line ends written `\t` and `\n`.
    static func copyFacts(_ card: DetailCard, panel: DisplayPanel?) {
        guard CommandLine.arguments.contains("--programs-check"), !factsCopied, let panel,
            panel.items.contains(where: { $0.target_kind == GeoTargetDetail.rawValue })
        else {
            return
        }
        factsCopied = true
        card.onCopy?()
        let copied = pasteboard.string(forType: .string) ?? ""
        let shown = copied.replacingOccurrences(of: "\t", with: "\\t")
            .replacingOccurrences(of: "\n", with: "\\n")
        report("facts copied: " + shown)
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
