import AppKit
import GeometryViewEngine
import UniformTypeIdentifiers

/// The single window: a full-bleed viewport with the chrome floating above it.
///
/// Every piece of chrome is its own layer tree over the Metal layer, so changing any of it never
/// draws a 3D frame.
@MainActor
final class MainWindow: NSWindow {
    private let engine: EngineHandle
    private let viewport: ViewportView
    private let dragArea = WindowDragArea()
    private let masthead = Masthead()
    private let structure: StructureCard
    private let selection = SelectionCard()
    private let detail = DetailCard()
    /// Whether the detail card is folded to its head, for this window.
    private var detailFolded = false
    // The selection card stands where it always has, or below the detail card while it shows.
    private var selectionAtTop: NSLayoutConstraint?
    private var selectionBelowDetail: NSLayoutConstraint?
    /// Programs' HTML panels: a column above the selection and detail cards, which stand below it.
    let htmlPanels = HtmlPanels()
    private var detailBelowPanels: NSLayoutConstraint?
    private let toolBar = Toolbar()
    private let status = StatusCard()
    private let holdHint = HoldHint()
    /// While a poster shows: Copy, Save PNG, Save PDF and Done, in its top right margin.
    private let posterBar = PosterBar()
    private let hoverChip = Chip()
    private let dropZone = DropZone()
    private let shortcuts = ShortcutsSheet()
    private let lookCard = LookCard()
    private let library = LibraryStore()
    private lazy var libraryCard = LibraryCard(store: library)
    private lazy var watcher = DirectoryWatcher { [weak self] paths in self?.filesChanged(paths) }
    /// The annotation layers shown over the open files.
    private lazy var layers: AnnotationLayers = {
        let layers = AnnotationLayers(engine: engine)
        layers.onFailure = { [weak self] message in self?.status.showLayerFailure(message) }
        return layers
    }()
    /// The annotation item focused, by its layer's id and its own.
    private var focused: (layer: String, item: String)?
    /// Programs on this computer that drive the window, once the launcher asks it to join.
    let programs: Programs
    /// Extensions inside the app: their web view is made with the first (Extensions.swift).
    /// The Extensions page, in a sheet, made as it is first shown (ADR 0023, decision 8).
    lazy var extensionsSheet = ExtensionsSheet(programs: programs, window: self)
    lazy var extensions: Extensions = {
        let extensions = Extensions(programs: programs, container: contentView)
        extensions.onStopped = { name, why in Automation.extensionStopped(name, why) }
        return extensions
    }()
    /// Whether the person was told that safe mode keeps their extensions from running.
    private var toldSafeMode = false
    /// The layers whose targets have resolved, by id, so a focus asked for waits for its layer.
    private var resolvedLayers = Set<String>()
    /// An item an AI app's tool asked to focus, once its layer has resolved.
    private var requestedFocus: (layer: String, item: String, place: UInt32)?
    private var openURLs: [URL] = []
    private let sectionCard = SectionCard()
    private lazy var galleryController = GalleryController(views: GalleryCheck.views)
    private lazy var galleryToolbar = GalleryToolbar(enabled: galleryController.gallery.views)
    /// Whether the gallery covers the viewport.
    private var inGallery = false
    /// A PDF being made: another waits until it is done.
    private var exportingPDF = false
    /// Where the window has been, for Back and Forward.
    private var navigation = Navigation()
    /// Going Back or Forward: what that shows is the step gone to, not a new one.
    private var walking = false
    /// Files that began opening, for the checks.
    private var opensStarted = 0
    private var look = Look.saved()
    /// The person's packages' styles, as the launcher sends them.
    private var extensionStyles: [ExtensionStyle] = []
    /// The extension's style the look is drawn in, while its package gives it.
    private var lookExtensionStyle: ExtensionStyle? {
        look.custom.isEmpty ? nil : extensionStyles.first { $0.key == look.custom }
    }
    private var exercise: Exercise?
    private var chromeCheck: ChromeCheck?
    private var accessedURLs: [URL] = []

    private var names: [String] = []
    private var progress: [UInt32: Double] = [:]
    private var perspective = false
    /// Each triangle's sides inked: kept for every file the window opens, not remembered.
    private(set) var trianglesShown = false
    private var tool = GeoToolSelect
    private var hovered: (document: UInt32, node: UInt32, face: UInt32)?
    /// Triangle mode's selection as the card shows it, in the order clicked.
    private var shownTriangles: [PickedTriangle] = []
    private var pointer: NSPoint?

    /// The sidebar, the library or structure card, put away for the whole window: remembered.
    private var sidebarHidden = UserDefaults.standard.bool(forKey: "sidebar.hidden")
    /// Which card the sidebar shows when it is out: the library, or the structure.
    private var showingLibrary = true
    /// Where the toolbars centre: right of the sidebar, or across the window once it is away.
    private var freeBesideCard: NSLayoutConstraint?
    private var freeWhole: NSLayoutConstraint?
    private static let cardWidth: CGFloat = 300
    private static let selectionWidth: CGFloat = 286
    private static let edge: CGFloat = 18
    private static let cardTop: CGFloat = 72
    private static let cardBottom: CGFloat = 96
    private static let toolbarBottom: CGFloat = 22
    private static let hintBottom: CGFloat = 86
    private static let selectionTop: CGFloat = 172
    // The view cube's square, drawn by the engine, with its margin.
    private static let cubeClearance: CGFloat = 144

    /// The height of the title bar the view extends under.
    private var titleBarHeight: CGFloat {
        let height = frame.height - contentLayoutRect.height
        return height > 0 ? height : 28
    }

