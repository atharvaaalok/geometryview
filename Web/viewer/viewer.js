// The universal viewer's page: the engine on a full-window canvas, and the chrome around it, laid
// out as the Mac app lays out its window.
//
// viewer/?model=<fixture>        opens <fixtures>/<fixture>.geoblob (fixtures= moves the folder, on
//                                the page's own origin); import=<file> imports a STEP or STL file
// viewer/?import=…&layer=<file>&focus=<item>
//                                shows annotation layers over it, an item focused (Links, below);
//                                card=folded shows its card folded to its head
// viewer/?embed=1&…              shown in a frame of a page of its own site (Docs/api/links.md)
// viewer/?sample=<id>            opens a sample from samples/index.json, where the copy has them
// viewer/?test=idle&label=...    runs a scripted check and posts its report (self-tests.js)

import { Actions, Engine, Events, Hooks, NodeKinds, Questions, Reports, SelectionModes, Tools } from "./engine.js";
import { takenKeys, ViewportInput } from "./input.js";
import { StructureCard } from "./structure.js";
import { LibraryCard, cachedImport, forgetKept, keptFile, keptSource, libraryEntries,
         setCacheVersion } from "./library.js";
import { keyOf } from "./library-rows.js";
import { LibraryStore } from "./library-store.js";
import { Importers } from "./importers.js";
import { Gallery } from "./gallery.js";
import { Navigation } from "./navigation.js";
import { BesideLayers, uniqueId } from "./beside-layers.js";
import { stepFocus } from "./focus-step.js";
import { Flags as ItemFlags, Kinds, Targets } from "./gallery-core.js";
import { fileKind } from "./api/kinds.js";
import { GalleryToolbar } from "./gallery-toolbar.js";
import { kContentInsets as kGalleryInsets } from "./gallery-view.js";
import { evict as evictImports, forget as forgetKeptKey, keptImport, keptSource as keptSourceOf,
         keyOf as keptKeyOf, meshRevisionOf, persistOnce } from "./kept.js";
import { DetailCard, DropZone, HoldHint, HoverChip, HtmlPanels, Look, LookCard, Masthead, SectionCard, SelectionCard,
         setExtensionStyles, ShortcutsSheet, StatusCard, styleRow, Toolbar } from "./chrome.js";
import { el, formatNumber } from "./ui.js";

const params = new URLSearchParams(location.search);
// The viewer runs on a page of its own, unless a page of its own site frames it and asks to
// (?embed=1): framed otherwise, it says so, with a link that opens it on its own, and starts
// nothing. Served by the launcher, or through its service worker, its headers say the same, so the
// browser keeps any other page from framing it at all.
const embed = params.get("embed") === "1";
const framed = window.top !== window.self;
// Whether every page around this one is of its own site: one of another site, or of none (a
// sandboxed frame), can't be read, and isn't.
function framedByOwnSite() {
  try {
    for (let page = window; page !== page.top; page = page.parent) {
      if (page.parent.location.origin !== location.origin) return false;
    }
    return true;
  } catch {
    return false;
  }
}
if (framed && !(embed && framedByOwnSite())) {
  document.body.replaceChildren(el("p.framed", {}, [
    "GeometryView runs on a page of its own, not inside another. ",
    el("a", { href: location.href, target: "_blank", rel: "noopener", text: "Open GeometryView" }),
  ]));
  await new Promise(() => {});
}
// Embedded, the viewer shows the model and layers its link names, and the ways to look at them:
// no Library, no files opened or dropped, no extensions, no launcher, and nothing in the browser's
// history, which is the page's around it.
document.body.classList.toggle("embed", embed);
// The launcher's token, where it opened this page: an embedded viewer is its site's, not a
// launcher's, so it never becomes the viewer programs drive.
const launcherToken = embed ? null : params.get("token");
// The scripted checks, fetched as the page starts, only when asked for (?test=): they import what
// they read of the page from it, so they start in the same turn as the page finishes starting.
const selfTests = params.has("test") ? import("./self-tests.js") : null;
// Errors, kept for the scripted checks' reports.
const errors = [];
addEventListener("error", (e) => errors.push(`${e.message} at ${e.filename}:${e.lineno}`));
addEventListener("unhandledrejection", (e) => errors.push(String(e.reason?.stack ?? e.reason)));
// Served without the headers threads need, as GitHub Pages serves the page, a service worker of
// the page's own adds them. The page reloads once, to be served through it, before starting.
async function isolate() {
  if (self.crossOriginIsolated || !self.isSecureContext || !("serviceWorker" in navigator)) return;
  if (launcherToken || window.webkit?.messageHandlers?.shell) return;
  try {
    await navigator.serviceWorker.register("isolation-worker.js");
    // Served through it already, but not isolated: this browser can't be, so go on without threads.
    if (navigator.serviceWorker.controller || sessionStorage.getItem("isolation-reload")) return;
    // In a frame, the viewer is isolated only where the page around it is, which its headers
    // can't make so: a reload would bring nothing. The worker serves it from the next visit on.
    if (framed) return;
    sessionStorage.setItem("isolation-reload", "1");
    await navigator.serviceWorker.ready;
  } catch {
    return;
  }
  location.reload();
  await new Promise(() => {});
}
await isolate();
const canvas = document.getElementById("viewport");
// A phone, or a check asking to be one (?phone=1).
const phone = params.get("phone") === "1" || /iPhone|iPad|Android/.test(navigator.userAgent) ||
              (navigator.maxTouchPoints > 1 && /Macintosh/.test(navigator.userAgent));
document.body.classList.toggle("phone", phone);

// The Mac window's measurements, in CSS pixels.
const kEdge = 18, kCardWidth = 300, kCardTop = 72, kCardBottom = 96;

const listeners = new Set();
const waitFor = (kind) => new Promise((resolve) => {
  const listener = (event) => {
    if (event.kind === kind || event.kind === Events.Failed) {
      listeners.delete(listener);
      resolve(event);
    }
  };
  listeners.add(listener);
});

// The report of the annotation layer `id`, or of a document refused before its id was read: another
// layer's may come first, one whose faces were being read.
const waitForReport = (id) => new Promise((resolve) => {
  const listener = (event) => {
    let ours = event.kind === Events.Failed;
    if (event.kind === Events.Annotations) {
      try {
        const { layer } = JSON.parse(event.message);
        ours = layer === id || layer === undefined;
      } catch {
        return;
      }
    }
    if (ours) {
      listeners.delete(listener);
      resolve(event);
    }
  };
  listeners.add(listener);
});

// ---- The engine and the chrome ----------------------------------------------------------------

// Where the Library's folders and recent files come from.
const libraryStore = new LibraryStore({ backend: params.get("backend") ?? undefined });
const status = new StatusCard({ onOpen: () => chooseFile(false), onConnect: () => connectFolder(),
                                canConnect: libraryStore.canConnect, phone, embedded: embed });
document.body.append(status.element);
// Packs the meshes the engine asks for, an annotation layer's and the programs' drawings', in one
// import worker kept for them while they keep coming, a request at a time: { done, a promise of
// the cache file's bytes, and cancel }. What the last few requests made is kept, so meshes shown
// again as they were, a focus stepped back to or a drawing set again, aren't packed again.
const meshPacks = { worker: null, idle: 0, turn: Promise.resolve(), kept: new Map(), packed: 0 };
const kKeptPacks = 8;
const kKeptPackBytes = 64 * 1024 * 1024;
const kPackWorkerIdleMs = 60_000;

function endPackWorker() {
  clearTimeout(meshPacks.idle);
  meshPacks.worker?.terminate();
  meshPacks.worker = null;
}

// The request's SHA-256, where the page may work one out; null, and nothing kept, where not.
async function packKey(request) {
  if (!globalThis.crypto?.subtle) return null;
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", request));
  return Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("");
}

function keepPack(key, blob) {
  if (!key || blob.length > kKeptPackBytes / 4) return;
  meshPacks.kept.set(key, blob);
  let bytes = 0;
  for (const kept of meshPacks.kept.values()) bytes += kept.length;
  for (const [oldest, kept] of meshPacks.kept) {
    if (meshPacks.kept.size <= kKeptPacks && bytes <= kKeptPackBytes) break;
    meshPacks.kept.delete(oldest);
    bytes -= kept.length;
  }
}

function packMeshes(request) {
  let cancelled = false;
  let running = null;
  const done = (async () => {
    const key = await packKey(request);
    const kept = key && meshPacks.kept.get(key);
    if (kept) {
      meshPacks.kept.delete(key);
      meshPacks.kept.set(key, kept);
      return kept;
    }
    // One request at a time: the worker answers the one it was given.
    const before = meshPacks.turn;
    let next;
    meshPacks.turn = new Promise((resolve) => { next = resolve; });
    try {
      await before;
      if (cancelled) throw new Error("cancelled");
      clearTimeout(meshPacks.idle);
      meshPacks.worker ??= new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" });
      const worker = meshPacks.worker;
      const blob = await new Promise((resolve, reject) => {
        running = reject;
        worker.onmessage = ({ data }) => {
          if (data.type === "done") resolve(data.blob);
          else reject(new Error(data.message));
        };
        worker.onerror = (event) => {
          endPackWorker();
          reject(new Error(event.message ?? "The importer failed."));
        };
        worker.postMessage({ type: "meshes", bytes: request }, [request.buffer]);
      });
      meshPacks.packed += 1;
      keepPack(key, blob);
      return blob;
    } finally {
      running = null;
      if (meshPacks.worker) meshPacks.idle = setTimeout(endPackWorker, kPackWorkerIdleMs);
      next();
    }
  })();
  return {
    done,
    cancel: () => {
      cancelled = true;
      // Packing can't be stopped where it is: the worker goes, and the next request starts another.
      if (running) {
        endPackWorker();
        running(new Error("cancelled"));
      }
    },
  };
}

// The engine may speak while it starts, before the chrome below exists to listen.
let chromeReady = false;

let engine;

// The layers beside the models open from connected folders, followed as they change; and the layer
// files dropped or opened, each a layer of its own.
const besideLayers = new BesideLayers({
  folders: libraryStore.folders,
  show: (text) => engine.setAnnotations(text),
  clear: (id) => engine.clearAnnotations(id),
  onTooLarge: (name) => status.showLayerFailure(`${name} is larger than a layer can be (16 MB).`),
});

try {
  engine = await Engine.start(canvas, {
    event: handle,
    refine: (token, name, level, definitions) => refineDocument(token, name, level, definitions),
    cancelRefinement: () => cancelRefinement(),
    packMeshes: (request) => packMeshes(request),
  }, { phone });
} catch (error) {
  status.showFailure(`This browser cannot run the viewer: ${error.message}${webgpuAdvice()}`);
  throw error;
}

// What to do where a browser offers no WebGPU and the way to it is known.
function webgpuAdvice() {
  const agent = navigator.userAgent;
  // Chrome on Linux has no adapter without Vulkan, which is off by default on NVIDIA GPUs at least.
  if (/Linux/.test(agent) && !/Android/.test(agent) && /Chrome\//.test(agent)) {
    return " Chrome on Linux needs Vulkan for WebGPU: turn on chrome://flags/#enable-vulkan, then " +
           "restart Chrome.";
  }
  return navigator.gpu ? "" : " Open it in a current Chrome, Edge or Safari.";
}
window.geometryView = engine; // for the console and the shell's checks
// How many mesh requests were packed, and how many packs are kept, for the page's tests.
window.geometryViewMeshPacks = () => ({ packed: meshPacks.packed, kept: meshPacks.kept.size });
// The picture Copy and Save would make, its size and bytes, and with data, the PNG as a data URL:
// for the page's checks.
window.geometryViewPicture = async ({ data = false } = {}) => {
  const blob = await pictureBlob();
  if (!blob) return null;
  const bitmap = await createImageBitmap(blob);
  const picture = { width: bitmap.width, height: bitmap.height, bytes: blob.size };
  if (data) picture.data = await dataURL(blob);
  return picture;
};
// ?plain leaves out the view cube and scale bar, for pictures.
if (params.has("plain")) engine.setOverlayShown(false);
setCacheVersion(engine.cacheVersion);
// From navigation to an engine ready to draw: the page, the module, the GPU and the overlay's text.
const startupMs = Math.round(performance.now());

let look = Look.saved(engine.defaultLook());
let perspective = false;
let trianglesShown = false; // each triangle's sides inked: kept for every file opened, not remembered
let names = [];
// Each document's path on this computer, where the launcher opened it; none for a file dropped or
// read from a folder the browser connected, whose path the page never learns.
let paths = [];
const launcherPaths = new Map(); // a file's name to its path, while the launcher opens it
const progress = new Map();
let hovered = null; // { document, node, face }
let focused = false; // whether an annotation item is focused
let focusedItem = null; // the focus as the engine last said it: { layer, item, place?, places? }
let shownLayers = { layers: [] }; // the annotation layers, as the engine last listed them
const programOwners = new Set(); // the owners of the drawings, appearances and views programs set
// Programs that drive the viewer through the launcher hear of what the page changes itself here.
let protocolHooks = null; // { closed(), styled() }
let sendProtocolEvent = () => {}; // to the launcher, once the bridge is connected
// The tree and library card: a sheet opened when wanted on a phone; on a desktop open unless put
// away, which the page remembers.
const kSidebarHidden = "sidebar.hidden";
// Embedded, it is open where there is room for the view beside it, and isn't remembered.
let panelOpen = !phone && (embed ? innerWidth >= 1000 : !(() => {
  try { return localStorage.getItem(kSidebarHidden) === "1"; } catch { return false; }
})());
document.body.classList.toggle("sidebar-hidden", !phone && !panelOpen);
let showingLibrary = !embed; // which card the sidebar shows when open
// The gallery, made when a folder's is first shown (gallery.js).
let gallery = null;
let galleryShown = false;
// Where the page has been: folders shown in the gallery and files opened (navigation.js). Each
// step is an entry in the browser's history too, the URL unchanged, so the browser's Back and
// Forward, ⌘[ and ⌘], Alt+← and Alt+→ and the mouse's side buttons go through them as the
// masthead's arrows do.
const navigation = new Navigation();
let walking = false; // going Back or Forward: what that shows is the step gone to
let shownFiles = []; // the files open, as the history knows them
const reopeners = new Map(); // how to open each again, by its key
// Steps' ids in the browser's history, unique to this page, and the move made by the page itself
// that popstate is to let pass.
const pageId = Math.random().toString(36).slice(2);
let nextStepId = 1;
let quietPop = null;
let opensStarted = 0; // files that began opening, for the checks
// What the chrome covers of the view, in CSS pixels, as framing keeps clear of it.
let insets = { left: 0, top: 0, right: 0, bottom: 0 };
let pointer = null; // { x, y } in CSS pixels, while over the view

