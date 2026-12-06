import AppKit
import GeometryViewEngine
import ImageIO

/// A connected folder's gallery: its scan, the library service drawing what is in view first, and
/// the view painting the layout as facts and pictures arrive.
@MainActor
final class GalleryController {
    let gallery = GalleryHandle()
    let view: GalleryView
    private let library = LibraryHandle()
    private(set) var root: URL?
    /// A scan of the root is under way.
    private(set) var scanning = false
    /// The scan listing the root for the first time, folder in view first, as it finds it.
    private var run: ScanRun?
    /// When the folder shown was asked for, while it is being listed, for the checks.
    private var askedAt: Date?
    /// Seconds from asking for a folder to its first files, and to it listed whole, for the
    /// checks.
    private(set) var firstFilesAfter: Double?
    private(set) var listedAfter: Double?

    /// What is known by path relative to the root, kept across a new scan of the same folder.
    private var facts: [String: LibraryFacts] = [:]
    private var pictures: [String: (png: String, picture: GeoGalleryPicture, style: UInt32)] = [:]
    private var failures: [String: String] = [:]
    private var entries: [String: ScanEntry] = [:]
    /// Pictures decoded, by path, so a new listing keeps them without decoding them again.
    private var decoded: [String: CGImage] = [:]
    /// Watches the root, so a file changed on disk re-inks.
    private lazy var watcher = DirectoryWatcher { [weak self] _ in self?.rootChanged() }
    private var rescanScheduled = false
    private var reloadScheduled = false
    private var wantScheduled = false
    private var picturesPending = 0
    /// Peek's turntable: the file it is for, and its frames as they are decoded, with their notes.
    private var detailPaths: [String] = []
    private var turnFile: UInt32?
    private var turnPath = ""
    private var turnImages: [CGImage?] = []
    private var turnPictures: [GeoGalleryPicture?] = []
    static let turnFrames = 24
    static let turnPixels = 1024
    private var styleRaw: UInt32 = 0

    /// Asked to open a file in the viewer.
    var onOpen: ((URL) -> Void)?
    /// Asked to close the gallery: Esc at its top folder.
    var onLeave: (() -> Void)?
    /// The folder in view changed, for the masthead.
    var onFolderChanged: (() -> Void)?
    /// Went into or up a folder by a click or key: the folder left, and what it showed.
    var onEnteredFolder: ((_ left: String, _ shown: Navigation.Shown) -> Void)?
    /// The view in use or its controls changed, for the toolbar and the View menu.
    var onChanged: (() -> Void)?
    /// The search or what it found changed, for the search field.
    var onSearchChanged: (() -> Void)?

    /// Sheet's controls, kept from one launch to the next.
    private(set) var sheet = SheetOptions.load()
    /// Ladders' scale: one shared by every strip, kept from one launch to the next.
    private(set) var laddersShared = UserDefaults.standard.bool(forKey: "gallery.ladders.shared")

    init(views: UInt32 = (1 << GeoViewPlates.rawValue) | (1 << GeoViewSheet.rawValue)) {
        view = GalleryView(gallery: gallery)
        gallery.views = views
        // What arrives waits for a settle, so a folder being read moves in steps (settleSoon).
        gallery.setBatching(true)
        gallery.setSheet(scale: sheet.scale, cell: sheet.cell, sort: sheet.sort)
        gallery.setLadders(shared: laddersShared)
        view.onAction = { [weak self] action in self?.act(action) }
        view.onViewChanged = { [weak self] in self?.scheduleWant() }
        view.onSearchChanged = { [weak self] in self?.onSearchChanged?() }
        view.onAtlasMoved = { [weak self] in self?.onChanged?() }
        library?.onEvent = { [weak self] event in self?.receive(event) }
    }

    /// Shows a view, if enabled: parts in both fly to their places.
    @discardableResult
    func setView(_ view: UInt32) -> Bool {
        guard self.view.setView(view) else {
            return false
        }
        onChanged?()
        scheduleWant()
        return true
    }

    /// Changes Sheet's scale, picture size or order.
    func setSheet(_ options: SheetOptions) {
        sheet = options
        sheet.save()
        gallery.setSheet(scale: sheet.scale, cell: sheet.cell, sort: sheet.sort)
        view.reload()
        onChanged?()
        scheduleWant()
    }

    /// Atlas: goes to a level, or a step in (1) or out (−1).
    func atlas(level: Int? = nil, step: Int = 0) {
        gallery.atlasLevel(level ?? max(0, min(2, gallery.atlasLevel + step)))
        view.repaint()
        view.reload()
        onChanged?()
        scheduleWant()
    }