    init(engine: EngineHandle) {
        self.engine = engine
        programs = Programs(engine: engine)
        structure = StructureCard(engine: engine)
        viewport = ViewportView(engine: engine)
        super.init(
            contentRect: NSRect(x: 0, y: 0, width: 1440, height: 900),
            styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
            backing: .buffered,
            defer: false
        )

        programs.host = self
        // What programs declare: laid out as wide as the detail card's content, and given no key
        // the app uses, as the person binds them.
        engine.setTakenKeys(KeyMap.shared.takenByApp)
        engine.setProgramsWidth(DetailCard.contentWidth)
        NotificationCenter.default.addObserver(
            forName: KeyMap.changed,
            object: nil,
            queue: .main
        ) { [weak engine] _ in
            MainActor.assumeIsolated { engine?.setTakenKeys(KeyMap.shared.takenByApp) }
        }
        title = "GeometryView"
        titlebarAppearsTransparent = true
        titleVisibility = .hidden
        isMovableByWindowBackground = false
        backgroundColor = Palette.paper
        isReleasedWhenClosed = false
        minSize = NSSize(width: 960, height: 600)
        // --window WxH sizes the window, for the layout checks at narrower widths; --window widest
        // opens it as wide as the widest display allows, up to 3000 by 1200, where the toolbar
        // shows every button.
        var widest: NSScreen?
        if let at = CommandLine.arguments.firstIndex(of: "--window"),
            at + 1 < CommandLine.arguments.count
        {
            let parts = CommandLine.arguments[at + 1].split(separator: "x").compactMap {
                Double($0)
            }
            if parts.count == 2 {
                setContentSize(NSSize(width: max(parts[0], 960), height: max(parts[1], 600)))
            } else if CommandLine.arguments[at + 1] == "widest" {
                widest = NSScreen.screens.max { $0.frame.width < $1.frame.width }
            }
        }
        center()
        if let area = widest?.visibleFrame {
            let size = NSSize(
                width: min(3000, area.width - 80),
                height: min(1200, area.height - 80)
            )
            setFrame(
                NSRect(
                    origin: NSPoint(x: area.midX - size.width / 2, y: area.midY - size.height / 2),
                    size: size
                ),
                display: false
            )
        }

        contentView = makeLayout()
        connect()
        showEmpty()
        if let path = GalleryCheck.folder {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [self] in
                startGallery(at: path)
            }
        }
    }

    /// --gallery <folder>: shows a connected folder's gallery, and runs its checks if asked.
    private func startGallery(at path: String) {
        let folder = URL(fileURLWithPath: path).standardizedFileURL
        guard
            let root = library.roots.first(where: {
                folder.path == $0.url.standardizedFileURL.path
                    || folder.path.hasPrefix($0.url.standardizedFileURL.path + "/")
            })
        else {
            print("gallery: \(path) is not inside a connected folder")
            let checking =
                GalleryCheck.isCheck || GalleryCheck.isLayout || GalleryCheck.settleMode != nil
                || GalleryCheck.isWalk
            if checking {
                NSApp.terminate(nil)
            }
            return
        }
        if GalleryCheck.settleMode != nil {
            // Watched from its first frame: in Illustration and Plates before it shows.
            var next = look
            next.choose(.illustration)
            apply(next, remember: false)
            _ = galleryController.setView(GeoViewPlates.rawValue)
        }
        showGallery(root: root.url, folder: folder)
        let checking =
            GalleryCheck.isCheck || GalleryCheck.isLayout || GalleryCheck.settleMode != nil
            || GalleryCheck.isWalk
        guard checking else {
            return
        }
        let check = GalleryCheck(controller: galleryController, engine: engine) {
            [weak self] style in
            guard let self, let chosen = Look.Style(rawValue: Int(style.rawValue)) else {
                return
            }
            var next = look
            next.choose(chosen)
            apply(next, remember: false)
        }
        check.usePoster = { [weak self] poster in self?.setPoster(poster) }
        check.hooks = GalleryCheck.Hooks(
            toggleLook: { [weak self] in self?.toggleLookCard(nil) },
            lookOpen: { [weak self] in !(self?.lookCard.isHidden ?? true) },
            inGallery: { [weak self] in self?.inGallery ?? false },
            pressClose: { [weak self] in self?.masthead.onClose?() },
            back: { [weak self] in self?.masthead.onBack?() },
            forward: { [weak self] in self?.masthead.onForward?() },
            steps: { [weak self] in (self?.navigation.at ?? 0, self?.navigation.steps.count ?? 0) },
            opens: { [weak self] in self?.opensStarted ?? 0 }
        )
        Task {
            await check.run(root: root.url, folder: folder)
        }
    }

    // MARK: Layout

    private func makeLayout() -> NSView {
        let root = ChromeRoot()
        root.wantsLayer = true
        // The toolbars fit their room, worked out when the width changes: the viewer's folds what
        // doesn't fit into More, the gallery's its keys and titles. Their room is the window's
        // width less the cards', as the page leaves it.
        root.onWidthChange = { [weak self] width in
            self?.fitToolbars(width)
        }
        let gallery = galleryController.view
        gallery.isHidden = true
        galleryToolbar.isHidden = true
        let views: [NSView] = [
            viewport, gallery, dragArea, masthead, structure, libraryCard, htmlPanels.column,
            selection, detail,
            toolBar,
            galleryToolbar, lookCard,
            sectionCard,
            holdHint,
            hoverChip,
            posterBar,
            status, dropZone, shortcuts,
        ]
        for view in views {
            view.translatesAutoresizingMaskIntoConstraints = false
            root.addSubview(view)
        }
        // Placed by frame where it opens, over the cards and under the sheets.
        root.addSubview(toolBar.viewsMenu, positioned: .below, relativeTo: status)
        root.addSubview(toolBar.moreMenu, positioned: .below, relativeTo: status)
        root.addSubview(toolBar.pictureMenu, positioned: .below, relativeTo: status)
        // The space right of the tree card, where the toolBar and hints centre themselves.
        let free = NSLayoutGuide()
        root.addLayoutGuide(free)
        freeBesideCard = free.leadingAnchor.constraint(equalTo: structure.trailingAnchor)
        freeWhole = free.leadingAnchor.constraint(equalTo: root.leadingAnchor)
        freeBesideCard?.isActive = !sidebarHidden
        freeWhole?.isActive = sidebarHidden

        NSLayoutConstraint.activate([
            gallery.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            gallery.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            gallery.topAnchor.constraint(equalTo: root.topAnchor),
            gallery.bottomAnchor.constraint(equalTo: root.bottomAnchor),

            viewport.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            viewport.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            viewport.topAnchor.constraint(equalTo: root.topAnchor),
            viewport.bottomAnchor.constraint(equalTo: root.bottomAnchor),

            // As tall as a title bar, and clear of the view cube in the top right.
            dragArea.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            dragArea.trailingAnchor.constraint(
                equalTo: root.trailingAnchor,
                constant: -Self.cubeClearance
            ),
            dragArea.topAnchor.constraint(equalTo: root.topAnchor),
            dragArea.heightAnchor.constraint(equalToConstant: titleBarHeight),

            // Clear of the window's buttons, in line with them.
            masthead.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 88),
            masthead.topAnchor.constraint(equalTo: root.topAnchor, constant: 10),
            masthead.trailingAnchor.constraint(lessThanOrEqualTo: root.centerXAnchor),

            structure.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: Self.edge),
            structure.topAnchor.constraint(equalTo: root.topAnchor, constant: Self.cardTop),
            structure.bottomAnchor.constraint(
                equalTo: root.bottomAnchor,
                constant: -Self.cardBottom
            ),
            structure.widthAnchor.constraint(equalToConstant: Self.cardWidth),
            libraryCard.leadingAnchor.constraint(equalTo: structure.leadingAnchor),
            libraryCard.topAnchor.constraint(equalTo: structure.topAnchor),
            libraryCard.bottomAnchor.constraint(equalTo: structure.bottomAnchor),
            libraryCard.widthAnchor.constraint(equalTo: structure.widthAnchor),

            selection.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -Self.edge),
            selection.widthAnchor.constraint(equalToConstant: Self.selectionWidth),
            detail.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -Self.edge),
            detail.widthAnchor.constraint(equalToConstant: Self.selectionWidth),
            htmlPanels.column.trailingAnchor.constraint(
                equalTo: root.trailingAnchor,
                constant: -Self.edge
            ),
            htmlPanels.column.topAnchor.constraint(
                equalTo: root.topAnchor,
                constant: Self.selectionTop
            ),
            htmlPanels.column.widthAnchor.constraint(equalToConstant: Self.selectionWidth),
            htmlPanels.column.bottomAnchor.constraint(
                lessThanOrEqualTo: root.bottomAnchor,
                constant: -Self.cardBottom
            ),
            // The detail card scrolls rather than run past the toolbar, or push the selection
            // card past it.
            detail.bottomAnchor.constraint(
                lessThanOrEqualTo: root.bottomAnchor,
                constant: -Self.cardBottom
            ),

            free.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            toolBar.centerXAnchor.constraint(equalTo: free.centerXAnchor),
            toolBar.bottomAnchor.constraint(
                equalTo: root.bottomAnchor,
                constant: -Self.toolbarBottom
            ),
            galleryToolbar.centerXAnchor.constraint(equalTo: free.centerXAnchor),
            galleryToolbar.bottomAnchor.constraint(
                equalTo: root.bottomAnchor,
                constant: -Self.toolbarBottom
            ),
            sectionCard.centerXAnchor.constraint(equalTo: toolBar.centerXAnchor),
            sectionCard.bottomAnchor.constraint(equalTo: toolBar.topAnchor, constant: -12),
            lookCard.centerXAnchor.constraint(equalTo: toolBar.centerXAnchor),
            lookCard.bottomAnchor.constraint(equalTo: toolBar.topAnchor, constant: -12),
            posterBar.topAnchor.constraint(equalTo: root.topAnchor, constant: 6),
            posterBar.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -30),
            holdHint.centerXAnchor.constraint(equalTo: free.centerXAnchor),
            holdHint.bottomAnchor.constraint(
                equalTo: root.bottomAnchor,
                constant: -Self.hintBottom
            ),

            status.centerXAnchor.constraint(equalTo: root.centerXAnchor),
            status.centerYAnchor.constraint(equalTo: root.centerYAnchor),
            status.widthAnchor.constraint(equalToConstant: 360),

            dropZone.leadingAnchor.constraint(equalTo: root.leadingAnchor, constant: 14),
            dropZone.trailingAnchor.constraint(equalTo: root.trailingAnchor, constant: -14),
            dropZone.topAnchor.constraint(equalTo: root.topAnchor, constant: 14),
            dropZone.bottomAnchor.constraint(equalTo: root.bottomAnchor, constant: -14),

            shortcuts.leadingAnchor.constraint(equalTo: root.leadingAnchor),
            shortcuts.trailingAnchor.constraint(equalTo: root.trailingAnchor),
            shortcuts.topAnchor.constraint(equalTo: root.topAnchor),
            shortcuts.bottomAnchor.constraint(equalTo: root.bottomAnchor),
        ])
        // Below the programs' panels, with no gap while there are none.
        let detailTop = detail.topAnchor.constraint(equalTo: htmlPanels.column.bottomAnchor)
        detailTop.isActive = true
        detailBelowPanels = detailTop
        let atTop = selection.topAnchor.constraint(equalTo: htmlPanels.column.bottomAnchor)
        atTop.isActive = true
        selectionAtTop = atTop
        selectionBelowDetail = selection.topAnchor.constraint(
            equalTo: detail.bottomAnchor,
            constant: 12
        )
        let keepIn = selection.bottomAnchor.constraint(
            lessThanOrEqualTo: root.bottomAnchor,
            constant: -Self.cardBottom
        )
        keepIn.priority = .defaultHigh + 1  // over the detail card's own height
        keepIn.isActive = true
        hoverChip.isHidden = true
        lookCard.isHidden = true
        sectionCard.isHidden = true
        return root
    }

    private func connect() {
        // The person's packages, run here while the launcher's requests come here, or the app's
        // own store's while none does.
        programs.onStyles = { [weak self] styles in
            self?.setExtensionStyles(ExtensionStyle.read(styles))
        }
        extensions.startWithStore()
        programs.onPackages = { [weak self] packages in
            guard let self else {
                return
            }
            if Extensions.safeMode && !packages.isEmpty && !self.toldSafeMode {
                self.toldSafeMode = true
                self.notice("Safe mode: no extension runs until GeometryView opens again")
            }
            Task { await self.extensions.run(packages) }
        }
        htmlPanels.container = contentView
        htmlPanels.onMessage = { [weak self] owner, id, json in
            self?.programs.htmlMessage(owner: owner, id: id, json: json)
        }
        htmlPanels.onClosed = { [weak self] owner, id in
            self?.programs.htmlClosed(owner: owner, id: id)
        }
        htmlPanels.onLayout = { [weak self] in
            guard let self else {
                return
            }
            let gap: CGFloat = self.htmlPanels.hasSide ? 12 : 0
            self.detailBelowPanels?.constant = gap
            self.selectionAtTop?.constant = gap
        }
        viewport.onDropFiles = { [weak self] urls in
            // Folders connect; files open, and holding Command adds them to what is shown.
            let adding = NSApp.currentEvent?.modifierFlags.contains(.command) == true
            self?.receive(urls, adding: adding)
        }
        viewport.onKeyCommand = { [weak self] command in self?.run(command) }
        viewport.onEscape = { [weak self] in self?.escapeFromViewer() ?? false }
        viewport.onToolChange = { [weak self] tool in self?.toolChanged(tool) }
        viewport.onPointerMoved = { [weak self] point in self?.pointerMoved(point) }
        viewport.onDragging = { [weak self] dragging in self?.dropZone.isHidden = !dragging }

        toolBar.onAction = { [weak self] action in self?.engine.perform(action) }
        // In the gallery, × leaves it, as Esc does at the top; in the viewer it closes the files.
        masthead.onClose = { [weak self] in
            guard let self else {
                return
            }
            if inGallery {
                leaveGalleryForWhatIsOpen()
            } else {
                closeFiles(nil)
            }
        }
        masthead.onBack = { [weak self] in self?.goBack(nil) }
        masthead.onForward = { [weak self] in self?.goForward(nil) }
        toolBar.onShowShortcuts = { [weak self] in self?.shortcuts.isHidden = false }
        toolBar.onShowExtensions = { [weak self] in self?.showExtensions(nil) }
        toolBar.onShowLook = { [weak self] in self?.toggleLookCard(nil) }
        toolBar.onTriangles = { [weak self] in self?.toggleTriangles(nil) }
        structure.switcher.onChange = { [weak self] index in self?.showLibrary(index == 0) }
        libraryCard.switcher.onChange = { [weak self] index in self?.showLibrary(index == 0) }
        libraryCard.onOpen = { [weak self] url, adding in
            adding ? self?.add(url) : self?.open(url)
        }
        libraryCard.onConnect = { [weak self] in self?.connectFolder(nil) }
        libraryCard.onHide = { [weak self] in self?.setSidebarHidden(true) }
        structure.onHide = { [weak self] in self?.setSidebarHidden(true) }
        // A control of a card a program answered: its program is told.
        detail.onProgram = { [weak self] target in self?.engine.useProgram(target) }
        // The detail card's fold control and head: it folds to its head, or opens, and stays so as
        // the focus moves from item to item. Folded, it keeps to the right, the focused item framed
        // beside it as when it is open.
        detail.onFold = { [weak self] in
            guard let self else {
                return
            }
            self.detailFolded.toggle()
            self.engine.setDetailFolded(self.detailFolded)
        }
        // The detail card's Copy: the focused item's facts, a line each, tab-separated.
        detail.onCopy = { [weak self] in
            guard let facts = self?.engine.detailFacts(), !facts.isEmpty else {
                return
            }
            let pasteboard = Automation.pasteboard
            pasteboard.clearContents()
            pasteboard.setString(facts, forType: .string)
        }
        structure.annotations.toneColor = { [weak self] tone in
            self.map {
                let style = GeoStyle(rawValue: UInt32($0.look.style.rawValue))
                return EngineHandle.toneSwatch(style: style, tone: tone)
            }
        }
        // How the rest shows around a focused item, as the Annotations list's foot last chose it.
        structure.contextFooter.onChange = { [weak self] context in
            self?.engine.setFocusContext(context)
        }
        engine.setFocusContext(ContextFooter.saved)
        toolBar.onShowSidebar = { [weak self] in self?.setSidebarHidden(false) }
        galleryToolbar.onShowSidebar = { [weak self] in self?.setSidebarHidden(false) }
        toolBar.setSidebarShown(!sidebarHidden)
        galleryToolbar.setSidebarShown(!sidebarHidden)
        galleryController.view.contentInsets = galleryInsets
        libraryCard.onShowFolder = { [weak self] root, folder in
            self?.showGallery(root: root, folder: folder)
        }
        galleryController.onOpen = { [weak self] url in self?.openFromGallery(url) }
        galleryController.onLeave = { [weak self] in self?.leaveGalleryForWhatIsOpen() }
        galleryController.onEnteredFolder = { [weak self] left, shown in
            guard let self, let root = galleryController.root else {
                return
            }
            navigation.keep(shown, for: .folder(root: root, path: left))
            visited()
        }
        galleryController.onFolderChanged = { [weak self] in self?.refreshMasthead() }
        galleryController.onChanged = { [weak self] in self?.refreshGalleryToolbar() }
        galleryController.onSearchChanged = { [weak self] in self?.refreshGallerySearch() }
        galleryController.view.onLeavePoster = { [weak self] in self?.setPoster(false) }
        galleryController.view.onEscape = { [weak self] in self?.dismissCard() ?? false }
        galleryController.setStyle(look.engineLook.style)
        galleryToolbar.onView = { [weak self] view in self?.galleryController.setView(view) }
        galleryToolbar.onSheet = { [weak self] options in
            self?.galleryController.setSheet(options)
        }
        galleryToolbar.onShowLook = { [weak self] in self?.toggleLookCard(nil) }
        galleryToolbar.onPoster = { [weak self] in self?.togglePoster(nil) }
        toolBar.onCopyPicture = { [weak self] in self?.copy(nil) }
        toolBar.onSavePicture = { [weak self] in self?.savePicture(nil) }
        posterBar.onCopy = { [weak self] in self?.copy(nil) }
        posterBar.onSavePNG = { [weak self] in self?.exportPoster(nil) }
        posterBar.onSavePDF = { [weak self] in self?.exportPDF(nil) }
        posterBar.onDone = { [weak self] in self?.setPoster(false) }
        galleryToolbar.onLadders = { [weak self] shared in
            self?.galleryController.setLadders(shared: shared)
        }
        galleryToolbar.onAtlasLevel = { [weak self] level in
            self?.galleryController.atlas(level: level)
        }
        galleryToolbar.onAtlasStep = { [weak self] step in
            self?.galleryController.atlas(step: step)
        }
        galleryToolbar.onCatalogue = { [weak self] step, spread in
            self?.galleryController.catalogue(step: step, spread: spread)
        }
        libraryCard.onSearch = { [weak self] query in self?.galleryController.search(query) }
        libraryCard.onSearchDone = { [weak self] in
            guard let self, inGallery else {
                return
            }
            makeFirstResponder(galleryController.view)
        }
        libraryCard.onChoose = { [weak self] in self?.chooseFile(adding: false) }
        libraryCard.onReopen = { [weak self] file, adding in self?.reopen(file, adding: adding) }
        status.onOpen = { [weak self] in self?.chooseFile(adding: false) }
        status.onConnect = { [weak self] in self?.connectFolder(nil) }
        toolBar.onOpen = { [weak self] in self?.chooseFile(adding: false) }
        toolBar.onConnect = { [weak self] in self?.connectFolder(nil) }
        library.onChange = { [weak self] in
            guard let self else {
                return
            }
            libraryCard.reload()
            watchFiles()
            // A folder disconnected while it is listed: listed no further.
            if let root = galleryController.root,
                !library.roots.contains(where: {
                    $0.url.standardizedFileURL == root.standardizedFileURL
                })
            {
                galleryController.stopListing()
            }
        }
        watchFiles()
        toolBar.onShowSection = { [weak self] in self?.toggleSectionCard() }
        sectionCard.onChange = { [weak self] section in self?.engine.setSection(section) }
        lookCard.onChange = { [weak self] look in self?.apply(look) }
        lookCard.show(look)
        masthead.setOnDarkSheet(look.style.onDark)
        engine.setLook(look)
        // --plain leaves out the view cube and scale bar, for pictures.
        if CommandLine.arguments.contains("--plain") {
            engine.setOverlayShown(false)
        }
        toolBar.pick.onChange = { [weak self] index in
            self?.engine.setSelectionMode(GeoSelectionMode(rawValue: UInt32(index)))
            self?.refreshSelection()
        }
        toolBar.projection.onChange = { [weak self] index in
            guard let self, (index == 1) != perspective else {
                return
            }
            perspective = index == 1
            engine.perform(GeoActionToggleProjection)
        }
        toolBar.onProjection = { [weak self] persp in
            guard let self, persp != perspective else {
                return
            }
            perspective = persp
            engine.perform(GeoActionToggleProjection)
        }
        selection.onAction = { [weak self] action in self?.engine.perform(action) }
        shortcuts.onClose = { [weak self] in self?.shortcuts.isHidden = true }

        engine.onEvent = { [weak self] event in
            self?.handle(event)
        }
    }

    // MARK: Files

    /// Opens a file in place of whatever is shown.
    func open(_ url: URL) {
        for accessed in accessedURLs {
            accessed.stopAccessingSecurityScopedResource()
        }
        accessedURLs = []
        openURLs = []
        libraryCard.openPaths = []
        names = []
        progress = [:]
        structure.reset()
        forgetHover()
        selection.isHidden = true
        clearSection()
        forgetLayers()
        add(url, replacing: true)
    }

    /// The layers go with the files they were on.
    private func forgetLayers() {
        layers.reset()
        resolvedLayers = []
        requestedFocus = nil
        focused = nil
    }

    /// The next file starts without a cut, as the engine does: the card's cuts go off, keeping
    /// where they were placed.
    private func clearSection() {
        var section = sectionCard.section
        section.enabled = (false, false, false)
        sectionCard.show(section)
        sectionCard.isHidden = true
    }

    /// Whether anything is open, for File ▸ Close.
    var hasFiles: Bool { !names.isEmpty }

    /// Closes everything open, and returns to the Library and the invitation to open something.
    @objc func closeFiles(_ sender: Any?) {
        for accessed in accessedURLs {
            accessed.stopAccessingSecurityScopedResource()
        }
        accessedURLs = []
        openURLs = []
        libraryCard.openPaths = []
        names = []
        progress = [:]
        forgetLayers()
        watchFiles()
        structure.reset()
        forgetHover()
        selection.isHidden = true
        lookCard.isHidden = true
        clearSection()
        engine.close()
        programs.closed()
        refreshMasthead()
        showLibrary(true)
        // In the gallery the files close behind it, and it stays.
        if !inGallery {
            showEmpty()
        }
    }

    /// Opens a file alongside what is shown.
    func add(_ url: URL) {
        add(url, replacing: false)
    }

    private func add(_ url: URL, replacing: Bool) {
        opensStarted += 1
        // A launcher on this computer, now or later, hears of it and serves its programs here.
        programs.wantLauncher()
        // A part opened from anywhere shows, over the gallery if that was up: Back returns to it.
        if inGallery {
            keepGallery()
            leaveGallery()
        }
        // The sandbox grant travels with the URL, and a path alone would not carry it. Access stays
        // active while the file is open, because the import helper reads it after this returns.
        if url.startAccessingSecurityScopedResource() {
            accessedURLs.append(url)
        }
        names.append(url.lastPathComponent)
        openURLs.append(url)
        libraryCard.openPaths = Set(openURLs.map(\.path))
        watchFiles()
        structure.addDocument(named: url.lastPathComponent)
        // The left card stays as the person left it: they may be browsing the Library file by file.
        // The structure card is made ready for when they switch to it.
        structure.showNothing(false)
        // `--card structure` turns to the structure on opening, for pictures and checks.
        if let at = CommandLine.arguments.firstIndex(of: "--card"),
            CommandLine.arguments.dropFirst(at + 1).first == "structure"
        {
            showLibrary(false)
        }
        status.isHidden = true
        if replacing {
            engine.open(path: url.path)
        } else {
            engine.add(path: url.path)
        }
        // The layers beside it, if there are any, show once its model is in.
        layers.showBeside(url)
        watchFiles()
        if !walking {
            if replacing {
                navigation.visit(.files(openURLs))
            } else {
                navigation.add(.files(openURLs))
            }
        }
        refreshMasthead()
    }

    /// Dropped or handed over: folders connect, and open in the Library; STEP and STL files open.
    func receive(_ urls: [URL], adding: Bool) {
        var files: [URL] = []
        var layerFiles: [URL] = []
        var connected = false
        for url in urls {
            if (try? url.resourceValues(forKeys: [.isDirectoryKey]))?.isDirectory == true {
                libraryCard.expand(library.connect(url))
                connected = true
            } else if FileNode.extensions.contains(url.pathExtension.lowercased()) {
                files.append(url)
            } else if AnnotationLayers.isLayer(url) {
                layerFiles.append(url)
            } else {
                status.showFailure("\(url.lastPathComponent) is not a STEP or STL file.")
            }
        }
        for (index, url) in files.enumerated() {
            if adding || index > 0 {
                add(url)
            } else {
                open(url)
            }
        }
        // Over the files open, or those just opened with them.
        layerFiles.forEach(showLayer)
        if connected, files.isEmpty {
            showLibrary(true)
        }
    }

    /// A recent file, from where it is now.
    private func reopen(_ file: RecentFile, adding: Bool) {
        guard let url = library.resolve(file) else {
            status.showFailure("\(file.name) is no longer where it was.")
            return
        }
        adding ? add(url) : open(url)
    }

    func chooseFile(adding: Bool) {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseDirectories = false
        // Annotation layers too, which show over what is open.
        panel.allowedContentTypes = ["stl", "step", "stp", "json"].compactMap {
            UTType(filenameExtension: $0)
        }
        panel.beginSheetModal(for: self) { [weak self] response in
            guard response == .OK else {
                return
            }
            self?.receive(panel.urls, adding: adding)
        }
    }

    // MARK: Commands

    @objc func performAction(_ sender: NSMenuItem) {
        engine.perform(GeoAction(rawValue: UInt32(sender.tag)))
    }

    @objc func chooseSelectionMode(_ sender: NSMenuItem) {
        setMode(GeoSelectionMode(rawValue: UInt32(sender.tag)))
    }

    @objc func toggleProjection(_ sender: Any?) {
        run(.toggleProjection)
    }

    @objc func toggleTriangles(_ sender: Any?) {
        setTriangles(!trianglesShown)
    }

    /// Shows or hides each triangle's sides: the button, the menu's tick and the engine agree.
    private func setTriangles(_ shown: Bool) {
        trianglesShown = shown
        toolBar.trianglesShown = shown
        engine.setTriangles(shown)
    }

    // MARK: Requests from AI apps

    /// What an AI app's tool asked to see, through geometryview://show?file=…&isolate=…&style=…
    /// &colour=…&triangles=1, sent just after the file itself: some parts shown alone, a style and
    /// colours, and the triangles. The request names the file, which the app opens through the
    /// usual route, with its sandbox grant; the request itself reads nothing.
    struct ShowRequest {
        var path: String
        var isolate: [String]
        var style: Look.Style?
        var colour: Look.Colour?
        /// Each triangle's sides shown, if asked: `triangles=1`.
        var triangles: Bool?
        /// An item to focus, by its layer's id and its own (`layer=…&focus=…`), once the layer,
        /// sent as a file just before, has resolved; and how it shows the rest (`context=glass`).
        var focus: (layer: String, item: String)?
        var context: GeoFocusContext?
        /// The focused item's place to frame, from 1 (`place=2`).
        var place: UInt32 = 0

        init?(url: URL) {
            guard url.scheme == "geometryview", url.host == "show",
                let items = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems,
                let path = items.first(where: { $0.name == "file" })?.value
            else {
                return nil
            }
            let value = { (name: String) in items.first { $0.name == name }?.value?.lowercased() }
            self.path = path
            isolate = items.filter { $0.name == "isolate" }.compactMap(\.value).filter {
                !$0.isEmpty
            }
            style = value("style").flatMap { name in
                Look.Style.allCases.first { $0.title.lowercased() == name }
            }
            colour = value("colour").flatMap { name in
                Look.Colour.allCases.first { $0.title.lowercased() == name }
            }
            triangles = value("triangles").map { $0 == "1" || $0 == "true" }
            let raw = { (name: String) in items.first { $0.name == name }?.value }
            if let layer = raw("layer"), let item = raw("focus"), !layer.isEmpty, !item.isEmpty {
                focus = (layer: layer, item: item)
            }
            context = value("context").flatMap { name in
                ["quiet": GeoFocusQuiet, "glass": GeoFocusGlass, "hidden": GeoFocusHidden][name]
            }
            place = value("place").flatMap { UInt32($0) } ?? 0
        }
    }

    private var requestedShow: ShowRequest?

    func show(_ request: ShowRequest) {
        if request.style != nil || request.colour != nil {
            var next = look
            if let style = request.style {
                next.choose(style)
            }
            if let colour = request.colour {
                next.colour = colour
            }
            apply(next, remember: false)
        }
        if let triangles = request.triangles {
            setTriangles(triangles)
        }
        if let context = request.context {
            engine.setFocusContext(context)
            structure.contextFooter.show(context)  // shown, not remembered
        }
        requestedShow = request.isolate.isEmpty ? nil : request
        showAsRequested()
        if let focus = request.focus {
            // The layer came as a file: its id is the one a file's shows under.
            requestedFocus = (AnnotationLayers.fileId(focus.layer), focus.item, request.place)
            focusAsRequested()
        }
    }

    /// Shows the requested parts alone, once the file's model is in and the scene is complete.
    private func showAsRequested() {
        guard let request = requestedShow, progress.isEmpty,
            let document = openURLs.firstIndex(where: { $0.path == request.path }),
            document < structure.tree.documents.count,
            let model = structure.tree.documents[document].model
        else {
            return
        }
        requestedShow = nil
        engine.perform(GeoActionShowAll)
        engine.perform(GeoActionClearSelection)
        // Only the outermost of nested matches: "rotor" finds the rotor assembly and its
        // rotor_core, and selecting the core again, inside the selected assembly, would take it out.
        let matches = Set(request.isolate.flatMap { model.search($0).matches })
        var found = 0
        var insideMatch = 0
        for node in matches.sorted() where node >= insideMatch {
            guard model.nodes[node].kind != GeoNodeBody.rawValue else {
                continue
            }
            engine.selectNode(document: UInt32(document), node: UInt32(node), extend: true)
            found += 1
            insideMatch = Int(model.nodes[node].subtree_end)
        }
        if found > 0 {
            engine.perform(GeoActionIsolate)
            engine.perform(GeoActionClearSelection)
        }
    }

    // MARK: Look

    /// Shows `newLook`, and remembers it unless an AI app's request chose it.
    private func apply(_ newLook: Look, remember: Bool = true) {
        look = newLook
        if remember {
            look.save()
        }
        lookCard.show(look)
        masthead.setOnDarkSheet(lookExtensionStyle?.onDark ?? look.style.onDark)
        engine.setLook(look)
        engine.setStyleData(lookExtensionStyle?.json)
        galleryController.setStyle(look.engineLook.style)
        programs.styled()
    }

    /// The person's packages' styles changed: the card lists them, and a look drawn in one that
    /// went is drawn in its base.
    private func setExtensionStyles(_ styles: [ExtensionStyle]) {
        guard styles != extensionStyles else {
            return
        }
        extensionStyles = styles
        lookCard.setExtensionStyles(styles)
        apply(look, remember: false)
        Automation.useExtensionStyles(lookCard)
    }

    @objc func chooseStyle(_ sender: NSMenuItem) {
        guard let style = Look.Style(rawValue: sender.tag) else {
            return
        }
        var next = look
        next.choose(style)
        apply(next)
    }

    @objc func chooseColour(_ sender: NSMenuItem) {
        guard let colour = Look.Colour(rawValue: sender.tag) else {
            return
        }
        var next = look
        next.colour = colour
        apply(next)
    }

    @objc func chooseGhosts(_ sender: NSMenuItem) {
        guard let ghosts = Look.Ghosts(rawValue: sender.tag) else {
            return
        }
        var next = look
        next.ghosts = ghosts
        apply(next)
    }

    @objc func toggleShadow(_ sender: Any?) {
        var next = look
        next.shadow.toggle()
        apply(next)
    }

    @objc func toggleLookCard(_ sender: Any?) {
        lookCard.isHidden.toggle()
        sectionCard.isHidden = true
    }

    // MARK: Library

    /// Shows the library, or the structure of what is open, in the left card; the structure card
    /// says so when nothing is open.
    private func showLibrary(_ show: Bool) {
        showingLibrary = show
        libraryCard.isHidden = !show || sidebarHidden
        structure.isHidden = show || sidebarHidden
        structure.showNothing(names.isEmpty)
        libraryCard.switcher.selected = 0
        structure.switcher.selected = 1
        updateInsets()
    }

    /// Watches the connected folders, and the open files wherever they are, so an edit reloads.
    private func watchFiles() {
        let files = openURLs + layers.urls
        watcher.watch(library.roots.map(\.url.path) + files.map(\.path))
    }

    // MARK: Annotation layers

    /// Shows an annotation layer file over the files open: opened, dropped or sent by an AI app's
    /// tool.
    func showLayer(_ url: URL) {
        guard !names.isEmpty else {
            status.showLayerFailure("Open a model first, then its annotation layer.")
            return
        }
        layers.show(url)
        watchFiles()
    }

    /// A layer's report: a refusal is said, and a focus asked for of it follows.
    private func layerReported(_ report: String) {
        Automation.report("annotations \(report)")
        guard let object = try? JSONSerialization.jsonObject(with: Data(report.utf8)),
            let fields = object as? [String: Any]
        else {
            return
        }
        let id = fields["layer"] as? String
        if let refused = fields["refused"] as? String {
            status.showLayerFailure(id.map { "The layer \($0) was refused: \(refused)" } ?? refused)
            return
        }
        guard let id else {
            return
        }
        resolvedLayers.insert(id)
        focusAsRequested()
    }

    /// Focuses the item an AI app's tool asked for, once its layer has resolved.
    private func focusAsRequested() {
        guard let request = requestedFocus, resolvedLayers.contains(request.layer) else {
            return
        }
        requestedFocus = nil
        engine.focus(layer: request.layer, item: request.item)
        if request.place > 0 {
            engine.focusPlace(request.place)  // after the focus: the engine takes them in order
        }
    }

    @objc func connectFolder(_ sender: Any?) {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = true
        panel.prompt = "Connect"
        panel.beginSheetModal(for: self) { [weak self] response in
            guard response == .OK, let self else {
                return
            }
            for url in panel.urls {
                libraryCard.expand(library.connect(url))
            }
            showLibrary(true)
        }
    }

    /// Lists changed folders again, and reloads an open file that changed on disk.
    private func filesChanged(_ paths: [String]) {
        var folders = Set<String>()
        var reload = false
        var appeared = false
        for path in paths {
            folders.insert((path as NSString).deletingLastPathComponent)
            folders.insert(path)
            reload = reload || openURLs.contains { $0.path == path }
            if !reload, !layers.changed(path), layers.appeared(path, beside: openURLs) {
                appeared = true
            }
        }
        if appeared {
            watchFiles()
        }
        for folder in folders {
            for root in library.roots {
                if let node = root.find(folder), node.isDirectory {
                    libraryCard.refresh(node)
                }
            }
        }
        if reload {
            // An edited file has a new cache key, so opening it again imports what changed. The
            // layers shown on it show again.
            let urls = openURLs
            let shownLayers = layers.openedURLs
            if let first = urls.first {
                open(first)
                urls.dropFirst().forEach { add($0) }
                for layer in shownLayers {
                    layers.show(layer)
                }
            }
        }
    }

    // MARK: Section

    private func toggleSectionCard() {
        sectionCard.isHidden.toggle()
        lookCard.isHidden = true
    }

    /// S cuts across X at the middle, or, with a cut open, removes every cut.
    @objc func toggleSection(_ sender: Any?) {
        var section = sectionCard.section
        if sectionCard.isCutting {
            section.enabled = (false, false, false)
            sectionCard.isHidden = true
        } else {
            section.enabled.0 = true
            sectionCard.isHidden = false
            lookCard.isHidden = true
        }
        sectionCard.show(section)
        engine.setSection(section)
    }

    // MARK: Sidebar

    /// Hide Sidebar / Show Sidebar (⌃⌘S).
    @objc func toggleSidebar(_ sender: Any?) {
        setSidebarHidden(!sidebarHidden)
    }

    /// The sidebar put away or brought back, and remembered: the toolbars centre on the room left,
    /// the gallery takes it, and framing keeps clear of the card only while it is out. The camera
    /// stays: F frames the model again.
    private func setSidebarHidden(_ hidden: Bool) {
        sidebarHidden = hidden
        UserDefaults.standard.set(hidden, forKey: "sidebar.hidden")
        freeBesideCard?.isActive = !hidden
        freeWhole?.isActive = hidden
        toolBar.setSidebarShown(!hidden)
        galleryToolbar.setSidebarShown(!hidden)
        if !galleryController.gallery.poster {
            galleryController.view.contentInsets = galleryInsets
        }
        if let width = contentView?.bounds.width {
            fitToolbars(width)
        }
        showLibrary(inGallery || showingLibrary)
    }

    /// Where the gallery shows: right of the sidebar, or the window less its edge once it is away.
    private var galleryInsets: NSEdgeInsets {
        NSEdgeInsets(top: 96, left: sidebarHidden ? 18 : 340, bottom: 84, right: 18)
    }

    /// The toolbars fit the window's width less the sidebar's room, as the page leaves it.
    private func fitToolbars(_ width: CGFloat) {
        let room: CGFloat = sidebarHidden ? 36 : 336
        toolBar.fit(available: width - room)
        galleryToolbar.fit(available: width - room)
    }

    /// Ticks the menu's look items.
    override func validateMenuItem(_ item: NSMenuItem) -> Bool {
        switch item.action {
        case #selector(copy(_:)), #selector(savePicture(_:)):
            return inGallery || !names.isEmpty
        case #selector(toggleSidebar(_:)):
            item.title = sidebarHidden ? "Show Sidebar" : "Hide Sidebar"
            return !galleryController.gallery.poster
        case #selector(togglePoster(_:)):
            item.state = galleryController.gallery.poster ? .on : .off
            return inGallery
        case #selector(goBack(_:)):
            return navigation.canGoBack && !galleryController.gallery.poster
        case #selector(goForward(_:)):
            return navigation.canGoForward && !galleryController.gallery.poster
        case #selector(exportPoster(_:)):
            return inGallery
        case #selector(exportPDF(_:)):
            return inGallery && !exportingPDF
        case #selector(chooseGalleryView(_:)):
            let enabled = galleryController.gallery.views & (1 << UInt32(item.tag)) != 0
            item.isHidden = !enabled
            item.state = inGallery && item.tag == Int(galleryController.gallery.view) ? .on : .off
            return inGallery && enabled
        case #selector(chooseStyle(_:)):
            item.state = item.tag == look.style.rawValue && lookExtensionStyle == nil ? .on : .off
        case #selector(chooseColour(_:)):
            item.state = item.tag == look.colour.rawValue ? .on : .off
            return lookExtensionStyle?.usesColour ?? look.style.usesColour
        case #selector(chooseGhosts(_:)):
            item.state = item.tag == look.ghosts.rawValue ? .on : .off
        case #selector(toggleShadow(_:)):
            item.state = look.shadow ? .on : .off
        case #selector(toggleTriangles(_:)):
            item.state = trianglesShown ? .on : .off
            return !names.isEmpty
        case #selector(chooseSelectionMode(_:)):
            item.state = item.tag == toolBar.pick.selected ? .on : .off
            if item.tag == Int(GeoSelectTriangles.rawValue) {
                item.isHidden = !toolBar.meshes
                return toolBar.meshes
            }
        default:
            return super.validateMenuItem(item)
        }
        return true
    }

    @objc func showShortcuts(_ sender: Any?) {
        shortcuts.isHidden = false
    }

    @objc func showExtensions(_ sender: Any?) {
        Task { await extensionsSheet.show() }
    }

    /// A short notice over the view, such as what was just copied; or a longer one, for `seconds`.
    func notice(_ text: String) {
        holdHint.notice(text)
    }

    func notice(_ text: String, seconds: Double) {
        holdHint.notice(text, seconds: seconds)
    }

    private func run(_ command: KeyCommand) {
        switch command {
        case .perform(GeoActionClearSelection):
            // Esc, by default: what is open closes first, and only then the selection clears.
            if !dismissCard() {
                engine.perform(GeoActionClearSelection)
            }
        case .perform(let action):
            engine.perform(action)
        case .selectionMode(let mode):
            setMode(mode)
        case .toggleProjection:
            perspective.toggle()
            toolBar.projection.selected = perspective ? 1 : 0
            engine.perform(GeoActionToggleProjection)
        case .showShortcuts:
            shortcuts.isHidden.toggle()
        case .toggleSection:
            toggleSection(nil)
        case .toggleTriangles:
            // As the button and the menu item: only with something open.
            if !names.isEmpty {
                toggleTriangles(nil)
            }
        }
    }

    private func setMode(_ mode: GeoSelectionMode) {
        // Triangles only while a mesh file is open, as the engine has it.
        guard mode != GeoSelectTriangles || toolBar.meshes else {
            return
        }
        toolBar.pick.selected = Int(mode.rawValue)
        engine.setSelectionMode(mode)
        refreshSelection()
    }

    override func resignKey() {
        super.resignKey()
        viewport.releaseHeldTool()
    }

    override func cancelOperation(_ sender: Any?) {
        _ = escapeFromViewer()
    }

    /// Esc in the viewer: closes a card, or else goes back to the gallery, where that is the step
    /// behind.
    private func escapeFromViewer() -> Bool {
        if dismissCard() {
            return true
        }
        if focused != nil {
            engine.perform(GeoActionLeaveFocus)
            return true
        }
        if !inGallery, case .folder = navigation.behind?.place {
            goBack(nil)
            return true
        }
        return false
    }

    // MARK: Back and forward

    /// What shows: the folder in the gallery, or else the files open.
    private var shownPlace: Navigation.Place? {
        if inGallery, let root = galleryController.root {
            return .folder(root: root, path: galleryController.gallery.folder)
        }
        return openURLs.isEmpty ? nil : .files(openURLs)
    }

    /// What shows changed: a step, unless it is the one beside, or Back and Forward walked to it.
    private func visited() {
        if !walking, let place = shownPlace {
            navigation.visit(place)
        }
        refreshMasthead()
    }

    /// Keeps what the gallery's folder shows, before something else shows in its place.
    private func keepGallery() {
        guard inGallery, let root = galleryController.root else {
            return
        }
        navigation.keep(
            galleryController.view.shown(),
            for: .folder(root: root, path: galleryController.gallery.folder)
        )
    }

    /// × in the gallery, or Esc at its top: the files open behind it show again.
    private func leaveGalleryForWhatIsOpen() {
        keepGallery()
        leaveGallery()
        visited()
    }

    @objc func goBack(_ sender: Any?) {
        walk { $0.back() }
    }

    @objc func goForward(_ sender: Any?) {
        walk { $0.forward() }
    }

    /// The mouse's back and forward buttons go Back and Forward, wherever the pointer is. Its
    /// other extra buttons pan, as the middle one does.
    override func sendEvent(_ event: NSEvent) {
        let sideButton = event.buttonNumber == 3 || event.buttonNumber == 4
        if sideButton, [.otherMouseDown, .otherMouseUp, .otherMouseDragged].contains(event.type) {
            if event.type == .otherMouseDown {
                event.buttonNumber == 3 ? goBack(nil) : goForward(nil)
            }
            return
        }
        super.sendEvent(event)
    }

    /// A swipe between pages, where the trackpad is set to swipe with three fingers: Back and
    /// Forward. Two-finger swipes stay with the gallery's lanes and with turning the model.
    override func swipe(with event: NSEvent) {
        if event.deltaX > 0 {
            goBack(nil)
        } else if event.deltaX < 0 {
            goForward(nil)
        } else {
            super.swipe(with: event)
        }
    }

    var canGoBack: Bool { navigation.canGoBack }
    var canGoForward: Bool { navigation.canGoForward }

    /// Shows the step Back or Forward goes to: a folder as it was left, or files, which are still
    /// open behind the gallery if they were the last shown, and are opened again if not.
    private func walk(_ move: (inout Navigation) -> Navigation.Step?) {
        // A poster shows the folder as a page to save; it is put away first.
        if galleryController.gallery.poster {
            return
        }
        keepGallery()
        guard let step = move(&navigation) else {
            NSSound.beep()
            return
        }
        walking = true
        defer {
            walking = false
            refreshMasthead()
        }
        switch step.place {
        case .folder(let root, let path):
            let connected = library.roots.contains {
                $0.url.standardizedFileURL == root.standardizedFileURL
            }
            guard connected else {
                status.showFailure("\(root.lastPathComponent) is no longer connected.")
                return
            }
            if galleryController.root == root {
                if !galleryController.goTo(folder: path) {
                    let name = path.isEmpty ? root.lastPathComponent : path
                    status.showFailure("\(name) is no longer there.")
                }
            } else {
                galleryController.show(root: root, folder: root.appendingPathComponent(path))
            }
            if !inGallery {
                enterGallery()
            }
            if let shown = step.shown {
                galleryController.view.restore(shown)
                refreshGalleryToolbar()
            }
        case .files(let urls):
            if urls == openURLs {
                if inGallery {
                    leaveGallery()
                }
            } else {
                for (index, url) in urls.enumerated() {
                    if index == 0 {
                        open(url)
                    } else {
                        add(url)
                    }
                }
            }
        }
    }

    // MARK: Gallery

    /// Shows a connected folder's gallery over the viewport, the Library beside it.
    private func showGallery(root: URL, folder: URL) {
        keepGallery()
        galleryController.show(root: root, folder: folder)
        enterGallery()
        visited()
    }

    private func enterGallery() {
        inGallery = true
        galleryController.view.isHidden = false
        // The viewport is covered: it draws nothing until uncovered.
        engine.setCovered(true)
        status.isHidden = true
        toolBar.isHidden = true
        galleryToolbar.isHidden = false
        refreshGalleryToolbar()
        selection.isHidden = true
        detail.isHidden = true
        hoverChip.isHidden = true
        showLibrary(true)
        refreshGallerySearch()
        refreshMasthead()
        makeFirstResponder(galleryController.view)
    }

    private func refreshGalleryToolbar() {
        galleryToolbar.show(
            view: galleryController.gallery.view,
            sheet: galleryController.sheet,
            style: look.style.title,
            laddersShared: galleryController.laddersShared,
            atlasLevel: galleryController.gallery.atlasLevel,
            catalogue: galleryController.gallery.catalogue
        )
    }

    private func refreshGallerySearch() {
        libraryCard.showSearch(
            inGallery,
            query: galleryController.gallery.search,
            found: galleryController.gallery.matches
        )
    }

    /// Show as Poster (⌥⌘P): the view printed on one sheet, the cards and toolbar put away. Esc
    /// or the same item again comes back.
    @objc func togglePoster(_ sender: Any?) {
        guard inGallery else {
            return
        }
        setPoster(!galleryController.gallery.poster)
    }

    private func setPoster(_ poster: Bool) {
        // Only the gallery shows a poster: once it has been left (an export finishing late, say),
        // the poster is put away and the viewer's chrome left as it is.
        let poster = poster && inGallery
        galleryController.view.contentInsets =
            poster ? NSEdgeInsets(top: 30, left: 30, bottom: 30, right: 30) : galleryInsets
        if inGallery {
            for view in [masthead, galleryToolbar] as [NSView] {
                view.isHidden = poster
            }
            libraryCard.isHidden = poster || sidebarHidden
        }
        posterBar.isHidden = !poster
        if poster {
            dismissCard()
        }
        galleryController.setPoster(poster)
    }

    /// Export as PDF… (⌥⇧⌘E): the view as a poster, or in Catalogue the whole book, saved where
    /// the person chooses. A book can take a while: the masthead counts its pages meanwhile.
    @objc func exportPDF(_ sender: Any?) {
        guard inGallery, !exportingPDF else {
            return
        }
        let book = galleryController.gallery.view == GeoViewCatalogue.rawValue
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.pdf]
        panel.nameFieldStringValue =
            "\(galleryController.title) \(book ? "catalogue" : "poster").pdf"
        panel.beginSheetModal(for: self) { [weak self] response in
            guard let self, response == .OK, let url = panel.url else {
                return
            }
            exportingPDF = true
            let wasPoster = galleryController.gallery.poster
            if !wasPoster {
                setPoster(true)
            }
            // The masthead, put away for the poster, comes back to count the pages; the PDF is
            // drawn from the gallery's own layers, so it is not in it.
            masthead.isHidden = false
            Task { @MainActor in
                let data = await self.galleryController.posterPDF { page, pages in
                    self.masthead.show(
                        title: self.galleryController.title,
                        subtitle: "Saving page \(page) of \(pages)\u{2026}"
                    )
                    self.masthead.setProgress(Double(page - 1) / Double(max(1, pages)))
                }
                self.masthead.setProgress(nil)
                if self.inGallery {
                    self.masthead.show(
                        title: self.galleryController.title,
                        subtitle: self.galleryController.subtitle
                    )
                    self.setPoster(wasPoster)
                } else {
                    self.setPoster(false)  // left meanwhile: the viewer's masthead, as it was
                    self.refreshMasthead()
                }
                self.exportingPDF = false
                try? data?.write(to: url)
            }
        }
    }

    /// Export Poster as PNG… (⇧⌘E): the view as a poster, saved where the person chooses.
    @objc func exportPoster(_ sender: Any?) {
        guard inGallery else {
            return
        }
        let wasPoster = galleryController.gallery.poster
        if !wasPoster {
            setPoster(true)
        }
        galleryController.settleNow()  // what has arrived, on the poster
        let image = galleryController.view.posterImage()
        if !wasPoster {
            setPoster(false)
        }
        guard let image else {
            return
        }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.png]
        panel.nameFieldStringValue = "\(galleryController.title) poster.png"
        panel.beginSheetModal(for: self) { response in
            guard response == .OK, let url = panel.url, let data = Picture.png(image) else {
                return
            }
            try? data.write(to: url)
        }
    }

    // MARK: Pictures

    /// Copy (⌘C), where no text field takes it: the view as a picture, to paste anywhere; in a
    /// gallery, the view as a poster.
    @objc func copy(_ sender: Any?) {
        makePicture { [weak self] image in
            guard let self, let image, let png = Picture.png(image) else {
                return
            }
            let item = NSPasteboardItem()
            item.setData(png, forType: .png)
            if let tiff = NSImage(cgImage: image, size: .zero).tiffRepresentation {
                item.setData(tiff, forType: .tiff)
            }
            NSPasteboard.general.clearContents()
            NSPasteboard.general.writeObjects([item])
            holdHint.notice("Picture copied")
        }
    }

    /// Save Picture… (⌘S): the view as a picture, saved where the person chooses; in a gallery, the
    /// view as a poster (as Export Poster as PNG).
    @objc func savePicture(_ sender: Any?) {
        if inGallery {
            exportPoster(sender)
            return
        }
        makePicture { [weak self] image in
            guard let self, let image else {
                return
            }
            let panel = NSSavePanel()
            panel.allowedContentTypes = [.png]
            let name = names.first.map { ($0 as NSString).deletingPathExtension } ?? "GeometryView"
            panel.nameFieldStringValue = "\(name).png"
            panel.beginSheetModal(for: self) { response in
                guard response == .OK, let url = panel.url, let data = Picture.png(image) else {
                    return
                }
                try? data.write(to: url)
            }
        }
    }

    /// The view as a picture to share: the model as drawn, without the view cube and scale bar, at
    /// the screen's resolution, cropped to what the sidebar leaves clear. In a gallery, the view as
    /// a poster. Calls `done` on the main thread, with nothing if nothing is open.
    private func makePicture(_ done: @escaping (CGImage?) -> Void) {
        if inGallery {
            let wasPoster = galleryController.gallery.poster
            if !wasPoster {
                setPoster(true)
            }
            galleryController.settleNow()  // what has arrived, on the poster
            let image = galleryController.view.posterImage()
            if !wasPoster {
                setPoster(false)
            }
            done(image)
            return
        }
        guard !names.isEmpty else {
            done(nil)
            return
        }
        // The engine writes it on its own thread, in the container's temporary folder; it appears
        // whole once it is written.
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("picture-\(UUID().uuidString).png")
        engine.writePicture(to: url.path)
        let clear = structure.isHidden && libraryCard.isHidden ? 0 : Self.edge + Self.cardWidth
        let scale = backingScaleFactor
        var tries = 0
        func look() {
            tries += 1
            guard let data = try? Data(contentsOf: url),
                let image = NSBitmapImageRep(data: data)?.cgImage
            else {
                if tries < 100 {
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { look() }
                } else {
                    done(nil)
                }
                return
            }
            try? FileManager.default.removeItem(at: url)
            let left = Int((clear * scale).rounded())
            let rest = CGRect(x: left, y: 0, width: image.width - left, height: image.height)
            if left > 0, left < image.width, let cropped = image.cropping(to: rest) {
                done(cropped)
            } else {
                done(image)
            }
        }
        look()
    }

    /// View as Plates (⌘1) … : the gallery's views, while it shows.
    @objc func chooseGalleryView(_ sender: NSMenuItem) {
        guard inGallery else {
            return
        }
        galleryController.setView(UInt32(sender.tag))
    }

    private func leaveGallery() {
        dismissCard()  // no card left open over the viewer
        if galleryController.gallery.poster {
            setPoster(false)
        }
        inGallery = false
        galleryController.view.isHidden = true
        engine.setCovered(false)
        toolBar.isHidden = false
        galleryToolbar.isHidden = true
        showDetail()
        libraryCard.showSearch(false)
        if names.isEmpty {
            showEmpty()
        }
        refreshMasthead()
        makeFirstResponder(viewport)
    }

    private func openFromGallery(_ url: URL) {
        open(url)
    }

    /// Whether any card, menu or sheet is open, for the chrome check.
    var hasOpenCard: Bool {
        [shortcuts, lookCard, sectionCard].contains { !$0.isHidden } || toolBar.viewsMenu.isOpen
            || toolBar.moreMenu.isOpen
    }

    /// Closes whatever card, menu or sheet is open: the shortcuts sheet, the views and More menus,
    /// the look and section cards. Returns whether any was.
    @discardableResult
    func dismissCard() -> Bool {
        var closed = false
        for card in [shortcuts, lookCard, sectionCard] as [NSView] where !card.isHidden {
            card.isHidden = true
            closed = true
        }
        for menu in [toolBar.viewsMenu, toolBar.moreMenu] where menu.isOpen {
            menu.close()
            closed = true
        }
        return closed
    }

    // MARK: Pointer and tools

    private func toolChanged(_ newTool: GeoTool) {
        tool = newTool
        holdHint.show(newTool)
        refreshCursor()
    }

    private func pointerMoved(_ point: NSPoint?) {
        pointer = point
        placeHoverChip()
    }

    private func refreshCursor() {
        switch tool {
        case GeoToolHide, GeoToolGhost: viewport.cursor = .crosshair
        default: viewport.cursor = hovered == nil ? .arrow : .pointingHand
        }
    }

    // The files closed: nothing of theirs is under the pointer.
    private func forgetHover() {
        hovered = nil
        showHover()
    }

    // A label naming what is under the pointer, beside it.
    private func showHover() {
        guard let hovered, structure.tree.has(document: hovered.document, node: hovered.node)
        else {
            hoverChip.isHidden = true
            refreshCursor()
            return
        }
        let row = TreeRow(document: hovered.document, node: hovered.node, depth: 0)
        var what = "face \(hovered.face + 1)"
        if toolBar.pick.selected == Int(GeoSelectTriangles.rawValue) {
            let number = engine.hoveredTriangle()?.number
            what = number.map { "triangle \(($0 + 1).formatted())" } ?? "triangle"
        }
        hoverChip.setContent([
            Chip.text(structure.tree.name(of: row), weight: .medium),
            Chip.text(what, color: Palette.muted),
        ])
        refreshCursor()
        placeHoverChip()
    }

    private func placeHoverChip() {
        guard hovered != nil, let pointer, let content = contentView else {
            hoverChip.isHidden = true
            return
        }
        hoverChip.isHidden = false
        hoverChip.layoutSubtreeIfNeeded()
        let size = hoverChip.fittingSize
        let x = min(pointer.x + 16, content.bounds.width - size.width - 8)
        let y = max(pointer.y - 14 - size.height, 8)
        hoverChip.frame = NSRect(origin: NSPoint(x: x, y: y), size: size)
    }

    // MARK: Engine events

    private func handle(_ event: EngineEvent) {
        // Events already on their way for files that were closed arrive after them.
        if names.isEmpty {
            switch event {
            case .loading, .progress, .modelReady, .sceneReady, .failed:
                return
            default:
                break
            }
        }
        programs.observe(event)
        switch event {
        case .loading(let document, _):
            progress[document] = 0
            refreshMasthead()
        case .progress(let document, let done, let total):
            // Progress comes from the import's thread and may arrive after the scene is ready,
            // which would leave the bar full: it counts only while the document is loading.
            guard progress[document] != nil else {
                break
            }
            progress[document] = total > 0 ? Double(done) / Double(total) : 0
            refreshMasthead()
        case .modelReady(let document):
            structure.modelReady(document: document)
            // Into Recent, while the app can still read it.
            if Int(document) < openURLs.count {
                library.remember(openURLs[Int(document)])
            }
            refreshMasthead()
            refreshSelection()
        case .sceneReady:
            progress = [:]
            refreshMasthead()
            showAsRequested()
            startAutomation()
        case .failed(_, let message):
            progress = [:]
            refreshMasthead()
            status.showFailure(message)
        case .selectionChanged(let document, let node):
            structure.reveal(document: document, node: node)
            refreshSelection()
        case .hoverChanged(let document, let node, let face):
            hovered = node.map { (document, $0, face) }
            showHover()
            structure.highlight(document: document, node: node)
            structure.annotations.highlight(layer: nil, item: nil)
        case .itemHovered(let layer, let item):
            hovered = nil
            showHover()
            structure.highlight(document: 0, node: nil)
            structure.annotations.highlight(layer: layer, item: item)
        case .drawingHovered:
            // An extension's drawing: no part, and nothing of the Annotations list.
            hovered = nil
            showHover()
            structure.highlight(document: 0, node: nil)
            structure.annotations.highlight(layer: nil, item: nil)
        case .looksChanged:
            structure.looksChanged()
        case .visibilityChanged(let hidden, let ghosted):
            structure.visibilityChanged(hidden: hidden, ghosted: ghosted)
        case .annotations(let report):
            layerReported(report)
        case .focusChanged(let focus):
            focused = focus.map { (layer: $0.layer, item: $0.item) }
            structure.focusChanged(focus)
            var said = "focus \(focus?.layer ?? "") \(focus?.item ?? "")"
            if let placement = focus?.placement, let placements = focus?.placements {
                said += " \(placement) of \(placements)"
            }
            Automation.report(said)
        case .annotationLayers(let list):
            // A layer's arrival shows its items, in place of the Library.
            if structure.layersChanged(list), showingLibrary {
                showLibrary(false)
            }
        case .detailChanged:
            showDetail()
        case .programsChanged:
            // The first program's commands and panels show, in place of the Library.
            if structure.programsChanged(engine.programs()), showingLibrary {
                showLibrary(false)
            }
            Automation.usePrograms(structure.programsView, in: self, viewport: viewport)
        case .trianglesChanged(let selected, _):
            // The hovered triangle shows in the chip; the card only when the selection changed.
            let last = selected > 0 ? engine.triangle(selected - 1) : nil
            if selected != shownTriangles.count || last != shownTriangles.last {
                refreshSelection()
            }
            showHover()
        case .answer, .cameraMoved, .picked, .programs, .programCommand, .drawing, .hookAsk,
            .pointer, .key:
            break  // for programs, above
        }
    }

    /// The focused item's card, in the selection card's place, which moves below it.
    private func showDetail() {
        let panel = inGallery ? nil : engine.detail()
        detail.show(panel)
        Automation.sayDetail(panel)
        Automation.copyFacts(detail, panel: panel)
        selectionAtTop?.isActive = panel == nil
        selectionBelowDetail?.isActive = panel != nil
    }

    private func refreshSelection() {
        let summary = engine.selection()
        // Triangle picking is offered while a mesh file is open; the engine leaves it when the
        // last one closes.
        toolBar.setMeshes(summary.meshes)
        if !summary.meshes, toolBar.pick.selected == Int(GeoSelectTriangles.rawValue) {
            toolBar.pick.selected = Int(GeoSelectFaces.rawValue)
        }
        let pickingTriangles = toolBar.pick.selected == Int(GeoSelectTriangles.rawValue)
        shownTriangles = pickingTriangles ? engine.selectedTriangles() : []
        selection.show(
            summary,
            tree: structure.tree,
            triangles: pickingTriangles ? shownTriangles : nil
        )
        toolBar.update(
            hasSelection: summary.occurrences > 0 || !shownTriangles.isEmpty,
            hasModel: !names.isEmpty,
            triangles: pickingTriangles
        )
    }

    private func refreshMasthead() {
        masthead.setNavigation(
            shown: navigation.steps.count > 1,
            back: navigation.canGoBack,
            forward: navigation.canGoForward
        )
        if inGallery {
            masthead.isHidden = false
            masthead.show(title: galleryController.title, subtitle: galleryController.subtitle)
            masthead.setProgress(nil)
            return
        }
        guard !names.isEmpty else {
            // Nothing shows: the arrows alone, if they lead anywhere.
            masthead.showArrowsOnly()
            return
        }
        let title = names.count == 1 ? names[0] : "\(names.count) files"
        var parts = 0
        var bodies = 0
        for document in structure.tree.documents {
            guard let model = document.model else {
                continue
            }
            // One pass, with nothing allocated: this runs on every progress report.
            var most: UInt32 = 0
            for node in model.nodes {
                if node.kind == GeoNodePart.rawValue {
                    parts += 1
                }
                most = max(most, node.occurrence_end)
            }
            bodies += Int(most)
        }
        var detail = names.count == 1 ? "" : names.joined(separator: ", ")
        if bodies > 0 {
            let count = { (n: Int, one: String, many: String) in
                "\(n.formatted()) \(n == 1 ? one : many)"
            }
            let counts = "\(count(parts, "part", "parts")) · \(count(bodies, "body", "bodies"))"
            detail = detail.isEmpty ? counts : "\(counts) · \(detail)"
        } else {
            detail = "Reading…"
        }
        masthead.show(title: title, subtitle: detail)
        let fractions = Array(progress.values)
        masthead.setProgress(
            fractions.isEmpty ? nil : fractions.reduce(0, +) / Double(fractions.count)
        )
    }

    // The tree card covers the left, the masthead the top, and the toolbar the bottom. Framing
    // keeps the model in the rest.
    private func updateInsets() {
        let left = structure.isHidden && libraryCard.isHidden ? 0 : Self.edge + Self.cardWidth
        engine.setViewInsets(
            left: left,
            top: Self.cardTop - 16,
            right: 0,
            bottom: Self.cardBottom - 16
        )
        // While an item is focused its card covers the right.
        engine.setDetail(width: DetailCard.contentWidth, right: Self.selectionWidth + Self.edge)
    }

    /// Nothing open: the invitation, with the Library beside it.
    private func showEmpty() {
        status.showInvitation()
        structure.isHidden = true
        showingLibrary = true
        libraryCard.isHidden = sidebarHidden
        updateInsets()
        toolBar.update(hasSelection: false, hasModel: false)
    }

    // MARK: Automation

    /// Changes only the chrome: shows and hides the sheet, the drop frame and the hold hint. The
    /// exercise checks that none of this draws a 3D frame.
    func exerciseChrome(step: Int) {
        shortcuts.isHidden = step % 2 == 1
        dropZone.isHidden = step % 3 != 1
        holdHint.show(step % 2 == 0 ? GeoToolGhost : GeoToolSelect)
        toolBar.update(hasSelection: step % 2 == 0, hasModel: true)
    }

    private func startAutomation() {
        if ChromeLayout.isRequested {
            // GEOMETRYVIEW_SNAPSHOT_FOCUS="layer item" focuses an item first, as for a snapshot, so
            // its detail card is reported once the view has framed it.
            let focusing = ProcessInfo.processInfo.environment["GEOMETRYVIEW_SNAPSHOT_FOCUS"].map {
                $0.split(separator: " ").map(String.init)
            }
            if let focusing, focusing.count == 2 {
                engine.focus(layer: focusing[0], item: focusing[1])
                ChromeLayout.write(self, after: 2.5)
            } else {
                ChromeLayout.write(self)
            }
        }
        if ChromeSnapshot.isRequested {
            // With GEOMETRYVIEW_SNAPSHOT_SELECT set, the first part is selected, to show its card.
            let environment = ProcessInfo.processInfo.environment
            if environment["GEOMETRYVIEW_SNAPSHOT_SELECT"] != nil {
                engine.selectNode(document: 0, node: 1, extend: false)
            }
            // GEOMETRYVIEW_SNAPSHOT_ISOLATE isolates the first part, and waits for the view to
            // frame it.
            let isolating = environment["GEOMETRYVIEW_SNAPSHOT_ISOLATE"] != nil
            // GEOMETRYVIEW_SNAPSHOT_FOCUS="layer item" focuses an item of a layer shown, as glass
            // with GEOMETRYVIEW_SNAPSHOT_GLASS set, its card folded with
            // GEOMETRYVIEW_SNAPSHOT_FOLDED set, and waits for the view to frame it.
            let focusing = environment["GEOMETRYVIEW_SNAPSHOT_FOCUS"].map {
                $0.split(separator: " ").map(String.init)
            }
            if environment["GEOMETRYVIEW_SNAPSHOT_FOLDED"] != nil {
                detailFolded = true
                engine.setDetailFolded(true)
            }
            if let focusing, focusing.count == 2 {
                if environment["GEOMETRYVIEW_SNAPSHOT_GLASS"] != nil {
                    engine.setFocusContext(GeoFocusGlass)
                }
                engine.focus(layer: focusing[0], item: focusing[1])
            }
            // Isolating and focusing frame the view, and a folder is listed off the main thread:
            // each takes a moment.
            let listing = environment["GEOMETRYVIEW_SNAPSHOT_LIBRARY"] != nil
            let settling = isolating || focusing != nil || listing
            if isolating {
                engine.selectNode(document: 0, node: 1, extend: false)
                engine.perform(GeoActionIsolate)
            }
            // With GEOMETRYVIEW_SNAPSHOT_HOLD set, the hide tool's hint shows, as while H is held.
            if environment["GEOMETRYVIEW_SNAPSHOT_HOLD"] != nil {
                toolChanged(GeoToolHide)
            }
            // GEOMETRYVIEW_SNAPSHOT_STYLE picks a style by number, and GEOMETRYVIEW_SNAPSHOT_LOOK
            // opens the look card.
            if let style = environment["GEOMETRYVIEW_SNAPSHOT_STYLE"].flatMap(Int.init)
                .flatMap(Look.Style.init(rawValue:))
            {
                var next = look
                next.choose(style)
                apply(next)
            }
            if environment["GEOMETRYVIEW_SNAPSHOT_LOOK"] != nil {
                lookCard.isHidden = false
            }
            // GEOMETRYVIEW_SNAPSHOT_LIBRARY connects a folder holding a copy of the open file, in a
            // sub-folder, and shows the Library with both open: the app's sandbox reads its own
            // temporary folder, as it would one the person chose.
            if environment["GEOMETRYVIEW_SNAPSHOT_LIBRARY"] != nil, let source = openURLs.first {
                let folder = FileManager.default.temporaryDirectory.appendingPathComponent(
                    "library-test"
                )
                let inner = folder.appendingPathComponent("sub")
                try? FileManager.default.removeItem(at: folder)
                try? FileManager.default.createDirectory(
                    at: inner,
                    withIntermediateDirectories: true
                )
                try? FileManager.default.copyItem(
                    at: source,
                    to: inner.appendingPathComponent(source.lastPathComponent)
                )
                try? Data().write(to: folder.appendingPathComponent("notes.txt"))
                let root = library.connect(folder)
                libraryCard.expand(root)
                showLibrary(true)
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { [self] in
                    if let sub = root.children.first(where: { $0.isDirectory }) {
                        libraryCard.expand(sub)
                    }
                }
            }
            // GEOMETRYVIEW_SNAPSHOT_MORE opens the toolbar's More menu, if anything has folded.
            if environment["GEOMETRYVIEW_SNAPSHOT_MORE"] != nil {
                toolBar.toggleMore()
            }
            // GEOMETRYVIEW_SNAPSHOT_VIEWS opens the standard views' menu.
            if environment["GEOMETRYVIEW_SNAPSHOT_VIEWS"] != nil {
                toolBar.showViewsMenu()
            }
            // GEOMETRYVIEW_SNAPSHOT_SEE_THROUGH fades the shell, as T does.
            if environment["GEOMETRYVIEW_SNAPSHOT_SEE_THROUGH"] != nil {
                engine.perform(GeoActionToggleSeeThrough)
            }
            // GEOMETRYVIEW_SNAPSHOT_SECTION cuts across X, as S does, with the card open.
            if environment["GEOMETRYVIEW_SNAPSHOT_SECTION"] != nil {
                toggleSection(nil)
            }
            // GEOMETRYVIEW_SNAPSHOT_GHOSTS ghosts the selection, drawn as shell, lines or both (1
            // to 3), and then clears it.
            if let ghosts = environment["GEOMETRYVIEW_SNAPSHOT_GHOSTS"].flatMap(Int.init)
                .flatMap(Look.Ghosts.init(rawValue:))
            {
                var next = look
                next.ghosts = ghosts
                apply(next)
                engine.perform(GeoActionGhostSelection)
                engine.perform(GeoActionClearSelection)
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + (settling ? 1.5 : 0.5)) { [self] in
                ChromeSnapshot.capture(self, engine: engine)
                // GEOMETRYVIEW_SNAPSHOT_PICTURE also writes the picture Copy and Save Picture
                // would make, as picture.png beside it.
                if environment["GEOMETRYVIEW_SNAPSHOT_PICTURE"] != nil {
                    makePicture { image in
                        let output = FileManager.default.temporaryDirectory
                            .appendingPathComponent("picture.png")
                        guard let image,
                            let png = NSBitmapImageRep(cgImage: image)
                                .representation(using: .png, properties: [:])
                        else {
                            return
                        }
                        try? png.write(to: output)
                        print("picture: \(output.path), \(image.width) x \(image.height)")
                    }
                }
                DispatchQueue.main.asyncAfter(deadline: .now() + 2.5) {
                    NSApp.terminate(nil)
                }
            }
        }
        if ChromeCheck.isRequested, chromeCheck == nil {
            let check = ChromeCheck(window: self, engine: engine)
            chromeCheck = check
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { [self] in
                check.start(lookCard: lookCard)
            }
        }
        if Exercise.isRequested, exercise == nil {
            let run = Exercise(engine: engine, size: contentView?.bounds.size ?? .zero)
            exercise = run
            run.start(window: self)
        }
    }
}