const masthead = new Masthead();
// In the gallery, × leaves it, as Esc does at the top; in the viewer it closes the files.
masthead.onClose = () => (galleryShown ? leaveGalleryForWhatIsOpen() : closeFiles());
masthead.onBack = () => goBack();
masthead.onForward = () => goForward();
// Embedded: the same link, without embed=1, shows what this view shows on a page of its own.
if (embed) {
  const own = new URL(location.href);
  own.searchParams.delete("embed");
  masthead.embed(framed ? own.href : null);
}
// How the rest of the model shows while an annotation item is focused, as the card's footer last
// set it: quiet, glass or hidden.
const kFocusContexts = ["quiet", "glass", "hidden"];
const kFocusContext = "annotations.context";
const savedContext = Math.max(0, kFocusContexts.indexOf((() => {
  try { return localStorage.getItem(kFocusContext); } catch { return null; }
})()));
const structure = new StructureCard(engine, {
  onSwitch: (show) => showLibrary(show),
  onHide: () => setPanelOpen(false),
  // A layer's arrival shows its items, in place of the Library.
  // A layer's arrival, or the first program's commands and panels, show them in place of the Library.
  onArrived: () => { if (showingLibrary) showLibrary(false); },
  onContext: (index) => {
    engine.setFocusContext(kFocusContexts[index]);
    try { localStorage.setItem(kFocusContext, kFocusContexts[index]); } catch { /* this visit only */ }
  },
  toneColor: (tone) => (tone >= 0 ? engine.toneSwatch(look.style, tone) : null),
});
structure.context = savedContext;
engine.setFocusContext(kFocusContexts[savedContext]);
if (embed) structure.embed();
const library = new LibraryCard(libraryStore, {
  open: (row, add) => openFromFolder(row, add),
  reopen: (entry, add) => reopenRecent(entry, add),
  choose: () => chooseFile(false),
  connect: () => connectFolder(),
  switch: (show) => showLibrary(show),
  forget: (key) => forgetRecent(key),
  showFolder: (root, path) => showGallery(root, path),
  search: (query) => gallery?.setSearch(query),
  hide: () => setPanelOpen(false),
});
const selection = new SelectionCard((action) => engine.perform(action));
// The detail card's Copy: the focused item's facts, a line each, tab-separated. Its fold control
// and its head fold it to the head, or open it: kept as the focus moves from item to item, for
// this visit; a link asks for it folded with card=folded.
const detail = new DetailCard({
  onCopy: () => {
    const facts = engine.detailFacts();
    if (facts) navigator.clipboard?.writeText(facts).catch(() => status.showFailure("The facts could not be copied."));
  },
  onFold: () => foldDetail(!detail.folded),
  onProgram: (target) => engine.useProgram(target),
});
function foldDetail(folded) {
  detail.folded = folded;
  engine.setDetailFolded(folded);
  updateInsets();
}
detail.folded = params.get("card") === "folded";
engine.setDetailFolded(detail.folded);
// Programs' and extensions' own HTML panels: the selection and detail cards stand below them.
const htmlPanels = new HtmlPanels({
  onMessage: (owner, id, message) => sendProtocolEvent("html.message", { owner, id, message }),
  onClosed: (owner, id) => sendProtocolEvent("html.closed", { owner, id }),
  onLayout: () => {
    const height = phone ? 0 : htmlPanels.height;
    document.body.style.setProperty("--right-top", `${172 + (height > 0 ? Math.ceil(height) + 12 : 0)}px`);
  },
});
const lookCard = new LookCard(look, (next) => applyLook(next));
const sectionCard = new SectionCard((cuts) => engine.setSection(cuts));
const toolbar = new Toolbar({
  onAction: (action) => engine.perform(action),
  onMode: (mode) => { engine.setSelectionMode(mode); refreshSelection(); },
  onProjection: (persp) => {
    if (persp !== perspective) {
      perspective = persp;
      engine.perform(Actions.ToggleProjection);
    }
  },
  onShortcuts: () => { shortcuts.element.hidden = false; },
  onExtensions: () => openExtensionsPage(),
  onLook: () => toggleCard(lookCard),
  onSection: () => toggleCard(sectionCard),
  onTriangles: () => setTriangles(!trianglesShown),
  onOpen: () => chooseFile(false),
  onConnect: () => connectFolder(),
  canConnect: libraryStore.canConnect,
  // A phone's sheet shows the Library until something is open; a desktop's sidebar comes back as
  // it was.
  onParts: () => setPanelOpen(!panelOpen, phone ? names.length === 0 : showingLibrary),
  onCopyPicture: () => copyPicture(),
  onSavePicture: () => savePicture(),
  embedded: embed,
});
const galleryToolbar = new GalleryToolbar({
  view: (view) => gallery?.setView(view),
  sheet: (change) => gallery?.setSheet(change),
  ladders: (change) => gallery?.setLadders(change),
  atlas: (change) => gallery?.atlas(change),
  catalogue: (change) => gallery?.catalogue(change),
  look: () => toggleCard(lookCard),
  poster: () => setGalleryPoster(!gallery?.poster),
  save: () => saveGalleryPoster(),
  copy: () => copyPicture(),
  savePDF: () => saveGalleryPDF(),
  // On a phone the Library is a sheet raised from the toolbar; on a desktop the sidebar comes back.
  library: () => setPanelOpen(!panelOpen, true),
});
const holdHint = new HoldHint();
const hoverChip = new HoverChip();
const dropZone = new DropZone();
const shortcuts = new ShortcutsSheet({ onCite: (format) => copyCitation(format) });
const picker = el("input", { type: "file", accept: ".step,.stp,.stl,.geoblob,.json", multiple: true, hidden: true });
picker.addEventListener("change", () => {
  openFiles([...picker.files], picker.dataset.adding === "1");
  picker.value = "";
});
document.body.append(masthead.element, structure.element, library.element, htmlPanels.column, selection.element, detail.element,
                     lookCard.element, sectionCard.element, toolbar.element, toolbar.viewsMenu, toolbar.moreMenu,
                     toolbar.pictureMenu,
                     galleryToolbar.element, galleryToolbar.posterBar,
                     holdHint.element,
                     hoverChip.element, dropZone.element, shortcuts.element, picker);

new ResizeObserver(() => engine.resize()).observe(canvas);
// What programs declare: laid out as wide as the detail card's content, and given no key the page
// uses.
engine.setTakenKeys(takenKeys());
engine.setProgramsWidth(DetailCard.contentWidth);
new ViewportInput(engine, canvas, {
  onCommand: run,
  onTool: (tool) => {
    holdHint.show(tool);
    canvas.style.cursor = tool === Tools.Select ? "" : "crosshair";
  },
  onPointer: (x, y) => {
    pointer = x === null ? null : { x, y };
    showHover();
  },
});
// While the gallery shows, its keys are its own; in the viewer, Esc goes back to the gallery, where
// that is the step behind, once no card is open.
addEventListener("keydown", (e) => {
  // ⌥S puts the sidebar away or brings it back, in the viewer and the gallery alike; not while
  // typing, where it is a letter.
  const typing = e.target instanceof HTMLInputElement || e.target instanceof HTMLTextAreaElement;
  if (!phone && e.altKey && e.code === "KeyS" && !e.metaKey && !e.ctrlKey && !typing) {
    e.preventDefault();
    e.stopImmediatePropagation();
    setPanelOpen(!panelOpen, galleryShown || showingLibrary);
    return;
  }
  // ⌘C copies the view as a picture, where no text is selected or typed; ⌘S saves it, in place
  // of the browser's saving the page.
  const command = (e.metaKey || e.ctrlKey) && !e.altKey && !e.shiftKey;
  if (command && e.code === "KeyC" && !typing && !String(getSelection() ?? "")) {
    e.preventDefault();
    e.stopImmediatePropagation();
    copyPicture();
    return;
  }
  if (command && e.code === "KeyS") {
    e.preventDefault();
    e.stopImmediatePropagation();
    savePicture();
    return;
  }
  if (galleryShown && e.key === "Escape" && dismissCard()) {
    // A card open over the gallery closes first.
    e.preventDefault();
    e.stopImmediatePropagation();
  } else if (galleryShown && gallery?.key(e)) {
    e.preventDefault();
    e.stopImmediatePropagation();
  } else if (!galleryShown && e.key === "Escape" && !focused && navigation.behind?.place.kind === "folder" &&
             !dismissCard()) {
    // A focus is left first, by the clear command.
    e.preventDefault();
    e.stopImmediatePropagation();
    goBack();
  }
}, { capture: true });
// ⌘O opens files, ⇧⌘O adds them to what is shown, ⌥⌘O connects a folder: the Mac's keys.
addEventListener("keydown", (e) => {
  if (!embed && (e.metaKey || e.ctrlKey) && e.code === "KeyO") {
    e.preventDefault();
    if (e.altKey) connectFolder();
    else chooseFile(e.shiftKey);
  }
});
// A press in the view closes the look and section cards and the views menu, as clicking away
// does on the Mac.
canvas.addEventListener("pointerdown", () => {
  closeCards();
  toolbar.viewsMenu.hidden = true;
  toolbar.moreMenu.hidden = true;
  toolbar.pictureMenu.hidden = true;
});
// The toolbar folds what doesn't fit into More: worked out when the window's width changes, and
// once the fonts its labels are measured in are in. Its room is what viewer.css gives it.
const fitToolbar = () => toolbar.fit(phone || innerWidth <= 900 || !panelOpen ? innerWidth - 16 : innerWidth - 336);
addEventListener("resize", fitToolbar);
addEventListener("resize", () => { updateInsets(); placeRightCards(); });
document.fonts.ready.then(fitToolbar);
fitToolbar();
chromeReady = true;
applyLook(look, { remember: false });
showEmpty();

// ---- Engine events ----------------------------------------------------------------------------

function handle(kind, document, node, done, total, message) {
  if (!chromeReady) return;
  const event = { kind, document, node, done, total, message };
  switch (kind) {
    case Events.Loading:
      names[document] = message;
      paths[document] = launcherPaths.get(message) ?? null;
      launcherPaths.delete(message);
      progress.set(document, 0);
      structure.addDocument(message);
      // The left card stays as the person left it: they may be browsing the Library file by file.
      // The structure card is made ready for when they switch to it.
      structure.showNothing(false);
      status.showLoading(message);
      refreshMasthead();
      updateInsets();
      break;
    case Events.Progress:
      // Only while the document is loading: progress arriving after the scene is ready would
      // leave the bar full.
      if (!progress.has(document)) break;
      progress.set(document, total > 0 ? done / total : 0);
      refreshMasthead();
      break;
    case Events.ModelReady:
      structure.modelReady(document);
      status.hide();
      refreshMasthead();
      refreshSelection();
      rememberOpened(names[document]);
      break;
    case Events.SceneReady:
      progress.clear();
      status.hide();
      refreshMasthead();
      besideLayers.follow(folderModels());
      break;
    case Events.Failed:
      progress.clear();
      refreshMasthead();
      status.showFailure(message);
      break;
    case Events.SelectionChanged:
      structure.reveal(document, node);
      refreshSelection();
      break;
    case Events.HoverChanged: {
      // An annotation item hovered says {layer, item}; then no part is.
      const item = message ? JSON.parse(message) : null;
      hovered = node === 0xFFFFFFFF ? null : { document, node, face: done };
      showHover();
      structure.highlight(document, node);
      structure.highlightItem(item?.layer, item?.item);
      break;
    }
    case Events.TrianglesChanged: {
      // The hovered triangle shows in the chip; the card only when the selection changed.
      const last = done > 0 ? engine.triangle(done - 1) : null;
      const shown = shownTriangles.at(-1) ?? null;
      if (done !== shownTriangles.length || JSON.stringify(last) !== JSON.stringify(shown)) refreshSelection();
      showHover();
      break;
    }
    case Events.LooksChanged:
      structure.looksChanged();
      break;
    case Events.VisibilityChanged:
      structure.visibilityChanged(done, total);
      break;
    case Events.Annotations:
      layerReported(message);
      break;
    case Events.FocusChanged:
      focused = message !== "";
      focusedItem = focused ? JSON.parse(message) : null;
      structure.focusChanged(focusedItem);
      break;
    case Events.AnnotationLayers:
      shownLayers = JSON.parse(message);
      structure.layersChanged(shownLayers);
      break;
    case Events.DetailChanged:
      showDetail();
      break;
    case Events.ProgramsChanged:
      structure.programsChanged(engine.programs());
      break;
  }
  for (const listener of [...listeners]) listener(event);
}

function refreshSelection() {
  const summary = engine.summary();
  // Triangle picking is offered while a mesh file is open; the engine leaves it when the last one
  // closes.
  if (toolbar.setMeshes(summary.meshes)) fitToolbar();
  toolbar.pick.selected = summary.mode;
  const triangles = summary.mode === SelectionModes.Triangles ? selectedTriangles() : null;
  shownTriangles = triangles ?? [];
  selection.show(summary, structure.tree, triangles);
  toolbar.update({ hasSelection: summary.occurrences > 0 || shownTriangles.length > 0,
                   hasModel: names.length > 0, triangles: triangles !== null });
  placeRightCards();
}

// Triangle mode's selection as the card shows it, in the order clicked.
let shownTriangles = [];
function selectedTriangles() {
  const all = [];
  for (let t = engine.triangle(0); t; t = engine.triangle(all.length)) all.push(t);
  return all;
}

// The focused item's card, in the selection card's place; never over the gallery. Folded on a
// phone, what it covers follows its height.
function showDetail() {
  detail.show(galleryShown ? null : engine.detail());
  placeRightCards();
  if (phone && detail.folded && !detail.element.hidden) updateInsets();
}

// The selection card stands below the detail card while both show, and the detail card scrolls
// rather than push it past the toolbar.
function placeRightCards() {
  const d = detail.element, s = selection.element;
  if (d.hidden || s.hidden) {
    s.style.top = "";
    d.style.maxHeight = "";
    return;
  }
  d.style.maxHeight = "";
  const top = d.offsetTop;
  const room = innerHeight - top - (phone ? innerHeight * 0.4 : kCardBottom) - s.offsetHeight - 12;
  d.style.maxHeight = `${Math.max(80, Math.min(d.offsetHeight, room))}px`;
  s.style.top = `${top + d.offsetHeight + 12}px`;
}