    /// The view as a PDF: the poster on one page, or in Catalogue the whole book, a spread a page,
    /// each drawn once its pictures have come (20 s at most a spread). `progress` is told each
    /// page as it is begun, and how many there are.
    func posterPDF(progress: ((_ page: Int, _ pages: Int) -> Void)? = nil) async -> Data? {
        let data = NSMutableData()
        guard let consumer = CGDataConsumer(data: data as CFMutableData),
            let context = CGContext(consumer: consumer, mediaBox: nil, nil)
        else {
            return nil
        }
        if gallery.view == GeoViewCatalogue.rawValue {
            let open = gallery.catalogue.spread
            let spreads = gallery.catalogue.spreads
            for spread in 0..<spreads {
                progress?(spread + 1, spreads)
                catalogue(spread: spread)
                let start = Date()
                while waitingInView > 0, Date().timeIntervalSince(start) < 20 {
                    try? await Task.sleep(for: .milliseconds(150))
                }
                settleNow()
                view.posterPage(into: context)
            }
            catalogue(spread: open)
        } else {
            progress?(1, 1)
            settleNow()
            view.posterPage(into: context)
        }
        context.closePDF()
        return data as Data
    }

    /// Catalogue: turns a spread (`step`), goes to one (`spread`), or to the index (neither).
    func catalogue(step: Int? = nil, spread: Int? = nil) {
        if let step {
            gallery.setCatalogueSpread(gallery.catalogue.spread + step)
        } else if let spread {
            gallery.setCatalogueSpread(spread)
        } else {
            gallery.catalogueIndex()
        }
        view.repaint()
        view.reload()
        onChanged?()
        scheduleWant()
    }

    /// Ladders' scale: each strip its own, or one shared.
    func setLadders(shared: Bool) {
        laddersShared = shared
        UserDefaults.standard.set(shared, forKey: "gallery.ladders.shared")
        gallery.setLadders(shared: shared)
        view.reload()
        onChanged?()
        scheduleWant()
    }

    /// Searches the folder in view; empty clears it.
    func search(_ query: String) {
        view.search(query)
    }

    /// Shows the view as a poster, dated today, or as the gallery again.
    func setPoster(_ poster: Bool) {
        let format = DateFormatter()
        format.locale = Locale(identifier: "en_US_POSIX")
        format.dateFormat = "d MMMM yyyy"
        let date = format.string(from: Date())
        gallery.setPoster(poster, date: date)
        view.scrollToTop()
        view.reload()
        scheduleWant()
    }

    var title: String { gallery.title }
    var subtitle: String { gallery.subtitle }

    /// Shows `folder` inside the connected folder `root`: at once from the last listing kept, then
    /// as a fresh scan finds it.
    func show(root: URL, folder: URL) {
        let relative = Self.relative(folder, to: root) ?? ""
        if root != self.root {
            self.root = root
            facts.removeAll()
            pictures.removeAll()
            failures.removeAll()
            decoded.removeAll()
            view.clearImages()
            // What the library told of the last root's files is forgotten here, so it tells it
            // again, from its caches, for the files wanted next.
            library?.reset()
            detailPaths = []
            watcher.watch([root.path])
            run?.stop()
            run = nil
            firstFilesAfter = nil
            listedAfter = nil
            if let kept = library?.keptListing(root) {
                load(kept)
                scanning = true
                Task { [weak self] in
                    let entries = await self?.library?.scan(root)
                    // Another root shown meanwhile: its own scan tells it.
                    guard self?.root == root else {
                        return
                    }
                    self?.scanning = false
                    if let entries {
                        self?.rescanned(entries)
                    }
                    self?.scheduleReload()
                }
            } else {
                // Nothing kept: the folder asked for shows at once, by name, "Reading…", and
                // fills in as it is listed, first, before the rest of the root.
                load([])
                gallery.setListing(true)
                gallery.setFolder(relative)
                list(root, first: relative)
            }
        }
        gallery.setFolder(relative)
        view.scrollToTop()
        view.reload()
        onFolderChanged?()
        onChanged?()
        onSearchChanged?()
        scheduleWant()
    }

    /// Stops listing the root, as it is disconnected: shown again, it is listed afresh.
    func stopListing() {
        guard let run else {
            return
        }
        run.stop()
        self.run = nil
        scanning = false
        root = nil
    }