// What programs that drive the window see of it (Programs.swift).
extension MainWindow: ProgramsHost {
    var openFiles: [URL] { openURLs }

    var lookForPrograms: (style: String, colour: String, dark: Bool, extensionKey: String) {
        let custom = lookExtensionStyle
        return (
            (custom?.name ?? look.style.title).lowercased(), look.colour.title.lowercased(),
            custom?.onDark ?? look.style.onDark, custom?.key ?? ""
        )
    }

    var hasFocus: Bool { focused != nil }

    func showFocusContext(_ context: GeoFocusContext) {
        engine.setFocusContext(context)
        structure.contextFooter.show(context)  // shown, not remembered
    }

    func showPrograms(_ list: [ConnectedProgram], disconnect: @escaping (Int) -> Void) {
        masthead.setPrograms(list, onDisconnect: disconnect)
        refreshMasthead()
        Automation.report("programs listed: \(list.map(\.name).joined(separator: ", "))")
        Automation.pressDisconnect(of: list, in: self, at: masthead.disconnectPoint)
    }

    func programButtons(_ buttons: [Toolbar.ProgramButton]) {
        toolBar.setPrograms(buttons)
        Automation.pressProgramButton(buttons, in: self, toolbar: toolBar)
    }

    func showHtml(_ shown: HtmlPanels.Shown) {
        htmlPanels.show(shown)
    }