function refreshMasthead() {
  masthead.setNavigation({ shown: navigation.steps.length > 1, back: navigation.canGoBack,
                           forward: navigation.canGoForward });
  if (galleryShown) {
    masthead.show(gallery.title, gallery.subtitle);
    masthead.setProgress(null);
    return;
  }
  if (names.length === 0) {
    // Nothing shows: the arrows alone, if they lead anywhere.
    masthead.showArrowsOnly();
    return;
  }
  const title = names.length === 1 ? names[0] : `${names.length} files`;
  let parts = 0, bodies = 0;
  for (const d of structure.tree.documents) {
    if (!d.model) continue;
    for (const n of d.model) if (n.kind === NodeKinds.Part) parts += 1;
    bodies += d.model.reduce((most, n) => Math.max(most, n.occurrenceEnd), 0);
  }
  let detail = names.length === 1 ? "" : names.join(", ");
  if (bodies > 0) {
    const count = (n, one, many) => `${n.toLocaleString("en-US")} ${n === 1 ? one : many}`;
    const counts = `${count(parts, "part", "parts")} · ${count(bodies, "body", "bodies")}`;
    detail = detail ? `${counts} · ${detail}` : counts;
  } else {
    detail = "Reading…";
  }
  masthead.show(title, detail);
  const fractions = [...progress.values()];
  masthead.setProgress(fractions.length ? fractions.reduce((a, b) => a + b, 0) / fractions.length : null);
}

function showHover() {
  const tool = canvas.style.cursor === "crosshair";
  if (!hovered || !pointer) {
    hoverChip.show(null);
    if (!tool) canvas.style.cursor = "";
    return;
  }
  let what = hovered.face;
  if (toolbar.pick.selected === SelectionModes.Triangles) {
    const number = engine.hoveredTriangle()?.number ?? -1;
    what = number >= 0 ? `triangle ${formatNumber(number + 1)}` : "triangle";
  }
  hoverChip.show(structure.tree.name(hovered.document, hovered.node), what, pointer.x, pointer.y);
  if (!tool) canvas.style.cursor = "pointer";
}

// ---- Commands ---------------------------------------------------------------------------------

// Shows or hides each triangle's sides: the button and the engine agree.
function setTriangles(shown) {
  trianglesShown = shown;
  toolbar.trianglesShown = shown;
  engine.setTriangles(shown);
}

function run(name) {
  switch (name) {
    case "fit": return engine.perform(Actions.Fit);
    case "projection":
      perspective = !perspective;
      toolbar.projection.selected = perspective ? 1 : 0;
      return engine.perform(Actions.ToggleProjection);
    case "clear":
      // Esc closes what is open first, then leaves a focused annotation item, and only then
      // clears the selection.
      if (!dismissCard()) engine.perform(focused ? Actions.LeaveFocus : Actions.ClearSelection);
      return undefined;
    case "isolate": return engine.perform(Actions.Isolate);
    case "showAll": return engine.perform(Actions.ShowAll);
    case "unghostAll": return engine.perform(Actions.UnghostAll);
    case "faces": case "bodies": case "parts": case "trianglePicks": {
      const mode = ["faces", "bodies", "parts", "trianglePicks"].indexOf(name);
      // Triangles only while a mesh file is open, as the engine has it.
      if (mode === SelectionModes.Triangles && !toolbar.meshes) return undefined;
      engine.setSelectionMode(mode);
      return refreshSelection();
    }
    case "section": return toggleSection();
    case "seeThrough": return engine.perform(Actions.ToggleSeeThrough);
    // As the button: only with something open.
    case "triangles": return names.length > 0 ? setTriangles(!trianglesShown) : undefined;
    case "shortcuts":
      shortcuts.element.hidden = !shortcuts.element.hidden;
      return undefined;
    case "undo": return engine.perform(Actions.Undo);
    case "redo": return engine.perform(Actions.Redo);
    case "nextItem": return engine.perform(Actions.NextItem);
    case "previousItem": return engine.perform(Actions.PreviousItem);
    case "nextPlacement": return engine.perform(Actions.NextPlacement);
    case "previousPlacement": return engine.perform(Actions.PreviousPlacement);
    default: return undefined;
  }
}

// S cuts across X at the middle, or, with a cut open, removes every cut.
function toggleSection() {
  if (sectionCard.isCutting) {
    sectionCard.cuts.forEach((c) => { c.enabled = false; });
    sectionCard.element.hidden = true;
  } else {
    sectionCard.cuts[0].enabled = true;
    sectionCard.element.hidden = false;
    lookCard.element.hidden = true;
  }
  sectionCard.show();
  engine.setSection(sectionCard.cuts);
}

function toggleCard(card) {
  const other = card === lookCard ? sectionCard : lookCard;
  card.element.hidden = !card.element.hidden;
  other.element.hidden = true;
}

function closeCards() {
  lookCard.element.hidden = true;
  sectionCard.element.hidden = true;
}

// Closes whatever card, menu or sheet is open: the shortcuts sheet, the views and More menus, the
// look and section cards. Returns whether any was.
function dismissCard() {
  const open = [shortcuts.element, toolbar.viewsMenu, toolbar.moreMenu, toolbar.pictureMenu, lookCard.element,
                sectionCard.element].filter((element) => !element.hidden);
  for (const element of open) element.hidden = true;
  return open.length > 0;
}

// Shows `next`, and remembers it unless it is the look the page started with: a look saved only
// once the person changes it keeps following the shared default until then.
function applyLook(next, { remember = true } = {}) {
  look = next;
  if (remember) look.save();
  engine.setLook(look.engineLook);
  engine.setStyleData(look.styleData);
  protocolHooks?.styled();
  const dark = styleRow(look).onDark;
  masthead.setOnDark(dark);
  document.body.classList.toggle("on-dark", dark);
  gallery?.setStyle(look.engineLook.style);
}

// ---- The gallery --------------------------------------------------------------------------------

// A connected folder's gallery covers the view, the Library beside it; the 3D view draws nothing
// meanwhile. A file opened from it opens in the viewer, and Esc there comes back.
function galleryFor() {
  if (gallery) return gallery;
  // Plates and Sheet ship first; ?views=all shows the views still being built.
  // All five views; Plates and Sheet alone with views=two.
  const views = params.get("views") === "two" ? 0b11 : 0b11111;
  gallery = new Gallery({ engine, store: libraryStore, importers, phone, probes: params.get("test") === "gallery", views }, {
    open: (root, path) => openFromGallery(root, path),
    leave: () => leaveGalleryForWhatIsOpen(),
    folderChanged: () => refreshMasthead(),
    entered: (left, shown) => {
      navigation.keep({ kind: "folder", root: gallery.root.id, path: left }, shown);
      visited();
    },
    changed: () => galleryToolbar.show(gallery.state),
    leavePoster: (toggle = false) => setGalleryPoster(toggle ? !gallery.poster : false),
    // Permission asked again from the lost card's Reconnect, in its click.
    reconnect: async (root) => {
      if (!root || !(await libraryStore.folders.reconnect(root.id))) return;
      await library.refresh();
      await gallery.reconnected();
    },
    search: (query, found) => library.showSearch(galleryShown, query, found),
  });
  canvas.after(gallery.view.element);
  // A press in the gallery closes the cards, as one in the view does.
  gallery.view.element.addEventListener("pointerdown", () => closeCards());
  gallery.setStyle(look.engineLook.style);
  gallery.view.setInsets(galleryInsets());
  return gallery;
}

async function showGallery(root, path) {
  const g = galleryFor();
  keepGallery();
  if (phone && panelOpen) {
    // Chosen in the Library's sheet: the sheet goes down over the gallery.
    panelOpen = false;
    showLibrary(true);
  }
  enterGallery();
  const shown = g.show(root, path);
  visited();
  await shown;
}

function enterGallery() {
  galleryShown = true;
  gallery.view.element.hidden = false;
  engine.setCovered(true);
  status.hide();
  toolbar.element.hidden = true;
  galleryToolbar.element.hidden = false;
  galleryToolbar.show(gallery.state);
  library.showSearch(true, gallery.core.search, gallery.core.matches);
  selection.element.hidden = true;
  detail.show(null);
  if (!phone) showLibrary(true);
  gallery.view.reload();
  refreshMasthead();
}

function leaveGallery() {
  dismissCard(); // no card left open over the viewer
  if (gallery.poster) setGalleryPoster(false);
  galleryShown = false;
  gallery.view.element.hidden = true;
  engine.setCovered(false);
  toolbar.element.hidden = false;
  galleryToolbar.element.hidden = true;
  library.showSearch(false);
  showDetail();
  if (names.length === 0) showEmpty();
  refreshMasthead();
}

// Show it off: the view as a poster, the full window less 30 each side, the cards put away, with
// Save PNG and Done in the top margin.
function setGalleryPoster(poster) {
  if (!gallery || !galleryShown || phone) return;
  masthead.element.hidden = poster;
  library.element.hidden = poster;
  galleryToolbar.element.hidden = poster;
  galleryToolbar.posterBar.hidden = !poster;
  if (poster) closeCards();
  gallery.view.setInsets(poster ? { top: 30, left: 30, bottom: 30, right: 30 } : galleryInsets());
  gallery.setPoster(poster);
  if (!poster) {
    showLibrary(true);
    refreshMasthead();
  }
}

async function saveGalleryPoster() {
  const png = await tagged(await gallery?.view.posterPNG());
  if (!png) return;
  const link = el("a", { href: URL.createObjectURL(png), download: `${gallery.title} poster.png` });
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 10_000);
}

async function saveGalleryPDF() {
  if (!gallery) return;
  // A book can take a while: the button counts its pages meanwhile, and takes no second press.
  let pdf;
  try {
    pdf = await gallery.posterPDF((page, pages) => galleryToolbar.savingPDF(`Page ${page} of ${pages}\u2026`));
  } finally {
    galleryToolbar.savingPDF(null);
  }
  if (!pdf) return;
  const what = gallery.core.view === 4 ? "catalogue" : "poster";
  const link = el("a", { href: URL.createObjectURL(pdf), download: `${gallery.title} ${what}.pdf` });
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 10_000);
}

// ---- Pictures ---------------------------------------------------------------------------------

// The view as a picture to share: the model as drawn, without the view cube and scale bar, at the
// screen's resolution, cropped to what the sidebar leaves clear; in a gallery, the view as a
// poster. A PNG blob, or null with nothing to show.
async function pictureBlob() {
  if (galleryShown) return tagged((await gallery?.view.posterPNG()) ?? null);
  if (names.filter(Boolean).length === 0) return null;
  const image = await engine.snapshot({ overlay: false });
  if (!image) return null;
  const x = Math.min(Math.round(insets.left * engine.scale), image.width - 1);
  const whole = new OffscreenCanvas(image.width, image.height);
  whole.getContext("2d").putImageData(
      new ImageData(new Uint8ClampedArray(image.pixels.buffer), image.width, image.height), 0, 0);
  const picture = new OffscreenCanvas(image.width - x, image.height);
  picture.getContext("2d").drawImage(whole, x, 0, image.width - x, image.height, 0, 0, image.width - x, image.height);
  return tagged(await picture.convertToBlob({ type: "image/png" }));
}

// A picture to save or share, as a PNG that says what made it: GeometryView and its version, and
// how to cite it. As it was without an engine to tag it.
async function tagged(blob) {
  if (!blob || !engine) return blob;
  return new Blob([engine.tagPicture(new Uint8Array(await blob.arrayBuffer()))], { type: "image/png" });
}

// A blob as a data: URL, as the iPhone shell takes a file.
function dataURL(blob) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(reader.result);
    reader.onerror = () => reject(reader.error);
    reader.readAsDataURL(blob);
  });
}

// The picture's file name: the file shown, or the gallery's folder.
function pictureName() {
  if (galleryShown && gallery) return `${gallery.title} poster.png`;
  const name = names.find(Boolean) ?? "GeometryView";
  return `${name.replace(/\.[^.]+$/, "")}.png`;
}

// Copy picture (⌘C): on the clipboard, to paste anywhere. The item is made in the press itself,
// its picture to come, as Safari asks.
async function copyPicture() {
  const blob = pictureBlob().then((b) => b ?? Promise.reject(new Error("Nothing to copy.")));
  try {
    await navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]);
    holdHint.notice("Picture copied");
  } catch {
    // A browser that won't copy a picture still saves it.
    if (await blob.catch(() => null)) savePicture();
  }
}

// How to cite GeometryView, onto the clipboard: a BibTeX entry with this version, or a line of
// text. Written in the press itself, as browsers ask.
async function copyCitation(format) {
  try {
    if (!engine) throw new Error("The engine has not started.");
    await navigator.clipboard.writeText(engine.citation(format));
    holdHint.notice("Citation copied");
  } catch {
    holdHint.notice("Couldn't copy the citation");
  }
}

// Save picture (⌘S): downloaded, or on a phone, shared from the share sheet (Photos, Files,
// Messages...).
async function savePicture() {
  const blob = await pictureBlob();
  if (!blob) return;
  const file = new File([blob], pictureName(), { type: "image/png" });
  // The iPhone shell's web view keeps no downloads: the shell offers the picture in its share
  // sheet.
  const shell = window.webkit?.messageHandlers?.shell;
  if (shell) {
    shell.postMessage({ share: await dataURL(blob), name: file.name });
    return;
  }
  if (phone && navigator.canShare?.({ files: [file] })) {
    try {
      await navigator.share({ files: [file] });
      return;
    } catch (error) {
      if (error?.name === "AbortError") return; // the sheet closed: nothing to do
    }
  }
  const link = el("a", { href: URL.createObjectURL(file), download: file.name });
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 10_000);
}

async function openFromGallery(root, path) {
  await openFromFolder({ root: root.id, path, name: path.split("/").pop() }, false);
}

// ---- Back and forward ---------------------------------------------------------------------------

// The page's steps, kept in the browser's history: see "Back and forward" below.

// What shows: the folder in the gallery, or else the files open.
function shownPlace() {
  if (galleryShown && gallery?.root) return { kind: "folder", root: gallery.root.id, path: gallery.core.folder };
  return shownFiles.length > 0 ? { kind: "files", files: [...shownFiles] } : null;
}

// A file's key in the history: its connected folder and path, or its name.
function fileKey(name) {
  const source = sources.get(name);
  return source?.root ? keyOf(source.root, source.path) : name;
}

// What shows changed: a step, unless it is the one beside, or Back and Forward walked to it.
function visited() {
  const place = shownPlace();
  if (!walking && place) moved(navigation.visit(place));
  refreshMasthead();
}

// The browser's history follows the page's: a new entry for a new step, or a move to the one beside.
function moved(move) {
  if (embed) return; // the history is the page's around it
  try {
    if (move === "new") {
      const step = navigation.current;
      step.id = `${pageId}-${nextStepId++}`;
      const state = { ...(history.state ?? {}), geometryViewStep: step.id };
      // The first step takes the page's own entry: Back from it leaves the page, as before.
      if (navigation.steps.length === 1) history.replaceState(state, "");
      else history.pushState(state, "");
    } else if (move === "back" || move === "forward") {
      quietPop = navigation.current.id;
      history.go(move === "back" ? -1 : 1);
    }
  } catch {
    // No history to keep in step with: the page's own arrows still work.
  }
}