    /// Lists a root not seen before, `first` first, adding what is found as it is.
    private func list(_ root: URL, first: String) {
        guard let library else {
            return
        }
        scanning = true
        askedAt = Date()
        run = library.scan(
            root,
            first: first,
            found: { [weak self] batch in
                guard let self, self.root == root else {
                    return
                }
                self.found(batch)
            },
            listed: { [weak self] folder in
                guard let self, self.root == root else {
                    return
                }
                // The folder in view listed whole: what waited for it arrives together.
                if folder == self.gallery.folder {
                    if let askedAt = self.askedAt, self.listedAfter == nil {
                        self.listedAfter = Date().timeIntervalSince(askedAt)
                    }
                    self.settleSoon()
                }
            },
            done: { [weak self] outcome in
                guard let self, self.root == root else {
                    return
                }
                self.run = nil
                self.scanning = false
                if let failure = outcome.failure {
                    self.gallery.setListingFailure(Self.explained(failure))
                }
                self.gallery.setUnreadable(outcome.unreadable, problem: outcome.problem)
                self.gallery.setListing(false)
                if self.listedAfter == nil, let askedAt = self.askedAt {
                    self.listedAfter = Date().timeIntervalSince(askedAt)
                }
                self.view.reload()
                self.onFolderChanged?()
                self.onChanged?()
                self.scheduleWant()
                self.scheduleReload()
            }
        )
    }

    /// What a scan found, added as it comes.
    private func found(_ batch: [ScanEntry]) {
        for entry in batch where !entry.pending {
            entries[entry.path] = entry
        }
        let shown = gallery.folder
        guard gallery.addEntries(batch) else {
            return
        }
        let inShown = { (entry: ScanEntry) in
            !entry.folder && (shown.isEmpty || entry.path.hasPrefix(shown + "/"))
        }
        if firstFilesAfter == nil, let askedAt, batch.contains(where: inShown) {
            firstFilesAfter = Date().timeIntervalSince(askedAt)
        }
        view.reload()
        if gallery.folder != shown {
            view.scrollToTop()
        }
        onFolderChanged?()
        onChanged?()
        scheduleWant()
    }

    /// A scan's failure, with what to do about it where there is something.
    static func explained(_ failure: String) -> String {
        if failure.contains("Operation not permitted") || failure.contains("Permission denied") {
            return failure
                + " Connect the folder again, or allow GeometryView in System Settings ›"
                + " Privacy & Security › Files & Folders."
        }
        return failure
    }

    /// Shows a folder of the root in view as Back and Forward go to it: into or out of it, with
    /// the motion, when it is beside. Returns false if the root has no such folder now.
    func goTo(folder path: String) -> Bool {
        guard gallery.goTo(folder: path) else {
            return false
        }
        view.scrollToTop()
        view.reload()
        onFolderChanged?()
        onChanged?()
        onSearchChanged?()
        scheduleWant()
        return true
    }

    func setStyle(_ style: GeoStyle) {
        styleRaw = style.rawValue
        // Details in the old style go, and are asked for again in the new.
        view.keepDetails([])
        detailPaths = []
        library?.setPicture(
            style: style,
            colorMode: GeoColorParts,
            pixels: gallery.picturePixels,
            lineScale: min(1, max(0.5, Float(gallery.picturePixels) / 2 / 320))
        )
        view.setStyle(style)
        onChanged?()
        scheduleWant()
    }

    func stats() -> GeoLibraryStats? {
        library?.stats()
    }

    /// The folders right inside the folder in view, by path relative to the root.
    func subfolders() -> [String] {
        let folder = gallery.folder
        return entries.values.filter { entry in
            guard entry.folder else {
                return false
            }
            let parent = (entry.path as NSString).deletingLastPathComponent
            return parent == folder
                && (entries.values.contains { !$0.folder && $0.path.hasPrefix(entry.path + "/") })
        }.map(\.path).sorted()
    }

    /// Pictures still to arrive for files in view, for the checks.
    /// Files whose facts the library has told, for the checks.
    var factsKnown: Int { facts.count }

    /// The picture last told for the file at `path`, for the checks: where its part is in it.
    func pictureNote(at path: String) -> GeoGalleryPicture? {
        pictures[path]?.picture
    }

    var waitingInView: Int {
        gallery.wanted().filter { want in
            let path = gallery.path(of: want.file)
            return want.band <= 2 && pictures[path]?.style != styleRaw && failures[path] == nil
        }.count
    }