    func hideHtml(owner: String, id: String?) {
        htmlPanels.hide(owner: owner, id: id)
    }

    func postHtml(owner: String, id: String, json: String) {
        htmlPanels.post(owner: owner, id: id, json: json)
    }

    func clearHtml() {
        htmlPanels.clear()
    }

    func proposeExtension(id: String, catalogue: String?) async throws -> [String: Any] {
        NSApp.activate()
        makeKeyAndOrderFront(nil)
        Automation.useProposal(extensionsSheet)
        let answer = try await extensionsSheet.propose(id: id, catalogue: catalogue)
        if answer["installed"] as? Bool == true, let name = answer["name"] as? String,
            let version = answer["version"] as? String
        {
            notice("\(name) \(version) is installed.")
        }
        return answer
    }

    func proposeStart(name: String, command: String) async throws -> [String: Any] {
        NSApp.activate()
        makeKeyAndOrderFront(nil)
        return try await extensionsSheet.proposeStart(name: name, command: command)
    }

    func hooksSet(_ points: [String], camera: [String: Any]) {
        Automation.useHooks(points, camera: camera, in: self, viewport: viewport)
    }

    func keysHeard(_ heard: Bool) {
        viewport.keysHeard = heard
    }

    func programKeys(_ list: [ProgramKeys]) {
        viewport.programKeys = Set(list.flatMap { $0.commands.map(\.key) })
        shortcuts.setPrograms(list)
        Automation.report(
            "programs' keys: "
                + list.map { "\($0.name) \($0.commands.map(\.key).joined(separator: " "))" }
                .joined(separator: ", ")
        )
    }
}

/// The window's content view: tells the window when its width changes, which is when the toolbar
/// folds or unfolds, and only then.
@MainActor
final class ChromeRoot: NSView {
    var onWidthChange: ((CGFloat) -> Void)?
    private var width: CGFloat = -1

    override func layout() {
        super.layout()
        if bounds.width != width {
            width = bounds.width
            onWidthChange?(width)
        }
    }
}