// A file starts opening, from anywhere: it shows, over the gallery if that was up.
function noteOpening(name, add, reopen) {
  opensStarted += 1;
  if (galleryShown) {
    keepGallery();
    leaveGallery();
  }
  const key = fileKey(name);
  reopeners.set(key, reopen);
  shownFiles = add ? [...shownFiles, key] : [key];
  if (!walking) moved(add ? navigation.add({ kind: "files", files: [...shownFiles] })
                          : navigation.visit({ kind: "files", files: [...shownFiles] }));
  refreshMasthead();
}

// Keeps what the gallery's folder shows, before something else shows in its place.
function keepGallery() {
  if (!galleryShown || !gallery?.root) return;
  navigation.keep({ kind: "folder", root: gallery.root.id, path: gallery.core.folder }, gallery.shown());
}

// × in the gallery, or Esc at its top: the files open behind it show again.
function leaveGalleryForWhatIsOpen() {
  keepGallery();
  leaveGallery();
  visited();
}

// The arrows and Esc go through the browser's history, which walks the page's (popstate); where
// the browser keeps none for this page, the page walks its own.
function goBack() {
  if (!navigation.canGoBack || gallery?.poster) return;
  if (navigation.behind?.id && history.state?.geometryViewStep === navigation.current?.id) history.back();
  else walkTo(navigation.at - 1);
}

function goForward() {
  if (!navigation.canGoForward || gallery?.poster) return;
  if (navigation.ahead?.id && history.state?.geometryViewStep === navigation.current?.id) history.forward();
  else walkTo(navigation.at + 1);
}

addEventListener("popstate", (e) => {
  const id = e.state?.geometryViewStep;
  if (id === undefined || id === null) return;
  if (id === quietPop) {
    quietPop = null;
    return;
  }
  const index = navigation.steps.findIndex((step) => step.id === id);
  if (index >= 0 && index !== navigation.at && !gallery?.poster) walkTo(index);
});

// Shows the step at `index`: a folder as it was left, or files, which are still open behind the
// gallery if they were the last shown, and are opened again if not.
async function walkTo(index) {
  keepGallery();
  const step = navigation.go(index);
  if (!step) return;
  walking = true;
  try {
    if (step.place.kind === "folder") {
      const id = step.place.root;
      const root = gallery?.root?.id === id ? gallery.root
                 : library.readyFolders.has(id) ? { id, name: library.folderName(id) } : null;
      if (!root) {
        status.showFailure("That folder is no longer connected.");
        return;
      }
      const g = galleryFor();
      if (g.root?.id === root.id) {
        if (!galleryShown) enterGallery();
        if (!g.goToFolder(step.place.path)) status.showFailure(`${step.place.path || root.name} is no longer there.`);
      } else {
        enterGallery();
        await g.show(root, step.place.path);
      }
      if (step.shown) g.restore(step.shown);
    } else if (step.place.files.join("\n") === shownFiles.join("\n")) {
      if (galleryShown) leaveGallery();
    } else {
      for (const [i, key] of step.place.files.entries()) {
        const reopen = reopeners.get(key);
        if (reopen) await reopen(i > 0);
      }
    }
  } finally {
    walking = false;
    refreshMasthead();
  }
}

// ---- Layout -----------------------------------------------------------------------------------

// The sidebar put away (open false) or brought back, showing the Library (or the tree). On a
// desktop the page remembers it, and the toolbar, the gallery and framing take the room.
function setPanelOpen(open, library = showingLibrary) {
  panelOpen = open;
  if (!phone) {
    try {
      if (!embed) localStorage.setItem(kSidebarHidden, open ? "0" : "1");
    } catch {
      // kept for this visit only
    }
    document.body.classList.toggle("sidebar-hidden", !open);
    fitToolbar();
    if (gallery && !gallery.poster) gallery.view.setInsets(galleryInsets());
  }
  showLibrary(library);
}

// Where a gallery shows: right of the sidebar, or the whole window less the edge once it is away.
function galleryInsets() {
  return phone || panelOpen ? kGalleryInsets : { ...kGalleryInsets, left: kGalleryInsets.right };
}

// The tree card covers the left, the masthead the top and the toolbar the bottom: framing keeps
// the model in the rest.
function updateInsets() {
  const covered = !phone && (!structure.element.hidden || !library.element.hidden);
  insets = { left: covered ? kEdge + kCardWidth : 0, top: kCardTop - 16, right: 0, bottom: kCardBottom - 16 };
  engine.setInsets(insets.left, insets.top, insets.right, insets.bottom);
  // While an item is focused its card covers the right; on a phone, the top third, or folded, its
  // head. Folded on a wider view, it keeps to the right, the focused item framed beside it as
  // when it is open, so opening it never covers the item.
  if (phone) {
    // Below the insets' own top, which the card starts at: folded, its height and a margin.
    const head = (detail.element.hidden ? 80 : detail.element.offsetHeight) + 12;
    engine.setDetail(innerWidth - 16 - 28, { top: detail.folded ? head : 56 + innerHeight * 0.34 });
  } else {
    engine.setDetail(DetailCard.contentWidth, { right: 286 + kEdge });
  }
}

// Nothing open: the invitation, and on a desktop the Library beside it.
function showEmpty() {
  status.showInvitation();
  structure.element.hidden = true;
  library.element.hidden = true;
  // The Library once it is listed, unless a card shows by then; also when the page opened with
  // a file, as on the Mac.
  if (embed) {
    if (panelOpen) showLibrary(false); // the structure card, which the model fills as it comes
  } else {
    libraryEntries().then((kept) => library.refresh(kept)).then(() => {
      if (panelOpen && library.element.hidden && structure.element.hidden) showLibrary(true);
    });
  }
  updateInsets();
  toolbar.update({ hasSelection: false, hasModel: false });
}

// The Library card, or the structure card; the latter says so when nothing is open.
function showLibrary(show) {
  if (embed) show = false; // no Library: the structure card, with the model's parts and layers
  showingLibrary = show;
  library.element.hidden = !show || !panelOpen;
  structure.element.hidden = show || !panelOpen;
  structure.showNothing(names.filter(Boolean).length === 0);
  library.switcher.selected = show ? 0 : 1;
  structure.switcher.selected = show ? 0 : 1;
  if (show) library.refresh();
  updateInsets();
}

// ---- Files ------------------------------------------------------------------------------------

// Where each file shown came from, by name, for Recent: { handle, root, path, where }.
const sources = new Map();

// Opens files from the browser's own picker, which gives handles Recent can read again, or else
// from the page's file input.
async function chooseFile(adding) {
  let picked;
  try {
    picked = await libraryStore.folders.pickFiles();
  } catch (error) {
    status.showFailure(error.message);
    return;
  }
  if (picked === undefined) {
    picker.dataset.adding = adding ? "1" : "0";
    picker.click();
    return;
  }
  if (!picked) return;
  for (const { file, handle } of picked) sources.set(file.name, { handle, where: file.name });
  await openFiles(picked.map((p) => p.file), adding);
}

// Asks for a folder and shows it in the Library, open.
async function connectFolder() {
  if (!libraryStore.canConnect) return;
  try {
    const id = await libraryStore.folders.connect();
    if (id === null || id === undefined) return;
    await showConnected([id]);
  } catch (error) {
    status.showFailure(`That folder could not be connected. ${error.message}`);
  }
}

async function showConnected(ids) {
  persistOnce(); // what is kept of a connected folder's files should outlast storage pressure
  await library.refresh();
  for (const id of ids) library.expand(id);
  // A folder just connected is shown, in the sidebar brought back if it was away.
  if (!phone && !panelOpen) setPanelOpen(true, true);
  showLibrary(true);
}

// A file from a connected folder.
async function openFromFolder(row, add) {
  try {
    const file = await libraryStore.folders.file(row.root, row.path);
    const handle = await libraryStore.folders.fileHandle?.(row.root, row.path).catch(() => null);
    sources.set(file.name, { handle, root: row.root, path: row.path,
                             where: `${library.folderName(row.root)}/${row.path}` });
    await openFiles([file], add);
  } catch (error) {
    status.showFailure(`${row.name} could not be read. ${error.message}`);
  }
}

// A recent file: from where it was, or as it was kept here.
async function reopenRecent(entry, add) {
  const got = await libraryStore.reopen(entry, library.readyFolders).catch(() => null);
  if (!got) {
    status.showFailure(`${entry.name} is no longer where it was.`);
    return;
  }
  sources.set(entry.name, { handle: entry.handle, root: entry.root, path: entry.path, where: entry.where });
  if (got.file) await openFiles([got.file], add);
  else if (got.cache) openCache(got.cache, entry.name, add, null, got.bytes ?? null);
}

// Puts what opened at the top of Recent. Kept imports of files that fall off are deleted, unless
// they are open, so what this browser keeps stays as Recent names.
async function rememberOpened(name) {
  // A check of extensions on a person's own phone leaves their Recent as it was; an embedded
  // viewer's model is its page's, not one the person opened.
  if (!name || embed || params.get("test") === "extensions") return;
  const source = sources.get(name) ?? {};
  const entry = { key: name, name, where: source.where ?? "Kept in this browser", openedAt: Date.now() };
  if (keys.has(name)) entry.cacheKey = keys.get(name);
  for (const field of ["handle", "root", "path"]) if (source[field]) entry[field] = source[field];
  try {
    const dropped = await libraryStore.remember(entry);
    // A check of the Library puts back the Recent it found, so what falls off keeps its import.
    const restored = params.get("test") === "library";
    for (const old of dropped) if (!restored && !names.includes(old.key)) await forgetKept(old.key);
  } catch {
    // Not remembered: the file is open all the same.
  }
  library.setOpen(openKeys());
  await library.refresh(); // shows it in Recent at once, as the Mac does
}

async function forgetRecent(key) {
  const entry = (await libraryStore.recent()).find((r) => r.key === key);
  await libraryStore.forget(key);
  if (!names.includes(key)) {
    await forgetKept(key);
    if (entry?.cacheKey) await forgetKeptKey(entry.cacheKey);
  }
}

// The Library's keys of what is shown: names, and paths in connected folders.
function openKeys() {
  const keys = [];
  for (const name of names.filter(Boolean)) {
    keys.push(name);
    const source = sources.get(name);
    if (source?.root) keys.push(keyOf(source.root, source.path));
  }
  return keys;
}

function forget() {
  names = [];
  paths = [];
  openSources.clear();
  besideLayers.reset();
  progress.clear();
  structure.reset();
  selection.element.hidden = true;
  library.setOpen([]);
  // The next file starts without a cut, as the engine does: the cuts go off, keeping where they
  // were placed.
  sectionCard.cuts.forEach((cut) => { cut.enabled = false; });
  sectionCard.show();
  sectionCard.element.hidden = true;
}

// Closes everything open: back to the Library and the invitation to open something. In the
// gallery the files close behind it, and it stays.
function closeFiles() {
  forget();
  closeCards();
  engine.close();
  shownFiles = [];
  protocolHooks?.closed();
  refreshMasthead();
  if (!galleryShown) showEmpty();
}

// `original` is the STL file it was imported from, or a URL that serves it, for triangle mode to
// read single triangles' corners from.
// `bytes` is the size of the file opened, where it isn't this cache file: describe gives it.
function openCache(source, name, add, original = null, bytes = undefined) {
  noteOpening(name, add, (again) => openCache(source, name, again, original, bytes));
  if (!add) forget();
  engine.open(source, name, { add, original, bytes });
}

// Models open, the first in place of what is shown unless adding; annotation layers, JSON
// documents, show over them, or over what is open.
async function openFiles(files, adding) {
  const models = files.filter((file) => !isLayerFile(file));
  for (const [index, file] of models.entries()) {
    const add = adding || index > 0;
    if (/\.geoblob$/i.test(file.name)) {
      openCache(file, file.name, add);
    } else if (/\.(step|stp|stl)$/i.test(file.name)) {
      await importFile(file, add);
    } else {
      status.showFailure(`${file.name} is not a STEP, STL or cache file.`);
    }
  }
  for (const file of files.filter(isLayerFile)) await showLayerFile(file);
}

// ---- Annotation layers ------------------------------------------------------------------------

// The largest layer a viewer reads (Docs/api/annotations-1.md).
const kLayerBytes = 16 << 20;
const isLayerFile = (file) => /\.json$/i.test(file.name);

// The models open from connected folders, whose layers beside them show.
const folderModels = () => names.filter(Boolean).map((name) => sources.get(name))
  .filter((source) => source?.root && source.path && library.readyFolders.has(source.root));

// Shows an annotation layer file over what is open. It goes on the file its model names, and
// resolves once that file's model is in; its report says how, or why it was refused.
async function showLayerFile(file) {
  if (names.length === 0) {
    status.showLayerFailure("Open a model first, then its annotation layer.");
    return;
  }
  if (file.size > kLayerBytes) {
    status.showLayerFailure(`${file.name} is larger than a layer can be (16 MB).`);
    return;
  }
  await besideLayers.showFile(file);
}

// A layer's report: a refusal is said.
function layerReported(message) {
  let report;
  try {
    report = JSON.parse(message);
  } catch {
    return;
  }
  if (typeof report?.refused === "string") {
    status.showLayerFailure(report.layer ? `The layer ${report.layer} was refused: ${report.refused}`
                                         : report.refused);
  }
}

// ---- Importing --------------------------------------------------------------------------------

// The importer runs in a worker, with its own pool of OCCT workers, one file at a time. Phones
// get two OCCT workers, as P2 measured best; desktops one per core, less two for the page. What is
// opened goes through the importers' live lane: one at a time, in the order asked, and a file being
// opened cancels a refinement running; the gallery's imports have a lane of their own.
let importer = null;
const importers = new Importers({ shared: phone });
let importing = Promise.resolve(); // the latest file asked for, for the scripted checks
let nextJob = 1;
const stepSources = new Map(); // STEP files imported this visit, by name, for refinement
// The files open, by name, where they can be read again: a file (on disk, or as the phone's shell
// gave it), or the launcher's URL for one it served. For files.read.
const openSources = new Map();
const keys = new Map(); // names of files imported this visit, to their kept imports' keys
const importWorkers = phone ? 2 : Math.max(2, Math.min(12, (navigator.hardwareConcurrency ?? 4) - 2));

// Where a file came from, for its kept import's key: a connected folder's name and its path there,
// or "file" and its name for one opened on its own.
function originOf(file) {
  const source = sources.get(file.name);
  return source?.root ? { source: library.folderName(source.root) || source.root, path: source.path }
                      : { source: "file", path: file.name };
}