    // MARK: Scans

    private func load(_ list: [ScanEntry]) {
        let folder = gallery.folder
        entries = Dictionary(list.map { ($0.path, $0) }, uniquingKeysWith: { a, _ in a })
        gallery.setEntries(title: root?.lastPathComponent ?? "", entries: list)
        gallery.setFolder(folder)
        // What was known of each file is known still, its picture without decoding it again.
        view.clearImages()
        for (path, f) in facts {
            if let file = gallery.file(at: path) {
                gallery.setFacts(file, f)
            }
        }
        for (path, p) in pictures {
            guard let file = gallery.file(at: path) else {
                continue
            }
            // A fresh tree has no old picture to keep whole: every note is laid out at once.
            gallery.setPicture(file, p.picture)
            if let image = decoded[path] {
                view.setImage(image, for: file)
            } else {
                loadImage(p.png, for: path)
            }
        }
        for (path, message) in failures {
            if let file = gallery.file(at: path) {
                gallery.setFailure(file, message)
            }
        }
        // What was known is no arrival: laid out at once.
        gallery.settle()
    }

    private func rescanned(_ list: [ScanEntry]) {
        // Unchanged, the layout stands.
        if list.count == entries.count,
            list.allSatisfy({ entries[$0.path]?.modified == $0.modified })
        {
            return
        }
        // Files drawn before whose time changed: each re-inks alone, marked until seen.
        let changed = list.filter { entry in
            !entry.folder && pictures[entry.path] != nil
                && entries[entry.path].map { $0.modified != entry.modified } == true
        }.map(\.path)
        load(list)
        for path in changed {
            if let file = gallery.file(at: path) {
                gallery.setChanged(file, true)
            }
        }
        view.reload()
        onFolderChanged?()
        scheduleWant()
    }

    /// Something under the root changed on disk: scans it again, once the burst is over.
    private func rootChanged() {
        guard !rescanScheduled, let root else {
            return
        }
        rescanScheduled = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) { [weak self] in
            self?.rescanScheduled = false
            guard let self, self.root == root, !scanning else {
                return
            }
            scanning = true
            Task { [weak self] in
                let entries = await self?.library?.scan(root)
                self?.scanning = false
                if let entries, self?.root == root {
                    self?.rescanned(entries)
                }
            }
        }
    }

    // MARK: The library

    private func scheduleWant() {
        guard !wantScheduled else {
            return
        }
        wantScheduled = true
        DispatchQueue.main.async { [weak self] in
            self?.wantScheduled = false
            self?.sendWants()
        }
    }

    private func sendWants() {
        guard let root, let library else {
            return
        }
        // Joined as text: URL.appendingPathComponent asks the file system whether each path is a
        // folder, and with every file of a large folder wanted that held the main thread for
        // seconds before the first part showed.
        let rootPath = root.path
        let wants = gallery.wanted().map { want -> LibraryHandle.Want in
            let path = gallery.path(of: want.file)
            let entry = entries[path]
            return LibraryHandle.Want(
                path: rootPath + "/" + path,
                band: GeoLibraryBand(rawValue: want.band),
                order: want.order,
                bytes: entry?.bytes ?? 0,
                modified: entry?.modified ?? 0,
                folderColor: want.folder_color
            )
        }
        library.want(wants)
        updateTurn()
        updateDetails()
    }

    /// Asks for the detail pictures of what is drawn large, if that changed, and lets the others
    /// go.
    private func updateDetails() {
        guard let root, let library else {
            return
        }
        let files = gallery.details()
        let paths = files.map { root.path + "/" + gallery.path(of: $0) }
        guard paths != detailPaths else {
            return
        }
        detailPaths = paths
        view.keepDetails(Set(files))
        library.detail(paths: paths)
    }

    private func receive(_ event: LibraryEvent) {
        guard let root else {
            return
        }
        let relative: (String) -> String? = { path in
            Self.relative(URL(fileURLWithPath: path), to: root)
        }
        switch event {
        case .facts(let path, let f):
            guard let rel = relative(path), let file = gallery.file(at: rel) else {
                return
            }
            facts[rel] = f
            gallery.setFacts(file, f)
            settleSoon()
        case .picture(let path, let png, let picture):
            guard let rel = relative(path), let file = gallery.file(at: rel) else {
                return
            }
            // A file's first picture is laid out at once, from its note, so the layout is final
            // before its pixels are decoded and they only fill in. One that replaces a picture
            // shown (another style, a changed file) is laid out once decoded, so the old one stays
            // whole until the new one shows.
            if pictures[rel] == nil {
                gallery.setPicture(file, picture)
                settleSoon()
            }
            pictures[rel] = (png, picture, styleRaw)
            loadImage(png, for: rel)
        case .failed(let path, let message):
            guard let rel = relative(path), let file = gallery.file(at: rel) else {
                return
            }
            failures[rel] = message
            gallery.setFailure(file, message)
            settleSoon()
        case .progress(let path, let done, let total):
            guard total > 0, let rel = relative(path), let file = gallery.file(at: rel) else {
                return
            }
            gallery.setReading(file, Float(done) / Float(total))
        case .detail(let path, let png, _):
            guard let rel = relative(path), gallery.file(at: rel) != nil else {
                return
            }
            Task.detached(priority: .userInitiated) {
                let image = CGImageSourceCreateWithURL(URL(fileURLWithPath: png) as CFURL, nil)
                    .flatMap {
                        CGImageSourceCreateImageAtIndex(
                            $0,
                            0,
                            [kCGImageSourceShouldCacheImmediately: true] as CFDictionary
                        )
                    }
                let sendable = UncheckedImage(image: image)
                await MainActor.run { [weak self] in
                    // Still drawn large, in this folder: shown.
                    guard let self, detailPaths.contains(path),
                        let file = gallery.file(at: rel), let image = sendable.image
                    else {
                        return
                    }
                    view.setDetailImage(image, for: file)
                }
            }
            return
        case .turnFrame(let path, let frame, let frames, let png, let picture):
            receiveTurnFrame(path: path, frame: frame, frames: frames, png: png, picture: picture)
            return
        }
        scheduleReload()
    }

    // MARK: Peek's turntable

    /// Asks for the turntable of the file in Peek, if it changed, and puts the last one away.
    private func updateTurn() {
        let peeking = gallery.peeking
        guard peeking != turnFile else {
            return
        }
        turnFile = peeking
        turnImages = []
        turnPictures = []
        view.setTurntable(nil)
        guard let library, let root, let file = peeking else {
            turnPath = ""
            library?.turn(path: nil, frames: 0, pixels: 0)
            return
        }
        turnPath = root.path + "/" + gallery.path(of: file)
        turnImages = Array(repeating: nil, count: Self.turnFrames)
        turnPictures = Array(repeating: nil, count: Self.turnFrames)
        library.turn(path: turnPath, frames: Self.turnFrames, pixels: Self.turnPixels)
    }

    /// A frame of the turntable: decoded off the main thread; once all have come, Peek can turn.
    private func receiveTurnFrame(
        path: String,
        frame: Int,
        frames: Int,
        png: String,
        picture: GeoGalleryPicture
    ) {
        guard path == turnPath, frames == turnImages.count, frame < frames else {
            return  // an earlier Peek's
        }
        Task.detached(priority: .userInitiated) {
            let image = CGImageSourceCreateWithURL(URL(fileURLWithPath: png) as CFURL, nil).flatMap
            {
                CGImageSourceCreateImageAtIndex(
                    $0,
                    0,
                    [kCGImageSourceShouldCacheImmediately: true] as CFDictionary
                )
            }
            let sendable = UncheckedImage(image: image)
            await MainActor.run { [weak self] in
                guard let self, path == turnPath, frame < turnImages.count,
                    let image = sendable.image, let file = turnFile
                else {
                    return
                }
                turnImages[frame] = image
                turnPictures[frame] = picture
                guard !turnImages.contains(where: { $0 == nil }) else {
                    return
                }
                // Every frame fitted alike: by the box holding all their ink.
                var union = CGRect.null
                for p in turnPictures.compactMap({ $0 }) {
                    union = union.union(
                        CGRect(
                            x: CGFloat(p.ink.0),
                            y: CGFloat(p.ink.1),
                            width: CGFloat(p.ink.2),
                            height: CGFloat(p.ink.3)
                        )
                    )
                }
                view.setTurntable(
                    GalleryView.Turntable(
                        file: file,
                        frames: turnImages.compactMap { $0 },
                        ink: union
                    )
                )
                gallery.setPeekTurnable(true)
                view.reload()
            }
        }
    }

    /// Decodes a picture off the main thread, then paints it on the file at `path`, wherever the
    /// listing then has it.
    private func loadImage(_ png: String, for path: String) {
        picturesPending += 1
        Task.detached(priority: .userInitiated) {
            let url = URL(fileURLWithPath: png) as CFURL
            let image = CGImageSourceCreateWithURL(url, nil).flatMap {
                CGImageSourceCreateImageAtIndex(
                    $0,
                    0,
                    [kCGImageSourceShouldCacheImmediately: true] as CFDictionary
                )
            }
            let sendable = UncheckedImage(image: image)
            await MainActor.run { [weak self] in
                guard let self else {
                    return
                }
                picturesPending -= 1
                // Only the picture still wanted for the path: a newer one may have come meanwhile.
                guard let wanted = pictures[path], wanted.png == png,
                    let file = gallery.file(at: path)
                else {
                    return
                }
                decoded[path] = sendable.image
                gallery.setPicture(file, wanted.picture)
                view.setImage(sendable.image, for: file)
                scheduleReload(repaint: true)
            }
        }
    }

    private var repaintScheduled = false

    /// Facts and pictures arrive in bursts: one layout for each burst.
    private var settleScheduled = false
    private var lastSettle: Date?

    /// Lays out what has arrived a moment after a burst begins, and at most every 0.75 s while
    /// it goes on: a folder being read moves in steps, and a warm one, told everything at once,
    /// in one.
    private func settleSoon() {
        guard !settleScheduled else {
            return
        }
        settleScheduled = true
        let since = lastSettle.map { Date().timeIntervalSince($0) } ?? .infinity
        DispatchQueue.main.asyncAfter(deadline: .now() + max(0.1, 0.75 - since)) { [weak self] in
            self?.settleNow()
        }
    }

    /// Lays out at once whatever waits, for the checks and for a poster: true if anything did.
    @discardableResult
    func settleNow() -> Bool {
        settleScheduled = false
        lastSettle = Date()
        guard gallery.settle() else {
            return false
        }
        view.reload()
        onSearchChanged?()
        scheduleWant()
        return true
    }

    private func scheduleReload(repaint: Bool = false) {
        repaintScheduled = repaintScheduled || repaint
        guard !reloadScheduled else {
            return
        }
        reloadScheduled = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [weak self] in
            guard let self else {
                return
            }
            reloadScheduled = false
            if repaintScheduled {
                repaintScheduled = false
                view.repaint()
            }
            view.reload()
            // What a search finds grows as names inside files arrive.
            onSearchChanged?()
        }
    }

    // MARK: Actions

    private func act(_ action: GeoGalleryAction) {
        switch action.kind {
        case GeoActionEnterFolder.rawValue:
            // A folder shows the view it last showed.
            if let departure = view.departure {
                onEnteredFolder?(departure.folder, departure.shown)
            }
            onFolderChanged?()
            onChanged?()
            onSearchChanged?()
            scheduleWant()
        case GeoActionOpenFile.rawValue:
            if let root {
                onOpen?(root.appendingPathComponent(gallery.path(of: action.target)))
            }
        case GeoActionLeave.rawValue:
            onLeave?()
        default:
            break
        }
        updateTurn()  // Peek opened, closed or moved: its turntable follows
    }

    static func relative(_ url: URL, to root: URL) -> String? {
        let base = root.standardizedFileURL.path
        let path = url.standardizedFileURL.path
        if path == base {
            return ""
        }
        guard path.hasPrefix(base + "/") else {
            return nil
        }
        return String(path.dropFirst(base.count + 1))
    }
}

/// Sheet's controls: its scale (GeoGalleryScale), cell size in points and order (GeoGallerySort).
struct SheetOptions: Equatable {
    var scale = GeoScaleFolder.rawValue
    var cell: CGFloat = 128
    var sort = GeoSortName.rawValue

    private static let key = "gallery.sheet"

    static func load() -> SheetOptions {
        var options = SheetOptions()
        if let kept = UserDefaults.standard.dictionary(forKey: key) {
            options.scale = (kept["scale"] as? NSNumber)?.uint32Value ?? options.scale
            options.cell = CGFloat((kept["cell"] as? NSNumber)?.doubleValue ?? Double(options.cell))
            options.sort = (kept["sort"] as? NSNumber)?.uint32Value ?? options.sort
        }
        return options
    }

    func save() {
        UserDefaults.standard.set(
            [
                "scale": NSNumber(value: scale), "cell": NSNumber(value: Double(cell)),
                "sort": NSNumber(value: sort),
            ],
            forKey: Self.key
        )
    }
}

private struct UncheckedImage: @unchecked Sendable {
    let image: CGImage?
}