async function keyFor(file, origin = originOf(file)) {
  return keptKeyOf({ ...origin, size: file.size, modified: file.lastModified, version: engine.cacheVersion,
                     revision: meshRevisionOf(file.name) });
}

// Keeps what is kept within its budget, sparing what is open, after an import adds to it.
function evictKept() {
  const open = new Set(names.map((name) => keys.get(name)).filter(Boolean));
  evictImports(open).catch(() => {});
}

// What importing an STL file takes at its peak. A binary file, read in pieces, is never held
// whole, and the importer's heap stays under 300 MB and 115 bytes a triangle: 0.46 GB for 2
// million, 0.87 GB for 5 and 1.27-1.37 GB for 10. Any other is read whole, and is reckoned as it
// was measured before: 250 bytes a triangle, with the file. A phone stops a page well before 2 GB,
// so there a file that would pass about 1.2 GB is refused, with a way forward, rather than lost
// midway.
function stlImportBytes(file) {
  const triangles = (file.size - 84) / 50;
  if (Number.isInteger(triangles) && triangles > 0) return 300 * 1024 ** 2 + triangles * 115;
  return file.size + Math.max(0, triangles) * 250;
}
const kPhoneImportBudget = 1.2 * 1024 ** 3;

// `original` is where the file can be read again: itself, on disk, or for one fetched into memory
// the URL it came from, or nothing. `origin` is where it came from, for its kept import's key.
function importFile(file, add, original = file, origin = originOf(file)) {
  noteOpening(file.name, add, (again) => importFile(file, again, original, origin));
  if (!/\.stl$/i.test(file.name)) stepSources.set(file.name, file);
  if (!add) openSources.clear();
  if (original) openSources.set(file.name, original);
  importing = importers.live(`open-${nextJob++}`, async (signal) => {
    const key = await keyFor(file, origin);
    keys.set(file.name, key);
    // Kept before by key, or by name before keys were kept.
    const cached = (await keptImport(key, engine.cacheVersion))?.blob ?? await cachedImport(file);
    const stl = /\.stl$/i.test(file.name);
    if (cached) {
      openCache(cached, file.name, add, stl ? original : null, file.size);
      return { type: "cached" };
    }
    if (phone && /\.stl$/i.test(file.name) && stlImportBytes(file) > kPhoneImportBudget) {
      const message = `${file.name} is too large to import on a phone. Import it on a computer, ` +
                      "then open its cache file here.";
      status.showFailure(message);
      return { type: "failed", message };
    }
    // STEP files go to the long-lived importer, whose OCCT pool stays warm; an STL file to one
    // of its own, ended afterwards, which frees its threads and memory.
    const worker = stl ? new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" })
                       : (importer ??= new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" }));
    // A STEP file's document opens at once and fills as its segments are written, as on the Mac;
    // an STL file's single segment comes at the end, so it opens from the library when done.
    let token = null, document = -1, shown = false;
    if (!stl) {
      if (!add) forget();
      token = await engine.openImport(file.name, { add, bytes: file.size });
      document = names.length - 1;
    }
    status.showImporting(file.name, 0, 0);
    const result = await new Promise((resolve) => {
      worker.onmessage = ({ data }) => {
        if (data.type === "segment") {
          if (token !== null && engine.importSegment(token, data.bytes, data.offset) && !shown) {
            shown = true; // something to look at: the progress moves to the masthead
            status.hide();
          }
        } else if (data.type === "progress") {
          if (shown) {
            if (progress.has(document)) progress.set(document, data.total > 0 ? data.done / data.total : 0);
            refreshMasthead();
          } else {
            status.showImporting(file.name, data.done, data.total);
          }
        } else {
          resolve(data);
        }
      };
      worker.onerror = (event) => resolve({ type: "failed", message: event.message ?? "The importer failed." });
      signal.addEventListener("abort", () => worker.postMessage({ type: "cancel" }));
      // A file in a connected folder can be read from there again, so its source is not kept.
      const fromFolder = Boolean(sources.get(file.name)?.root);
      worker.postMessage({ type: "import", file, kind: stl ? "stl" : "step", name: file.name, key,
                           keepSource: !stl && !fromFolder, workers: importWorkers, threads: stl,
                           progressive: !stl });
    });
    if (stl) worker.terminate();
    lastImport = result;
    if (result.type !== "done") {
      if (token !== null) engine.finishImport(token, result.message);
      else status.showFailure(result.message);
      return result;
    }
    if (token !== null) {
      engine.finishImport(token, null, result.sourceHash ?? null);
      // Read again for the faces an annotation layer names.
      engine.keepImported(token, async () => (await keptImport(key))?.blob ?? null);
    } else {
      openCache((await keptImport(key))?.blob, file.name, add, original, file.size);
    }
    evictKept();
    return result;
  });
  return importing;
}

// ---- Refinement --------------------------------------------------------------------------------

// The engine asks for finer geometry where the settled view is close, as on the Mac: the STEP
// file's definitions it names are imported again at a finer level, and their segments join the
// document. The file is the one imported this visit, the one in its connected folder, or the one
// the library kept beside its cache. Refinements wait their turn behind files being opened, in the
// same worker and its warm OCCT pool, and one running is cancelled for a file being opened.
let refinement = null;

// A STEP file's source again, for refining: from this visit, its folder, or what was kept.
async function sourceFor(name) {
  const visit = stepSources.get(name);
  if (visit) return visit;
  const where = sources.get(name);
  if (where?.root && library.readyFolders.has(where.root)) {
    const file = await libraryStore.folders.file(where.root, where.path).catch(() => null);
    if (file) return file;
  }
  const key = keys.get(name);
  return (key ? await keptSourceOf(key) : null) ?? await keptSource(name);
}

function refineDocument(token, name, level, definitions) {
  const job = { cancelled: false, id: `refine-${nextJob++}` };
  refinement = job;
  const asked = performance.now();
  importers.live(job.id, async (signal) => {
    let ok = false;
    const started = performance.now();
    let note = "";
    let made = null, segments = 0, refused = 0;
    signal.addEventListener("abort", () => {
      job.cancelled = true;
      importer?.postMessage({ type: "cancel" });
    });
    try {
      const file = job.cancelled ? null : await sourceFor(name);
      if (!file || job.cancelled) return;
      importer ??= new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" });
      const result = await new Promise((resolve) => {
        importer.onmessage = ({ data }) => {
          if (data.type === "segment") {
            segments += 1;
            if (!job.cancelled && !engine.refineSegment(token, data.bytes)) refused += 1;
          } else if (data.type !== "progress") {
            resolve(data);
          }
        };
        importer.onerror = (event) => resolve({ type: "failed", message: event.message });
        importer.postMessage({ type: "refine", file, level, definitions, workers: importWorkers });
      });
      ok = result.type === "done";
      note = result.message ?? "";
      if (ok) {
        made = { triangles: result.triangles, failedFaces: result.failedFaces,
                 coarserFaces: result.coarserFaces, crashedWorkers: result.crashedWorkers };
      }
      // The view keeps the geometry it has, so a failure is only worth a note for diagnosing.
      if (!ok && !job.cancelled) console.warn(`Refining ${name} to level ${level} failed: ${result.message}`);
    } finally {
      refinements.push({ name, level, definitions: definitions.length, waitedMs: Math.round(started - asked),
                         ms: Math.round(performance.now() - started), ok, cancelled: job.cancelled, note,
                         made, segments, refused });
      if (!job.cancelled) engine.finishRefinement(token, ok);
      if (refinement === job) refinement = null;
    }
  }, { band: "visible" });
}

// Each refinement job, as the scripted check reports them.
const refinements = [];

function cancelRefinement() {
  if (!refinement) return;
  refinement.cancelled = true;
  importers.cancel(refinement.id);
}

let lastImport = null;
let importStarted = 0;

// Dropping files: holding ⌘ adds them to what is shown.
let dragDepth = 0;
// Embedded, nothing opens from a drop, and the browser doesn't open the file in the view's place.
addEventListener("dragenter", (e) => {
  if (embed || ![...e.dataTransfer.types].includes("Files")) return;
  e.preventDefault();
  dragDepth += 1;
  dropZone.element.hidden = false;
});
addEventListener("dragover", (e) => {
  e.preventDefault();
  if (embed) e.dataTransfer.dropEffect = "none";
});
addEventListener("dragleave", () => {
  dragDepth = Math.max(0, dragDepth - 1);
  if (dragDepth === 0) dropZone.element.hidden = true;
});
// Files open; folders connect. The drop's items are read at once, as browsers require.
addEventListener("drop", async (e) => {
  e.preventDefault();
  if (embed) return;
  dragDepth = 0;
  dropZone.element.hidden = true;
  const add = e.metaKey || e.ctrlKey;
  const { files, connected } = await libraryStore.adopt(e.dataTransfer);
  if (connected.length > 0) await showConnected(connected);
  for (const { file, handle } of files) if (handle) sources.set(file.name, { handle, where: file.name });
  if (files.length > 0) await openFiles(files.map((f) => f.file), add);
});

// ---- Links -------------------------------------------------------------------------------------

// A link opens a model, and annotation layers over it, from the page's own site alone:
//   import=<path>   a STEP or STL file, imported as a file the person opened would be
//   model=<path>    a cache file, <path>.geoblob
//   layer=<path>    an annotation layer, shown over the model once it is in, as a layer file opened
//                   with it shows; repeated for more than one
//   focus=<id>      an item of those layers, focused as choosing it in their list focuses it
//   card=folded     its card folded to its head, as its fold control folds it (above, any link)
// Each path is read as a link from the fixtures folder: relative to it, or from the site's root
// with a leading /. The folder is fixtures/ beside the page, where the build serves its fixtures,
// unless fixtures= names another, as the iOS shell's checks name /spike/fixtures/. A path that
// leads to another site opens nothing, and nothing is asked of that site.
const model = params.get("model") ?? params.get("import");
const fixtures = params.get("fixtures") ?? "fixtures/";
const linkLayers = params.getAll("layer");
const linkFocus = params.get("focus");

// Whether `url` is on the page's own site.
const ownSite = (url) => url?.protocol === location.protocol && url?.host === location.host;

/// The address of a file a link names, a model or (`what`) a layer, on the page's own site; throws
/// for one elsewhere.
function fixtureAt(path, what = "model") {
  let url = null;
  try { url = new URL(path, new URL(fixtures, location.href)); } catch { /* refused below */ }
  if (!ownSite(url)) {
    throw new Error(`This link names a ${what} on another site: GeometryView opens a link's ${what}s from its own ` +
                    "site alone.");
  }
  return url.href;
}

// A file a link names, at `at` on the page's own site, as a file named `name`, dated as the site
// dates it. One the site sends on to another site isn't asked for there; a layer the site says is
// past 16 MB isn't read.
async function fetchLinked(at, name, what = "model") {
  let response;
  try {
    response = await fetch(at, { mode: "same-origin" });
  } catch {
    throw new Error(`${name} could not be read from this site.`);
  }
  if (!ownSite(new URL(response.url || at))) {
    throw new Error(`This link names a ${what} on another site: GeometryView opens a link's ${what}s from its own ` +
                    "site alone.");
  }
  if (!response.ok) throw new Error(`${name} could not be read: the site answered ${response.status}.`);
  if (what === "layer" && Number(response.headers.get("Content-Length")) > kLayerBytes) {
    response.body?.cancel().catch(() => {});
    throw new Error(`${name} is larger than a layer can be (16 MB).`);
  }
  const modified = Date.parse(response.headers.get("Last-Modified") ?? "");
  return new File([await response.blob()], name, { lastModified: Number.isFinite(modified) ? modified : 1 });
}

// A file a link opened, by its address and its contents, for its kept import's key: one changed
// on the site is imported again, though its name and size stay the same. Read 8 MB at a time, so a
// large file isn't held twice.
async function linkOrigin(at, file) {
  const kPiece = 8 << 20;
  const pieces = new Uint8Array(Math.ceil(file.size / kPiece) * 32);
  for (let from = 0, n = 0; from < file.size; from += kPiece, n += 1) {
    const piece = await file.slice(from, from + kPiece).arrayBuffer();
    pieces.set(new Uint8Array(await crypto.subtle.digest("SHA-256", piece)), n * 32);
  }
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", pieces));
  const hex = [...digest.subarray(0, 16)].map((b) => b.toString(16).padStart(2, "0")).join("");
  return { source: "link", path: `${at}#${hex}` };
}

// The last part of a path, for a file's name.
function lastPart(path) {
  const last = new URL(path).pathname.split("/").pop() || "file";
  try {
    return decodeURIComponent(last);
  } catch {
    return last; // not percent-encoded text: as it is
  }
}

// Forgets what was kept of a file a link imported before, as `fresh` asks, so it imports again:
// its own kept import, one kept by name alone before links kept by contents, and an older one by
// its name only if that was the link's too. A file of the same name the person opened keeps its own.
async function forgetFixture(file, origin) {
  await forgetKeptKey(await keyFor(file, origin));
  await forgetKeptKey(await keyFor(file, { source: "file", path: file.name }));
  if (await cachedImport(file)) await forgetKept(file.name);
}

// Opens a model with `start`, which gives its import's result, or null for a cache file; then, once
// it is in, shows `layers` ([{ at, name }]) over it and focuses `focus`.
async function openWithLayers(start, layers, focus) {
  if (layers.length === 0 && !focus) return start();
  const ready = waitFor(Events.SceneReady);
  const result = await start();
  if (result?.type === "failed") return result;
  const event = await ready;
  if (event.kind !== Events.Failed) await showLinkedLayers(layers, focus);
  return result;
}

// Shows layers a link names, in order, each as a layer file opened with its model shows, or why
// one isn't ({ refused }); then focuses the item `focus` names, in the first of them that has it,
// once its report has come.
async function showLinkedLayers(layers, focus) {
  const reports = new Map(); // a layer's id to its report, as they come
  const hear = (event) => {
    if (event.kind !== Events.Annotations) return;
    try {
      const report = JSON.parse(event.message);
      if (typeof report?.layer === "string") reports.set(report.layer, report);
    } catch {
      // not a report
    }
  };
  listeners.add(hear);
  try {
    const shown = []; // { id, items }
    for (const { at, name, refused } of layers) {
      if (refused) {
        status.showLayerFailure(refused);
        continue;
      }
      let file;
      try {
        file = await fetchLinked(at, name, "layer");
      } catch (error) {
        status.showLayerFailure(error.message);
        continue;
      }
      if (file.size > kLayerBytes) {
        status.showLayerFailure(`${name} is larger than a layer can be (16 MB).`);
        continue;
      }
      const id = await besideLayers.showFile(file, `\n${at}`);
      let items = [];
      try {
        items = JSON.parse(await file.text())?.items ?? [];
      } catch {
        // the engine says what is wrong with it
      }
      if (id) shown.push({ id, items: Array.isArray(items) ? items : [] });
    }
    if (!focus) return;
    const holder = shown.find(({ items }) => items.some((item) => item?.id === focus));
    if (!holder) {
      status.showLayerFailure(`No layer this link names has an item ${focus}.`);
      return;
    }
    // Its targets resolve once the faces they name are read: up to 15 seconds for a large file.
    for (let waited = 0; !reports.has(holder.id) && waited < 15_000; waited += 50) await sleep(50);
    if (typeof reports.get(holder.id)?.refused === "string") return; // said already
    const focusedNow = waitFor(Events.FocusChanged);
    engine.focus(holder.id, focus);
    const event = await Promise.race([focusedNow, sleep(2000).then(() => null)]);
    if (!event?.message) status.showLayerFailure(`The item ${focus} could not be focused.`);
  } finally {
    listeners.delete(hear);
  }
}

// The layers this link names, where they are, or why one isn't read: said once the model is in.
const linkedLayers = linkLayers.map((path) => {
  try {
    const at = fixtureAt(path, "layer");
    return { at, name: lastPart(at) };
  } catch (error) {
    return { refused: error.message };
  }
});
// Layers and a focus with nothing to show them over: said, rather than nothing.
if ((linkedLayers.length > 0 || linkFocus) && !model && !params.has("sample")) {
  status.showLayerFailure("This link names a layer but no model: name the model too, with import=.");
}

try {
  if (params.has("import")) {
    // A file imported as a dropped file would be: import=step/ple120.step.
    const at = fixtureAt(params.get("import"));
    const file = await fetchLinked(at, lastPart(at));
    const origin = await linkOrigin(at, file);
    if (params.has("fresh")) await forgetFixture(file, origin);
    importStarted = performance.now();
    openWithLayers(() => importFile(file, false, at, origin), linkedLayers, linkFocus);
  } else if (model) {
    const at = fixtureAt(`${model}.geoblob`);
    openWithLayers(() => { openCache(at, `${model}.geoblob`, false); return null; }, linkedLayers, linkFocus);
  }
} catch (error) {
  status.showFailure(error.message);
}

// ---- Samples ---------------------------------------------------------------------------------

// A hosted copy carries models to try, listed in samples/index.json beside the page. Served by the
// launcher or the iOS shell there are none, and nothing is offered.
const samples = fetch("samples/index.json")
  .then((response) => (response.ok ? response.json() : { samples: [] }))
  .then((index) => index.samples ?? [], () => []);
samples.then((list) => status.setSamples(list, (sample) => openSample(sample)));

// Downloads a sample, saying how far it has got, then opens it as a file the person chose, with
// the layers its entry lists over it, and `layers` and `focus` a link adds.
async function openSample(sample, { layers = [], focus = null } = {}) {
  let own = [];
  try {
    const folder = new URL("samples/", location.href);
    own = (Array.isArray(sample.layers) ? sample.layers : []).map((path) => {
      const url = new URL(String(path), folder);
      return ownSite(url) ? { at: url.href, name: lastPart(url.href) }
                          : { refused: `The sample ${sample.name} names a layer on another site.` };
    });
  } catch {
    own = [{ refused: `The sample ${sample.name} names a layer that isn't a path.` }];
  }
  try {
    const at = new URL(`samples/${sample.file}`, location.href).href;
    const response = await fetch(at);
    if (!response.ok) throw new Error(`the server answered ${response.status}`);
    // The index's size, since a compressed response's length is not the file's.
    const total = sample.size || Number(response.headers.get("Content-Length"));
    const chunks = [];
    let done = 0, shown = 0;
    for (const reader = response.body.getReader(); ;) {
      const { value, done: finished } = await reader.read();
      if (finished) break;
      chunks.push(value);
      done += value.byteLength;
      if (performance.now() - shown > 100) {
        status.showDownloading(sample.file, done, total);
        shown = performance.now();
      }
    }
    const file = new File(chunks, sample.file, { lastModified: 1 });
    const origin = await linkOrigin(at, file);
    await openWithLayers(() => importFile(file, false, null, origin), [...own, ...layers], focus);
  } catch (error) {
    status.showFailure(`${sample.name} could not be downloaded: ${error.message}.`);
  }
}

if (params.has("sample")) {
  const sample = (await samples).find((each) => each.id === params.get("sample"));
  if (sample) openSample(sample, { layers: linkedLayers, focus: linkFocus });
  else status.showFailure(`This site has no sample ${params.get("sample")}.`);
}

// In the iOS shell: documents the person opens from Files or the share sheet arrive here.
window.geometryViewShell = {
  async open(url, name, lastModified) {
    if (/\.geoblob$/i.test(name)) {
      openCache(url, name, false);
      return;
    }
    status.showLoading(name);
    const response = await fetch(url);
    if (!response.ok) {
      status.showFailure(`${name} could not be read.`);
      return;
    }
    await importFile(new File([await response.blob()], name, { lastModified }), false, url);
  },
};
window.webkit?.messageHandlers?.shell?.postMessage({ ready: true });

// Opened by the launcher: take the AI app's requests.
let handlers = null;
let launcherBridge = null;
if (launcherToken) {
  const { connectBridge } = await import("./bridge.js");
  handlers = bridgeHandlers();
  const bridge = connectBridge(launcherToken, handlers, { left: programsLeft });
  launcherBridge = bridge;
  sendProtocolEvent = (event, params) => bridge.emit(event, params);
}

// The launcher's programs went with it: what they showed goes too. Their layers, which nothing is
// left to clear, and which the next launcher's sessions, numbered from 1 again, would take for
// their own; their drawings, appearances, views and HTML panels, which go with a session.
function programsLeft() {
  for (const { id } of shownLayers.layers) if (/^c\d+:/.test(id)) engine.clearAnnotations(id);
  for (const owner of programOwners) {
    engine.clearDrawings(owner, "");
    engine.clearAppearances(owner, "");
    engine.present(owner, "clear", {});
  }
  programOwners.clear();
  htmlPanels.clear();
}

// The Extensions page (extensions-page.js): the launcher's packages and catalogues where it opened
// this page, else the page's own, kept in this browser (extensions-store.js). Loaded when first
// opened.
let extensionsPage = null;
const pageManifests = new Map(); // the page's own packages, enabled, by id: their manifests
async function theExtensionsPage() {
  if (!extensionsPage) {
    const { ExtensionsPage } = await import("./extensions-page.js");
    const backend = launcherBridge ? { call: (method, params) => launcherBridge.call(method, params) }
      : await (await import("./extensions-store.js")).pageBackend({ version: engine.version, onChange: () => runPagePackages() });
    extensionsPage = new ExtensionsPage({ backend, onClose: () => canvas.focus() });
    document.body.append(extensionsPage.element);
  }
  return extensionsPage;
}
async function openExtensionsPage(tab) {
  (await theExtensionsPage()).open(tab);
}

// Extensions inside the viewer (extensions.js): their sessions are the launcher's, on a page it
// opened, else the page's own hub's, made with the first. Nothing is loaded until one runs, and
// in safe mode (`?safe`) none does. Their ways in (packages, the Extensions page) come with ADR
// 0023's milestones X7 and X8; until then the host is reached as `geometryViewExtensions`.
{
  let host = null;
  const hostOf = async () => {
    if (host) return host;
    const { ExtensionHost, handlersRequest, launcherConnection, pageHub } = await import("./extensions.js");
    let connect;
    if (launcherToken) {
      connect = launcherConnection(launcherToken);
    } else {
      handlers ??= bridgeHandlers();
      const store = () => import("./extensions-store.js");
      connect = await pageHub({
        request: handlersRequest(handlers), version: engine.version, events: (send) => { sendProtocolEvent = send; },
        // The iPhone's shell says so: the capability report names the surface.
        kind: window.webkit?.messageHandlers?.shell ? "iphone" : "browser",
        // The packages this page keeps itself, by their manifests, read as it changes them.
        packages: {
          of: (id) => (pageManifests.has(id) ? { id, manifest: pageManifests.get(id) } : null),
          read: async (id, path) => (await store()).readFile(id, path),
        },
        storage: { read: async (id) => (await store()).storage.read(id),
                   write: async (id, values) => (await store()).storage.write(id, values) },
      });
    }
    host = new ExtensionHost({ connect, safe: params.has("safe"),
                               onStopped: (name, why) => status.showExtensionStopped(name, why) });
    return host;
  };
  window.geometryViewExtensions = {
    start: async (extension) => (await hostOf()).start(extension),
    stop: async (id) => (await hostOf()).stop(id),
    list: () => host?.list() ?? [],
    // The person's packages' styles (ADR 0023, decision 2): `[{ key, json }]`, read by the engine;
    // the look drawn in one is drawn again, or in its base if it went.
    styles: (styles) => {
      setExtensionStyles(styles.filter((s) => typeof s?.key === "string" && typeof s?.json === "string")
        .map((s) => ({ ...s, facts: engine.readStyle(s.json) })));
      lookCard.stylesChanged();
      applyLook(look, { remember: false });
    },
    // The person's packages, as the launcher runs them in this page (ADR 0023, decision 7).
    run: async (packages) => {
      if (packages.length === 0 && !host) return; // none here, and none to stop
      await (await hostOf()).run(packages);
    },
  };
  // Without a launcher, the packages this page keeps itself run, once there are some.
  if (!launcherToken && !embed && !params.has("safe") && !params.has("test")) {
    const { anyInstalled } = await import("./extensions-store.js");
    if (anyInstalled()) runPagePackages().catch((error) => console.warn("Extensions:", error.message));
  }
}

// The page's own packages (extensions-store.js), run and listed as they are now.
async function runPagePackages() {
  const store = await import("./extensions-store.js");
  const now = await store.manifests();
  pageManifests.clear();
  for (const [id, manifest] of now) pageManifests.set(id, manifest);
  const { packages, styles } = await store.running();
  window.geometryViewExtensions.styles(styles);
  await window.geometryViewExtensions.run(packages);
}

// A link to an extension, `?extension=<id>`, as the hosted site's gallery gives one: the
// Extensions page, on its entry in the person's catalogues, where they install it or don't. Not
// where the viewer is embedded, which has no Extensions page.
if (!embed && /^[a-z0-9-]+(\.[a-z0-9-]+){1,7}$/.test(params.get("extension") ?? "")) {
  theExtensionsPage().then((page) => page.show(params.get("extension")))
    .catch((error) => console.warn("Extensions:", error.message));
}

// The scripted checks (self-tests.js), run once the page is up, only when asked for.
selfTests?.then((checks) => checks.runCheck(params.get("test")));

// ---- The launcher's bridge ---------------------------------------------------------------------

// What the AI app's tools ask of the page, when the launcher opened it. Each answers with plain
// data; a picture comes back as a PNG in base64.
function bridgeHandlers() {
  const kinds = ["assembly", "part", "body"];
  let isolatedByRequest = false;

  const describe = () => {
    const info = engine.sceneInfo();
    let assemblies = 0, parts = 0, bodies = 0;
    for (const d of structure.tree.documents) {
      if (!d.model) continue;
      for (const n of d.model) {
        if (n.kind === NodeKinds.Assembly) assemblies += 1;
        else if (n.kind === NodeKinds.Part) parts += 1;
      }
      bodies += d.model.reduce((most, n) => Math.max(most, n.occurrenceEnd), 0);
    }
    return { names: names.filter(Boolean), assemblies, parts, bodies, faces: info.faces,
             triangles: info.triangles, min: info.min, max: info.max };
  };

  // A style and colours, as the look card numbers them; either may be left as it is.
  const restyle = (style, colour) => {
    if (style === undefined && colour === undefined) return;
    const next = Object.assign(new Look(), look);
    if (style !== undefined) next.choose(style);
    if (colour !== undefined) next.colour = colour;
    look = next;
    lookCard.show(next);
    engine.setLook(next.engineLook);
    protocolHooks?.styled();
  };

  // Shows alone the parts and assemblies whose names contain one of `isolate`, framed, after
  // undoing what an earlier request isolated. Returns how many it found. Only the outermost of
  // nested matches is selected: "rotor" finds the rotor assembly and its rotor_core, and selecting
  // the core again, inside the selected assembly, would take it out.
  const showAlone = (isolate) => {
    if (isolate.length > 0 || isolatedByRequest) engine.perform(Actions.ShowAll);
    isolatedByRequest = false;
    if (isolate.length === 0) return 0;
    const wanted = isolate.map((n) => n.toLowerCase());
    engine.perform(Actions.ClearSelection);
    let found = 0;
    structure.tree.documents.forEach((d, document) => {
      let insideMatch = 0; // nodes before this one are inside the last match
      d.model?.forEach((n, node) => {
        if (node < insideMatch || n.kind === NodeKinds.Body) return;
        if (wanted.some((w) => n.name.toLowerCase().includes(w))) {
          engine.selectNode(document, node, true);
          found += 1;
          insideMatch = n.end;
        }
      });
    });
    if (found === 0) throw new Error(`No part's name contains ${isolate.join(" or ")}.`);
    engine.perform(Actions.Isolate);
    engine.perform(Actions.ClearSelection);
    isolatedByRequest = true;
    return found;
  };

  const toBase64 = (bytes) => {
    let text = "";
    for (let at = 0; at < bytes.length; at += 0x8000) text += String.fromCharCode(...bytes.subarray(at, at + 0x8000));
    return btoa(text);
  };

  // Shows a layer, given as its text, and answers with its report once it is resolved.
  const showLayer = async (text) => {
    if (typeof text !== "string") throw new Error("An annotation layer is sent as its text.");
    let id;
    try {
      id = JSON.parse(text)?.id;
    } catch {
      // refused, without an id
    }
    const reported = waitForReport(id);
    engine.setAnnotations(text);
    const event = await reported;
    if (event.kind === Events.Failed) throw new Error(event.message);
    return JSON.parse(event.message);
  };

  // Shows a layer if one is given, then focuses an item of it in a context, once the item is
  // known to be there. Answers with the layer's report.
  // The layer is the AI app's, as a file's is: an id in a program's form, c1:…, shows as the
  // file's own (uniqueId), so no program's layer replaces it.
  const showFocused = async ({ annotations: given, focus, context = "quiet", place = 0 }) => {
    if (focus && given === undefined) throw new Error("A focus needs an annotation layer.");
    if (!["quiet", "glass", "hidden"].includes(context)) {
      throw new Error("The context is quiet, glass or hidden.");
    }
    let annotations = given;
    try {
      const layer = JSON.parse(given);
      const id = typeof layer?.id === "string" ? uniqueId(layer.id, new Set()) : null;
      if (id !== null && id !== layer.id) annotations = JSON.stringify({ ...layer, id });
    } catch {
      // not a layer: the engine says why
    }
    const report = annotations === undefined ? undefined : await showLayer(annotations);
    if (focus) {
      const layer = JSON.parse(annotations);
      if (!layer.items?.some?.((item) => item?.id === focus)) {
        throw new Error(`The annotation layer has no item ${focus}.`);
      }
      engine.setFocusContext(context);
      structure.context = kFocusContexts.indexOf(context); // shown, not remembered
      const focused = waitFor(Events.FocusChanged);
      engine.focus(layer.id, focus);
      const event = await Promise.race([focused, sleep(2000).then(() => null)]);
      if (event?.kind === Events.Failed) throw new Error(event.message);
      if (!event?.message) throw new Error(`The annotation layer has no item ${focus}.`);
      if (place) {
        if (!Number.isInteger(place) || place < 0) throw new Error("A place is a whole number, from 1.");
        const placed = waitFor(Events.FocusChanged);
        engine.focusPlace(place);
        const at = await Promise.race([placed, sleep(2000).then(() => null)]);
        if (!at?.message || JSON.parse(at.message).place !== place) {
          throw new Error(`The item ${focus} has no place ${place}.`);
        }
      }
    } else if (place) {
      throw new Error("A place is one of the focused item's: name the item too.");
    }
    return report;
  };

  const own = {
    async open({ url, name, add = false, lastModified, path }) {
      const ready = waitFor(Events.SceneReady);
      if (typeof path === "string") launcherPaths.set(name, path);
      if (/\.geoblob$/i.test(name)) {
        openCache(url, name, add);
      } else {
        const response = await fetch(url);
        if (!response.ok) throw new Error(`The launcher could not serve ${name}.`);
        const file = new File([await response.blob()], name, { lastModified: lastModified ?? Date.now() });
        const result = await importFile(file, add, url);
        if (result.type === "failed") throw new Error(result.message);
      }
      const event = await ready;
      if (event.kind === Events.Failed) throw new Error(event.message);
      isolatedByRequest = false;
      return describe();
    },

    async describe() {
      if (names.length === 0) throw new Error("Nothing is open in the viewer.");
      return describe();
    },

    // Shows an annotation layer, given as its text, and answers with its report: how its targets
    // resolved, or why it was refused. The file it goes on has finished opening by now, so the
    // report comes at once.
    async annotations({ text }) {
      return showLayer(text);
    },

    async structure({ document = 0 }) {
      const model = engine.model(document);
      if (!model) throw new Error("Nothing is open in the viewer.");
      // As gcli tree gives it: the file's id for what placed each node, where the file has ids.
      const ids = engine.modelIds(document).nodes;
      return model.map((n) => ({ parent: n.parent, kind: kinds[n.kind] ?? "body", name: n.name,
                                 bodies: [n.firstOccurrence, n.occurrenceEnd],
                                 ...(ids ? { sourceId: n.sourceId } : {}) }));
    },

    // A picture as the AI app asked: a direction, a style and colours, parts shown alone, and
    // cuts. The viewer shows it too, so the person sees what the AI looked at.
    // Some parts shown alone, and a style and colours, and the triangles if asked, as the AI app
    // asked: the view stays the person's to turn.
    // With a layer, an item of it focused, as the person would focus it.
    async show({ style, colour, isolate = [], triangles, annotations, focus, context, place }) {
      if (names.length === 0) throw new Error("Nothing is open in the viewer.");
      restyle(style, colour);
      if (triangles !== undefined) setTriangles(Boolean(triangles));
      const isolated = showAlone(isolate);
      const report = await showFocused({ annotations, focus, context, place });
      return { ...describe(), isolated, ...(report ? { annotations: report } : {}) };
    },

    // With a layer, an item of it focused, as the live view focuses it: framed from its view, cut
    // by its section unless the picture cuts, and the rest in a context. Section planes at any
    // angle, in millimetres, replace the axis cuts.
    async render({ azimuth = 35, elevation = 25, perspective: persp = false, style, colour,
                   isolate = [], section = [], triangles = false, width = 1200, height = 800,
                   annotations, focus, context = "quiet", place = 0, planes = [] }) {
      if (names.length === 0) throw new Error("Nothing is open in the viewer.");
      // A focus from before, an earlier picture's or the person's, would frame and cut this one.
      // Leaving it brings back their camera and section, which this picture then sets.
      if (focused) engine.perform(Actions.LeaveFocus);
      restyle(style, colour);
      setTriangles(Boolean(triangles));

      sectionCard.cuts.forEach((cut) => { cut.enabled = false; });
      for (const cut of section) {
        const axis = "xyz".indexOf(cut.axis);
        if (axis >= 0) Object.assign(sectionCard.cuts[axis], { enabled: true, position: cut.at, flip: Boolean(cut.flip) });
      }
      sectionCard.show();
      engine.setSection(sectionCard.cuts);
      if (planes.length > 0) engine.setSectionPlanes(planes);

      showAlone(isolate);

      perspective = persp;
      toolbar.projection.selected = persp ? 1 : 0;
      engine.setView(azimuth, elevation, persp);
      const report = await showFocused({ annotations, focus, context, place });
      if (focus) {
        // A cut of the picture's own replaces the item's, as one the person sets does.
        if (planes.length > 0) engine.setSectionPlanes(planes);
        else if (section.length > 0) engine.setSection(sectionCard.cuts);
        engine.settleCamera();
      }
      const image = await engine.snapshot();
      if (!image) {
        const reason = engine.lastError();
        throw new Error(`The viewer could not draw a picture.${reason ? ` ${reason}` : ""}`);
      }

      // The part of the view the cards leave clear, fitted into the size asked for.
      const scale = engine.scale;
      const x = Math.round(insets.left * scale), y = Math.round(insets.top * scale);
      const w = image.width - x - Math.round(insets.right * scale);
      const h = image.height - y - Math.round(insets.bottom * scale);
      const whole = new OffscreenCanvas(image.width, image.height);
      whole.getContext("2d").putImageData(
          new ImageData(new Uint8ClampedArray(image.pixels.buffer), image.width, image.height), 0, 0);
      const picture = new OffscreenCanvas(width, height);
      const sheet = picture.getContext("2d");
      // Letterboxed with the picture's own background, from its corner.
      const corner = (y * image.width + x) * 4;
      sheet.fillStyle = `rgb(${image.pixels[corner]}, ${image.pixels[corner + 1]}, ${image.pixels[corner + 2]})`;
      sheet.fillRect(0, 0, width, height);
      const fit = Math.min(width / w, height / h);
      sheet.drawImage(whole, x, y, w, h, (width - w * fit) / 2, (height - h * fit) / 2, w * fit, h * fit);
      const drawn = new Uint8Array(await (await picture.convertToBlob({ type: "image/png" })).arrayBuffer());
      const png = engine.tagPicture(drawn);
      return { png: toBase64(png), width, height, ...(report ? { annotations: report } : {}) };
    },
  };
  return { ...own, ...protocolHandlers(own) };

  // ---- The GeometryView protocol (Docs/api/protocol-1.md), as the launcher passes it on ----

  function protocolHandlers(own) {
    // A tree node's address: the file's ids from the root, where the file has them.
    const pathOf = (document, node) => {
      const model = engine.model(document);
      if (!model || !engine.modelIds(document).nodes) return null;
      const path = [];
      for (let n = node; n >= 0 && n < model.length; n = model[n].parent) path.unshift(`#${model[n].sourceId}`);
      return path;
    };
    const placed = (document, node) => ({ document, node, name: engine.model(document)?.[node]?.name ?? "",
                                          path: pathOf(document, node) });
    const notOpen = () => Object.assign(new Error("No model is open."), { code: -32004 });
    const finite = (v) => Array.isArray(v) && v.length === 3 && v.every(Number.isFinite);
    const invalid = (message) => Object.assign(new Error(message), { code: -32602 });

    // Events asked for, sent to the launcher as they happen: none made while none is asked for.
    let wanted = new Set();
    const emit = (event, params) => { if (wanted.has(event)) sendProtocolEvent(event, params); };
    const kColourNames = ["material", "parts", "mono", "file"];
    // The look, as the style event and describe say it.
    const styleNow = () => ({ style: styleRow(look).title.toLowerCase(), ...(look.styleData ? { extension: look.custom } : {}),
                              colour: kColourNames[look.colour] ?? "material", dark: styleRow(look).onDark });
    protocolHooks = {
      closed: () => emit("model", { files: [] }),
      styled: () => emit("style", styleNow()),
    };
    const pickWithPath = (answer) => (answer.node === undefined ? answer
                                      : { ...answer, ...placed(answer.document, answer.node),
                                          partPath: pathOf(answer.document, answer.part) });
    // A triangle as events give one: its body, placed, and the triangle's number in the file (from
    // 0, or null), corners, normal and area.
    const triangleEvent = (t) => ({
      ...(t.node !== 0xFFFFFFFF ? placed(t.document, t.node) : { document: t.document }),
      triangle: { number: t.number >= 0 ? t.number : null, exact: t.exact, corners: t.corners,
                  normal: t.normal, area: t.area },
    });
    const sentTriangles = { hover: "null", selection: "0 null" };
    // An open file, as programs hear of it: its document, name and kind, and its path where the
    // page has one.
    const fileEntry = (document, name) => {
      const kind = fileKind(name);
      return { document, name, ...(kind ? { kind } : {}), ...(paths[document] ? { path: paths[document] } : {}) };
    };
    listeners.add((event) => {
      if (wanted.size === 0) return;
      switch (event.kind) {
        case Events.SceneReady:
          emit("model", { files: names.map((name, d) => (name ? fileEntry(d, name) : null)).filter(Boolean) });
          break;
        case Events.SelectionChanged:
          if (wanted.has("selection")) {
            engine.ask(Questions.Selection, 1000).then((answer) => emit("selection", {
              count: answer.count,
              selected: answer.selected.map((s) => ({ ...placed(s.document, s.node), ...(s.face !== undefined ? { face: s.face } : {}) })),
            }));
          }
          break;
        case Events.HoverChanged:
          if (event.message) {
            emit("hover", JSON.parse(event.message)); // {layer, item}, or a drawing's {owner, drawing, item}
          } else {
            emit("hover", event.node === 0xFFFFFFFF ? {} : { ...placed(event.document, event.node), face: event.done });
          }
          break;
        case Events.TrianglesChanged: {
          // In triangle mode: the triangle under the pointer, as `hover` with `triangle`, and what
          // is selected, as `selection` with `triangles`; each sent again only when it changes.
          const hovered = engine.hoveredTriangle();
          const hoverKey = JSON.stringify(hovered);
          if (wanted.has("hover") && hoverKey !== sentTriangles.hover) {
            sentTriangles.hover = hoverKey;
            emit("hover", hovered ? triangleEvent(hovered) : {});
          }
          const selectionKey = `${event.done} ${JSON.stringify(event.done > 0 ? engine.triangle(event.done - 1) : null)}`;
          if (wanted.has("selection") && selectionKey !== sentTriangles.selection) {
            sentTriangles.selection = selectionKey;
            const triangles = [];
            for (let t = 0; t < Math.min(event.done, 1000); ++t) triangles.push(triangleEvent(engine.triangle(t)));
            emit("selection", { count: event.done, selected: [], triangles });
          }
          break;
        }
        case Events.Picked:
          emit("pick", pickWithPath(JSON.parse(event.message)));
          break;
        // The pointer pressed, moved or released, and keys nothing took (protocol 2, 0.13).
        case Events.Pointer: {
          const { under, ...pointer } = JSON.parse(event.message);
          emit("pointer", { ...pointer, under: pickWithPath(under ?? {}) });
          break;
        }
        case Events.Key:
          emit("key", JSON.parse(event.message));
          break;
        case Events.CameraMoved:
          emit("camera", JSON.parse(event.message));
          break;
        case Events.FocusChanged:
          emit("focus", event.message ? JSON.parse(event.message) : {});
          break;
      }
    });

    // The person used a program's command or control: its program is told, asked or not.
    let declared = [];
    listeners.add((event) => {
      if (event.kind === Events.ProgramCommand) sendProtocolEvent("command", JSON.parse(event.message));
      // A hook point programs answer asks what to do: the launcher asks them, in the person's order.
      if (event.kind === Events.HookAsk && event.total === Hooks.Card) {
        // The card is about the selection, each placed, and the focus.
        const { selection, focus } = JSON.parse(event.message);
        sendProtocolEvent("hook.ask", { ask: event.done, point: "card", selection: {
          count: selection.count,
          selected: selection.selected.map((s) => ({ ...placed(s.document, s.node), ...(s.face !== undefined ? { face: s.face } : {}) })),
        }, ...(focus ? { focus } : {}) });
      } else if (event.kind === Events.HookAsk) {
        const { shift, for: owners, ...under } = JSON.parse(event.message);
        sendProtocolEvent("hook.ask", { ask: event.done, point: event.total === Hooks.Hover ? "hover" : "click",
                                        under: pickWithPath(under), ...(shift ? { shift: true } : {}),
                                        ...(Array.isArray(owners) ? { for: owners } : {}) });
      }
      // Every drawing went, as everything closed: the launcher lets its copies go.
      if (event.kind === Events.Drawing) sendProtocolEvent("drawings.cleared", {});
    });

    return { ...programCalls(), ...modelCalls(), ...extensionCalls(), ...viewCalls() };

    // Programs outside: what they declare, the events they hear, the hooks they answer, and lines for
    // the person and proposals from AI apps.
    function programCalls() {
      return {
        // Every program's commands and panels: what they came to, and the keys given, for the
        // shortcuts sheet.
        async programs({ programs = [] }) {
          if (programs.length === 0 && declared.length === 0) return { programs: [] };
          declared = programs;
          const answered = new Promise((resolve) => {
            const listener = (event) => {
              if (event.kind !== Events.Programs) return;
              listeners.delete(listener);
              resolve(JSON.parse(event.message));
            };
            listeners.add(listener);
          });
          engine.setPrograms(JSON.stringify(programs));
          const report = await answered;
          // Their commands' toolbar buttons: pressed, the program is told, as by its key.
          const buttons = (report.programs ?? []).flatMap((entry) => {
            const program = declared.find((p) => p.client === entry.client);
            return entry.commands.filter((c) => c.toolbar).map((c) => ({
              key: `program:${entry.client}:${c.id}`, icon: c.toolbar,
              title: program?.commands.find((d) => d?.id === c.id)?.title ?? c.id,
              onPress: () => sendProtocolEvent("command", { client: entry.client, command: c.id }),
            }));
          });
          if (!report.error && toolbar.setPrograms(buttons)) fitToolbar();
          shortcuts.setPrograms((report.programs ?? []).map((entry) => {
            const program = declared.find((p) => p.client === entry.client);
            return {
              name: program?.name ?? "client",
              commands: entry.commands.filter((c) => c.key).map((c) => ({
                key: c.key, title: program?.commands.find((d) => d?.id === c.id)?.title ?? c.id,
              })),
            };
          }));
          return report;
        },

        // The programs connected, for the masthead to list with a way to disconnect each.
        async clients({ sessions = [] }) {
          masthead.setPrograms(sessions, (id) => sendProtocolEvent("client.disconnect", { id }));
          return {};
        },

        async subscribe({ events = [] }) {
          wanted = new Set(events);
          engine.setReports((wanted.has("camera") ? Reports.Camera : 0) | (wanted.has("pick") ? Reports.Picks : 0) |
                            (wanted.has("pointer") ? Reports.Pointer : 0) | (wanted.has("key") ? Reports.Keys : 0));
          return {};
        },

        // The hook points programs answer; each is asked with a hook.ask event, hover and clicks
        // only over what some answering session's scope takes in, when the hub says (0.13).
        async "hooks.set"({ points = [], scopes }) {
          if (Array.isArray(scopes)) engine.setHookScopes(JSON.stringify(scopes));
          engine.setHooks((points.includes("hover") ? Hooks.Hover : 0) | (points.includes("click") ? Hooks.Click : 0) |
                          (points.includes("card") ? Hooks.Card : 0));
          return {};
        },

        // A program's answer to a hook ask, `owner`'s, or the default's with no owner.
        async "hook.answer"({ ask, owner = "", answer = {} }) {
          engine.answerHook(String(owner), Number(ask) >>> 0, JSON.stringify(answer ?? {}));
          return {};
        },

        // A line for the person from the launcher, such as why a program they started didn't take
        // a command: for `seconds`, 1 to 30.
        notice({ text, seconds = 10 }) {
          holdHint.notice(String(text ?? "").slice(0, 400), Math.min(30, Math.max(1, Number(seconds) || 10)) * 1000);
          return {};
        },

        // An AI app asks to start a program the person starts themselves: they choose.
        async "programs.propose"({ name, command }) {
          return (await theExtensionsPage()).proposeStart({ name: String(name ?? ""), command: String(command ?? "") });
        },
      };
    }

    // What is open, and the layers, focus and stepping programs ask for.
    function modelCalls() {
      return {
        // With the look, the projection and the focus as the style and focus events and camera.get
        // give them (2.4), so a program learns the state it starts in.
        async "api.describe"() {
          if (names.filter(Boolean).length === 0) throw notOpen();
          const [{ files }, camera] = await Promise.all([engine.ask(Questions.Files), engine.ask(Questions.Camera)]);
          return { ...describe(), files: files.map(({ document, name, bytes, hash }) => ({ ...fileEntry(document, name), bytes, hash })),
                   style: styleNow(), projection: camera.projection, focus: focusedItem ?? {} };
        },

        // Rows of the tree, each with its address; those whose names contain `filter`, up to `max`.
        async "api.structure"({ filter = "", max = 10000, document }) {
          if (names.filter(Boolean).length === 0) throw notOpen();
          const wantedName = String(filter).toLowerCase();
          const rows = [];
          let count = 0;
          structure.tree.documents.forEach((d, index) => {
            if (!d.model || (document !== undefined && document !== index)) return;
            d.model.forEach((n, node) => {
              if (wantedName && !n.name.toLowerCase().includes(wantedName)) return;
              count += 1;
              if (rows.length < max) {
                rows.push({ document: index, node, parent: n.parent >= 0 && n.parent < d.model.length ? n.parent : null,
                            kind: kinds[n.kind] ?? "body", name: n.name, path: pathOf(index, node) });
              }
            });
          });
          return { count, rows };
        },
        async "annotations.list"() { return shownLayers; },

        async "annotations.clear"({ id }) {
          engine.clearAnnotations(id);
          return {};
        },

        async focus({ layer, item, place }) {
          if (!item) {
            if (!focused) return {};
            const left = waitFor(Events.FocusChanged);
            engine.perform(Actions.LeaveFocus);
            await Promise.race([left, sleep(2000)]);
            return {};
          }
          if (place !== undefined && !(Number.isInteger(place) && place >= 0)) {
            throw invalid("A place is a whole number: 1 for the first, 0 for the whole item.");
          }
          const focusedNow = waitFor(Events.FocusChanged);
          engine.focus(layer, item);
          let event = await Promise.race([focusedNow, sleep(2000).then(() => null)]);
          if (!event?.message) throw invalid(`The layer has no item ${item} that can be focused.`);
          if (place) {
            const placed = waitFor(Events.FocusChanged);
            engine.focusPlace(place);
            event = (await Promise.race([placed, sleep(2000).then(() => null)])) ?? event;
            const answer = JSON.parse(event.message);
            if (answer.place !== place) throw invalid(`The item ${item} has no place ${place}.`);
            return answer;
          }
          return JSON.parse(event.message);
        },

        // Steps to the next item or place, or the one before, as ] [ and } { do: items through the
        // layers `within` (the asking program's), places through the focused item's.
        async "focus.step"({ by = "item", direction = 1, within }) {
          if (!["item", "place"].includes(by)) throw invalid("by is item or place.");
          if (direction !== 1 && direction !== -1) throw invalid("direction is 1 or -1.");
          if (by === "place") {
            if (!focused) return {};
            const stepped = waitFor(Events.FocusChanged);
            engine.perform(direction > 0 ? Actions.NextPlacement : Actions.PreviousPlacement);
            const event = await Promise.race([stepped, sleep(2000).then(() => null)]);
            return event?.message ? JSON.parse(event.message) : {};
          }
          const next = stepFocus(shownLayers.layers, focusedItem, direction, within ?? null);
          if (!next) return {};
          const stepped = waitFor(Events.FocusChanged);
          engine.focus(next.layer, next.item);
          const event = await Promise.race([stepped, sleep(2000).then(() => null)]);
          return event?.message ? JSON.parse(event.message) : {};
        },

        // How a focus shows the rest: shown, not remembered, as a picture's context is.
        async "focus.context"({ context }) {
          if (!kFocusContexts.includes(context)) throw invalid("The context is quiet, glass or hidden.");
          engine.setFocusContext(context);
          structure.context = kFocusContexts.indexOf(context);
          return {};
        },
      };
    }

    // Extensions: the person's packages run and proposed, their drawings, appearances and HTML panels,
    // and the open files' bytes.
    function extensionCalls() {
      return {
        // The person's packages' extensions, which run in the viewer the launcher's requests go to:
        // started and stopped to match. Answered at once: they start in turn.
        "extensions.run"({ packages = [], styles = [] }) {
          window.geometryViewExtensions.styles(Array.isArray(styles) ? styles : []);
          window.geometryViewExtensions.run(Array.isArray(packages) ? packages : []).catch(() => {});
          return {};
        },

        // An AI app proposes a package: the person sees the install sheet, and chooses.
        async "extensions.propose"({ id, catalogue }) {
          if (typeof id !== "string" || !id) throw new Error("Which package: its id.");
          const answer = await (await theExtensionsPage()).propose({ id, catalogue: typeof catalogue === "string" ? catalogue : null });
          if (answer.installed) holdHint.notice(`${answer.name} ${answer.version} is installed.`);
          return answer;
        },

        // An extension's drawing (api/2's draw.set): its params as it gave them, as `owner`'s. The
        // engine reads and checks them; its report is the answer.
        async "drawing.set"({ owner, params }) {
          programOwners.add(String(owner));
          return engine.setDrawing(String(owner), JSON.stringify(params ?? {}));
        },

        // `owner`'s drawing `id`, or all of its drawings without one.
        async "drawing.clear"({ owner, id = "" }) {
          engine.clearDrawings(String(owner), String(id));
          return {};
        },

        // A session's views, focus and hover (api/2's views.set, views.clear, draw.focus and
        // draw.hover, checked by the hub), or "clear" for all of `owner`'s.
        async present({ owner, method, params }) {
          programOwners.add(String(owner));
          engine.present(String(owner), String(method), params ?? {});
          return {};
        },

        // An extension's appearance over the person's state, `owner`'s: its report, or {error}.
        async "appearance.set"({ owner, params }) {
          programOwners.add(String(owner));
          return engine.setAppearance(String(owner), JSON.stringify(params ?? {}));
        },

        // `owner`'s appearance `id`, or all of its own without one.
        async "appearance.clear"({ owner, id = "" }) {
          engine.clearAppearances(String(owner), String(id));
          return {};
        },

        // `owner`'s HTML panel `id` (panels.js): shown, in place of the one before; hidden, or all
        // of `owner`'s without an id; or sent a message.
        async "html.show"(params) {
          await htmlPanels.show({ ...params, owner: String(params.owner) });
          return {};
        },

        async "html.hide"({ owner, id }) {
          htmlPanels.hide({ owner: String(owner), id });
          return {};
        },

        async "html.post"({ owner, id, message }) {
          htmlPanels.post({ owner: String(owner), id, message });
          return {};
        },

        // An open file's bytes (api/2's files.read, for those the person let read them): `length`
        // from `offset`, in base64, and the file's size. From the file the person gave, or the
        // launcher's URL for one it served; a STEP file this page no longer holds, from what it kept.
        async "files.read"({ document, offset, length }) {
          const name = names[document];
          if (!name) throw new Error(`There is no file ${document} open.`);
          const source = openSources.get(name) ?? (fileKind(name) === "step" ? await sourceFor(name) : null);
          if (!source) throw new Error(`The viewer no longer holds ${name}: open it again to read it.`);
          if (typeof source !== "string") {
            return { size: source.size, bytes: toBase64(new Uint8Array(await source.slice(offset, offset + length).arrayBuffer())) };
          }
          const response = await fetch(source, { headers: { Range: `bytes=${offset}-${offset + length - 1}` } });
          const total = () => Number(/\/(\d+)$/.exec(response.headers.get("Content-Range") ?? "")?.[1]);
          if (response.status === 416) return { size: total(), bytes: "" };
          if (!response.ok) throw new Error(`The launcher could not serve ${name} again.`);
          const bytes = new Uint8Array(await response.arrayBuffer());
          return response.status === 206 ? { size: total(), bytes: toBase64(bytes) }
            : { size: bytes.length, bytes: toBase64(bytes.subarray(offset, offset + length)) };
        },
      };
    }

    // The view: the camera, the section, pictures, picks and the geometry queries.
    function viewCalls() {
      return {
        async "camera.get"() { return engine.ask(Questions.Camera); },

        async "camera.set"(camera) {
          for (const name of ["eye", "target", "up"]) {
            if (camera[name] !== undefined && !finite(camera[name])) throw invalid(`${name} is three numbers.`);
          }
          if (camera.projection !== undefined && !["orthographic", "perspective"].includes(camera.projection)) {
            throw invalid("The projection is orthographic or perspective.");
          }
          engine.setCamera(camera, Boolean(camera.fly));
          return {};
        },

        async "camera.frame"({ box, from, fly = false, turn = false }) {
          if (!box || !finite(box.min) || !finite(box.max)) throw invalid("The box is { min, max }, each three numbers.");
          if (from !== undefined && !finite(from)) throw invalid("from is three numbers.");
          engine.frameBox(box, from, fly, Boolean(turn));
          return {};
        },

        // Back to the view the first framing with turn left (api/2's camera.back).
        async "camera.back"({ fly = true }) {
          engine.cameraBack(Boolean(fly));
          return {};
        },

        // A section; a session's, its `owner` given (2.3), shows in place of the person's while
        // the session lives, until they change theirs.
        async section({ planes = [], owner }) {
          if (!Array.isArray(planes) || planes.length > 6 ||
              !planes.every((p) => finite(p?.point) && finite(p?.normal))) {
            throw invalid("A section is up to six planes, each { point, normal }.");
          }
          if (owner === undefined) {
            engine.setSectionPlanes(planes);
          } else {
            programOwners.add(String(owner));
            engine.present(String(owner), "section", { planes });
          }
          return {};
        },

        // What the person sees. Another view is never drawn in theirs (ADR 0023, decision 2): the
        // hub has gcli draw it, apart.
        async picture(view) {
          if (names.filter(Boolean).length === 0) throw notOpen();
          if (Object.keys(view ?? {}).length > 0) {
            throw Object.assign(new Error("The viewer pictures what the person sees: leave the view out."), { code: -32005 });
          }
          const blob = await pictureBlob();
          if (!blob) throw Object.assign(new Error("The viewer could not draw a picture."), { code: -32603 });
          const bitmap = await createImageBitmap(blob);
          return { png: toBase64(new Uint8Array(await blob.arrayBuffer())), width: bitmap.width, height: bitmap.height };
        },

        async pick({ x, y }) {
          if (!Number.isFinite(x) || !Number.isFinite(y)) throw invalid("A pick is at { x, y }, in points.");
          return pickWithPath(await engine.ask(Questions.Pick, x, y));
        },

        // The geometry queries (ADR 0023, X10): the engine answers each, reading what it needs.
        async "scene.query"({ method, params }) {
          if (!engine) throw notOpen();
          const answer = await engine.query(method, params ?? {});
          if (answer?.error) throw Object.assign(new Error(answer.error.message), { code: answer.error.code });
          return method === "scene.at" ? pickWithPath(answer) : answer;
        },
      };
    }
  }
}

// ---- Scripted checks --------------------------------------------------------------------------

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// What the scripted checks (self-tests.js) read of the page, live as it changes, and what they
// change: the import they last waited on, and what carries events to the launcher, which one
// listens in on.
export { applyLook, canvas, engine, errors, fixtureAt, forgetRecent, galleryFor, galleryShown,
         galleryToolbar, handlers, importing, importStarted, importWorkers, lastImport, library, libraryStore,
         look, lookCard, masthead, model, moved, names, navigation, openFromFolder, opensStarted, params,
         phone, refinement, refinements, reopenRecent, run, samples, sendProtocolEvent, setGalleryPoster,
         showConnected, showGallery, showLibrary, shownFiles, shownLayers, startupMs, status, structure,
         toggleCard, toolbar, waitFor, waitForReport, sleep };
export const forChecks = {
  forgetLastImport() { lastImport = null; },
  // The key a file in a connected folder is kept under, as opening it there makes it.
  async keyInFolder(root, path) {
    return keyFor(await libraryStore.folders.file(root, path), { source: library.folderName(root) || root, path });
  },
  set sendProtocolEvent(send) { sendProtocolEvent = send; },
};
