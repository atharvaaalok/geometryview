// The universal viewer's page: the engine on a full-window canvas, and the chrome around it, laid
// out as the Mac app lays out its window.
//
// viewer/?model=<fixture>        opens <fixtures>/<fixture>.geoblob (fixtures= moves the folder)
// viewer/?sample=<id>            opens a sample from samples/index.json, where the copy has them
// viewer/?test=idle&label=...    runs a scripted check and posts its report (see runTest)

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
import { BesideLayers } from "./beside-layers.js";
import { Flags as ItemFlags, Kinds, Targets } from "./gallery-core.js";
import { fileKind } from "./api/kinds.js";
import { GalleryToolbar } from "./gallery-toolbar.js";
import { kContentInsets as kGalleryInsets } from "./gallery-view.js";
import { evict as evictImports, forget as forgetKeptKey, forgetNamed, keptImport, keptSource as keptSourceOf,
         keyOf as keptKeyOf, meshRevisionOf, persistOnce } from "./kept.js";
import { DetailCard, DropZone, HoldHint, HoverChip, HtmlPanels, Look, LookCard, Masthead, SectionCard, SelectionCard,
         setExtensionStyles, ShortcutsSheet, StatusCard, styleRow, Toolbar } from "./chrome.js";
import { el, formatNumber } from "./ui.js";

const params = new URLSearchParams(location.search);
// Errors, kept for the scripted checks' reports.
const errors = [];
addEventListener("error", (e) => errors.push(`${e.message} at ${e.filename}:${e.lineno}`));
addEventListener("unhandledrejection", (e) => errors.push(String(e.reason?.stack ?? e.reason)));
// Served without the headers threads need, as GitHub Pages serves the page, a service worker of
// the page's own adds them. The page reloads once, to be served through it, before starting.
async function isolate() {
  if (self.crossOriginIsolated || !self.isSecureContext || !("serviceWorker" in navigator)) return;
  if (params.has("token") || window.webkit?.messageHandlers?.shell) return;
  try {
    await navigator.serviceWorker.register("isolation-worker.js");
    // Served through it already, but not isolated: this browser can't be, so go on without threads.
    if (navigator.serviceWorker.controller || sessionStorage.getItem("isolation-reload")) return;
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
                                canConnect: libraryStore.canConnect, phone });
document.body.append(status.element);
// Packs an annotation layer's meshes in an import worker of their own, ended afterwards, as an STL
// file's is: { done, a promise of the cache file's bytes, and cancel }.
function packMeshes(request) {
  const worker = new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" });
  let fail;
  const done = new Promise((resolve, reject) => {
    fail = reject;
    worker.onmessage = ({ data }) => {
      worker.terminate();
      if (data.type === "done") resolve(data.blob);
      else reject(new Error(data.message));
    };
    worker.onerror = (event) => {
      worker.terminate();
      reject(new Error(event.message ?? "The importer failed."));
    };
  });
  worker.postMessage({ type: "meshes", bytes: request }, [request.buffer]);
  return { done, cancel: () => { worker.terminate(); fail(new Error("cancelled")); } };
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
// Programs that drive the viewer through the launcher hear of what the page changes itself here.
let protocolHooks = null; // { closed(), styled() }
let sendProtocolEvent = () => {}; // to the launcher, once the bridge is connected
// The tree and library card: a sheet opened when wanted on a phone; on a desktop open unless put
// away, which the page remembers.
const kSidebarHidden = "sidebar.hidden";
let panelOpen = !phone && !(() => {
  try { return localStorage.getItem(kSidebarHidden) === "1"; } catch { return false; }
})();
document.body.classList.toggle("sidebar-hidden", !phone && !panelOpen);
let showingLibrary = true; // which card the sidebar shows when open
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
// The detail card's Copy: the focused item's facts, a line each, tab-separated.
const detail = new DetailCard({
  onCopy: () => {
    const facts = engine.detailFacts();
    if (facts) navigator.clipboard?.writeText(facts).catch(() => status.showFailure("The facts could not be copied."));
  },
  onProgram: (target) => engine.useProgram(target),
});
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
  if ((e.metaKey || e.ctrlKey) && e.code === "KeyO") {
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

// The focused item's card, in the selection card's place; never over the gallery.
function showDetail() {
  detail.show(galleryShown ? null : engine.detail());
  placeRightCards();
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
    try { localStorage.setItem(kSidebarHidden, open ? "0" : "1"); } catch { /* kept for this visit only */ }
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
  // While an item is focused its card covers the right; on a phone, the top third.
  if (phone) engine.setDetail(innerWidth - 16 - 28, { top: 56 + innerHeight * 0.34 });
  else engine.setDetail(DetailCard.contentWidth, { right: 286 + kEdge });
}

// Nothing open: the invitation, and on a desktop the Library beside it.
function showEmpty() {
  status.showInvitation();
  structure.element.hidden = true;
  library.element.hidden = true;
  // The Library once it is listed, unless a card shows by then; also when the page opened with
  // a file, as on the Mac.
  libraryEntries().then((kept) => library.refresh(kept)).then(() => {
    if (panelOpen && library.element.hidden && structure.element.hidden) showLibrary(true);
  });
  updateInsets();
  toolbar.update({ hasSelection: false, hasModel: false });
}

// The Library card, or the structure card; the latter says so when nothing is open.
function showLibrary(show) {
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
  else if (got.cache) openCache(got.cache, entry.name, add);
}

// Puts what opened at the top of Recent. Kept imports of files that fall off are deleted, unless
// they are open, so what this browser keeps stays as Recent names.
async function rememberOpened(name) {
  // A check of extensions on a person's own phone leaves their Recent as it was.
  if (!name || params.get("test") === "extensions") return;
  const source = sources.get(name) ?? {};
  const entry = { key: name, name, where: source.where ?? "Kept in this browser", openedAt: Date.now() };
  if (keys.has(name)) entry.cacheKey = keys.get(name);
  for (const field of ["handle", "root", "path"]) if (source[field]) entry[field] = source[field];
  try {
    const dropped = await libraryStore.remember(entry);
    for (const old of dropped) if (!names.includes(old.key)) await forgetKept(old.key);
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
function openCache(source, name, add, original = null) {
  noteOpening(name, add, (again) => openCache(source, name, again, original));
  if (!add) forget();
  engine.open(source, name, { add, original });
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

async function keyFor(file) {
  return keptKeyOf({ ...originOf(file), size: file.size, modified: file.lastModified, version: engine.cacheVersion,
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
// the URL it came from, or nothing.
function importFile(file, add, original = file) {
  noteOpening(file.name, add, (again) => importFile(file, again, original));
  if (!/\.stl$/i.test(file.name)) stepSources.set(file.name, file);
  if (!add) openSources.clear();
  if (original) openSources.set(file.name, original);
  importing = importers.live(`open-${nextJob++}`, async (signal) => {
    const key = await keyFor(file);
    keys.set(file.name, key);
    // Kept before by key, or by name before keys were kept.
    const cached = (await keptImport(key, engine.cacheVersion))?.blob ?? await cachedImport(file);
    const stl = /\.stl$/i.test(file.name);
    if (cached) {
      openCache(cached, file.name, add, stl ? original : null);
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
      token = await engine.openImport(file.name, { add });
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
      engine.finishImport(token);
      // Read again for the faces an annotation layer names.
      engine.keepImported(token, async () => (await keptImport(key))?.blob ?? null);
    } else {
      openCache((await keptImport(key))?.blob, file.name, add, original);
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

// Removes what was kept of a file by its name, so the next open imports again.
async function forgetImport(name) {
  await forgetKept(name);
  await forgetNamed(name);
}

// Dropping files: holding ⌘ adds them to what is shown.
let dragDepth = 0;
addEventListener("dragenter", (e) => {
  if (![...e.dataTransfer.types].includes("Files")) return;
  e.preventDefault();
  dragDepth += 1;
  dropZone.element.hidden = false;
});
addEventListener("dragover", (e) => e.preventDefault());
addEventListener("dragleave", () => {
  dragDepth = Math.max(0, dragDepth - 1);
  if (dragDepth === 0) dropZone.element.hidden = true;
});
// Files open; folders connect. The drop's items are read at once, as browsers require.
addEventListener("drop", async (e) => {
  e.preventDefault();
  dragDepth = 0;
  dropZone.element.hidden = true;
  const add = e.metaKey || e.ctrlKey;
  const { files, connected } = await libraryStore.adopt(e.dataTransfer);
  if (connected.length > 0) await showConnected(connected);
  for (const { file, handle } of files) if (handle) sources.set(file.name, { handle, where: file.name });
  if (files.length > 0) await openFiles(files.map((f) => f.file), add);
});

// The fixtures are beside the page when served from the build, and in the spike's folder in the
// iOS shell, which passes fixtures=/spike/fixtures/.
const model = params.get("model") ?? params.get("import");
const fixtures = params.get("fixtures") ?? "fixtures/";
if (params.has("import")) {
  // A fixture imported as a dropped file would be: import=step/ple120.step.
  const path = params.get("import");
  const response = await fetch(`${fixtures}${path}`);
  const file = new File([await response.blob()], path.split("/").pop(), { lastModified: 1 });
  if (params.has("fresh")) await forgetImport(file.name);
  importStarted = performance.now();
  importFile(file, false, `${fixtures}${path}`);
} else if (model) {
  openCache(`${fixtures}${model}.geoblob`, `${model}.geoblob`, false);
}

// ---- Samples ---------------------------------------------------------------------------------

// A hosted copy carries models to try, listed in samples/index.json beside the page. Served by the
// launcher or the iOS shell there are none, and nothing is offered.
const samples = fetch("samples/index.json")
  .then((response) => (response.ok ? response.json() : { samples: [] }))
  .then((index) => index.samples ?? [], () => []);
samples.then((list) => status.setSamples(list, (sample) => openSample(sample)));

// Downloads a sample, saying how far it has got, then opens it as a file the person chose.
async function openSample(sample) {
  try {
    const response = await fetch(`samples/${sample.file}`);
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
    await importFile(new File(chunks, sample.file, { lastModified: 1 }), false, null);
  } catch (error) {
    status.showFailure(`${sample.name} could not be downloaded: ${error.message}.`);
  }
}

if (params.has("sample")) {
  const sample = (await samples).find((each) => each.id === params.get("sample"));
  if (sample) openSample(sample);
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
if (params.has("token")) {
  const { connectBridge } = await import("./bridge.js");
  handlers = bridgeHandlers();
  const bridge = connectBridge(params.get("token"), handlers);
  launcherBridge = bridge;
  sendProtocolEvent = (event, params) => bridge.emit(event, params);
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
    if (params.has("token")) {
      connect = launcherConnection(params.get("token"));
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
  if (!params.has("token") && !params.has("safe") && !params.has("test")) {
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

if (params.get("test") === "import") runImportTest().catch((error) => post({ error: error.message }));
else if (params.get("test") === "library") runLibraryTest().catch((error) => post({ error: error.message }));
else if (params.get("test") === "refine") runRefineTest().catch((error) => post({ error: error.message }));
else if (params.get("test") === "thumbs") runThumbsTest().catch((error) => post({ error: error.message }));
else if (params.get("test") === "worker") runWorkerTest().catch((error) => post({ error: error.message }));
else if (params.get("test") === "gallery") runGalleryTest().catch((error) => post({ error: error.message, stack: error.stack }));
else if (params.get("test") === "labels") runLabelsTest().catch((error) => post({ error: error.message, stack: error.stack }));
else if (params.get("test") === "extensions") runExtensionsTest().catch((error) => post({ error: error.message, stack: error.stack }));
else if (params.has("test")) runTest().catch((error) => post({ error: error.message }));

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
  const showFocused = async ({ annotations, focus, context = "quiet", place = 0 }) => {
    if (focus && annotations === undefined) throw new Error("A focus needs an annotation layer.");
    if (!["quiet", "glass", "hidden"].includes(context)) {
      throw new Error("The context is quiet, glass or hidden.");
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
    protocolHooks = {
      closed: () => emit("model", { files: [] }),
      styled: () => emit("style", { style: styleRow(look).title.toLowerCase(), ...(look.styleData ? { extension: look.custom } : {}),
                                    colour: kColourNames[look.colour] ?? "material",
                                    dark: styleRow(look).onDark }),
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
        const { shift, ...under } = JSON.parse(event.message);
        sendProtocolEvent("hook.ask", { ask: event.done, point: event.total === Hooks.Hover ? "hover" : "click",
                                        under: pickWithPath(under), ...(shift ? { shift: true } : {}) });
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
          engine.setReports((wanted.has("camera") ? Reports.Camera : 0) | (wanted.has("pick") ? Reports.Picks : 0));
          return {};
        },

        // The hook points programs answer; each is asked with a hook.ask event.
        async "hooks.set"({ points = [] }) {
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
        async "api.describe"() {
          if (names.filter(Boolean).length === 0) throw notOpen();
          const { files } = await engine.ask(Questions.Files);
          return { ...describe(), files: files.map(({ document, name, bytes, hash }) => ({ ...fileEntry(document, name), bytes, hash })) };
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
          const layers = shownLayers.layers.filter((l) => l.shown && (!within || within.includes(l.id)));
          const items = layers.flatMap((l) => (l.items ?? []).map((i) => ({ layer: l.id, item: i.id })));
          if (items.length === 0) return {};
          const at = focusedItem ? items.findIndex((i) => i.layer === focusedItem.layer && i.item === focusedItem.item) : -1;
          const next = items[at < 0 ? (direction > 0 ? 0 : items.length - 1)
                                     : (at + direction + items.length) % items.length];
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
          return engine.setDrawing(String(owner), JSON.stringify(params ?? {}));
        },

        // `owner`'s drawing `id`, or all of its drawings without one.
        async "drawing.clear"({ owner, id = "" }) {
          engine.clearDrawings(String(owner), String(id));
          return {};
        },

        // An extension's appearance over the person's state, `owner`'s: its report, or {error}.
        async "appearance.set"({ owner, params }) {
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

        async "camera.frame"({ box, from, fly = false }) {
          if (!box || !finite(box.min) || !finite(box.max)) throw invalid("The box is { min, max }, each three numbers.");
          if (from !== undefined && !finite(from)) throw invalid("from is three numbers.");
          engine.frameBox(box, from, fly);
          return {};
        },

        async section({ planes = [] }) {
          if (!Array.isArray(planes) || planes.length > 6 ||
              !planes.every((p) => finite(p?.point) && finite(p?.normal))) {
            throw invalid("A section is up to six planes, each { point, normal }.");
          }
          engine.setSectionPlanes(planes);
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

function testLabel() {
  // A report's name is a file's, so an imported fixture's folder joins it with a dash.
  const name = (model ?? params.get("file") ?? (params.get("test") === "gallery" ? params.get("folder") : null) ?? "none")
    .replaceAll("/", "-");
  // The gallery's checks are reported with its measurements.
  const phase = ["thumbs", "worker"].includes(params.get("test")) ? "g1"
    : params.get("test") === "gallery" ? "g9" : "p4";
  return `${params.get("label") ?? "unlabelled"}-${phase}-${params.get("test")}-${name}`;
}

async function post(report) {
  const body = JSON.stringify({ label: testLabel(), userAgent: navigator.userAgent, devicePixelRatio,
                                errors, ...report });
  const shell = window.webkit?.messageHandlers?.census;
  if (shell) shell.postMessage(body);
  else await fetch("/report", { method: "POST", body }).catch(() => {});
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// The view, as a PNG the server keeps beside the fixtures.
async function postSnapshot() {
  const image = await engine.snapshot();
  if (!image || window.webkit?.messageHandlers?.census) return;
  const picture = new OffscreenCanvas(image.width, image.height);
  picture.getContext("2d").putImageData(
      new ImageData(new Uint8ClampedArray(image.pixels.buffer), image.width, image.height), 0, 0);
  const png = await picture.convertToBlob({ type: "image/png" });
  await fetch(`/png?label=${encodeURIComponent(testLabel())}`, { method: "POST", body: png }).catch(() => {});
}

// Imports a fixture, opens what it made, and reports how long each took and what was made.
async function runImportTest() {
  // An import the page refuses, or that fails in its worker, never reaches the engine.
  const refused = importing.then((result) => result?.type === "failed" ? result : new Promise(() => {}));
  const ready = await Promise.race([waitFor(Events.SceneReady), refused]);
  if (ready.type === "failed") {
    await post({ failed: ready.message, workers: importWorkers });
    return;
  }
  if (ready.kind === Events.Failed) throw new Error(ready.message);
  const totalMs = performance.now() - importStarted;
  await sleep(1500);
  const stats = engine.stats();
  if (!params.has("nosnapshot")) await postSnapshot();
  await post({ totalMs: Math.round(totalMs), import: lastImport, cached: lastImport === null,
               workers: importWorkers, triangles: stats.triangles, bufferMB: stats.bufferMB,
               heapMB: stats.heapMB });
}

// Connects a folder, made in the origin-private file system as a person's would be on a disk (in
// the iPhone shell, the shell connects one in its own storage), opens a file from it, then the
// same file from Recent, which should come from the kept import, and counts the frames drawn while
// nothing happens with the Library showing. Reports each step. With keep, what an earlier run kept
// is left, so the first open shows whether it lasted. Two layers beside the file, of the same id,
// show with it; in a folder on a disk, one written later shows too.
async function runLibraryTest() {
  const name = params.get("file") ?? "pack.step";
  const stem = name.replace(/\.[^.]*$/, "");
  const besideLayer = (title) => JSON.stringify({ schema: "geometryview.annotations/1", id: "beside", title,
                                                  model: { name }, items: [{ id: "a", title: "A" }] });
  const layersShown = () => shownLayers.layers.map((l) => `${l.id}:${l.title}`).sort();
  if (!params.has("keep")) await forgetImport(name);
  const keptBefore = (await libraryEntries()).map((e) => e.name);
  let id;
  if (libraryStore.kind === "shell") {
    id = (await libraryStore.folders.folders()).find((f) => f.name === "library-test")?.id;
    if (!id) throw new Error("The shell connected no test folder.");
  } else {
    const bytes = await (await fetch(`${fixtures}step/${name}`)).blob();
    const opfs = await navigator.storage.getDirectory();
    await opfs.removeEntry("library-test", { recursive: true }).catch(() => {});
    const folder = await opfs.getDirectoryHandle("library-test", { create: true });
    const inner = await folder.getDirectoryHandle("sub", { create: true });
    const writable = await (await inner.getFileHandle(name, { create: true })).createWritable();
    await writable.write(bytes);
    await writable.close();
    await (await (await folder.getFileHandle("notes.txt", { create: true })).createWritable()).close();
    const layers = [[`${stem}.annotations.json`, besideLayer("Own")], [`${stem}.lint.annotations.json`, besideLayer("Lint")]];
    for (const [layer, text] of layers) {
      const out = await (await inner.getFileHandle(layer, { create: true })).createWritable();
      await out.write(text);
      await out.close();
    }
    id = libraryStore.kind === "visit"
      ? libraryStore.folders.adoptFiles("library-test", new Map([
          [`sub/${name}`, new File([bytes], name, { lastModified: 1 })], ["notes.txt", new File([], "notes.txt")],
          ...layers.map(([layer, text]) => [`sub/${layer}`, new File([text], layer, { lastModified: 1 })])]))
      : await libraryStore.folders.adoptHandle(folder);
  }
  await showConnected([id]);
  const listed = (await libraryStore.folders.list(id, "")).map((e) => e.name).sort();
  // A gallery's walk: its folders and model files, by path.
  const walked = [];
  for await (const entry of libraryStore.folders.walk(id)) walked.push(`${entry.kind}:${entry.path}`);

  lastImport = null;
  const opened = performance.now();
  let ready = waitFor(Events.SceneReady);
  await openFromFolder({ root: id, path: `sub/${name}`, name }, false);
  await ready;
  const firstMs = Math.round(performance.now() - opened);
  const imported = lastImport?.type === "done";
  const until = async (check, ms) => {
    for (const end = performance.now() + ms; performance.now() < end && !check();) await sleep(50);
    return check();
  };
  await until(() => shownLayers.layers.length >= 2, 3000);
  const beside = layersShown();
  let besideLate = null;
  if (libraryStore.kind === "access") {
    const inner = await (await (await navigator.storage.getDirectory()).getDirectoryHandle("library-test"))
      .getDirectoryHandle("sub");
    const out = await (await inner.getFileHandle(`${stem}.late.annotations.json`, { create: true })).createWritable();
    await out.write(besideLayer("Late"));
    await out.close();
    await until(() => shownLayers.layers.length >= 3, 6000);
    besideLate = layersShown();
  }
  // Opening a file leaves the Library showing: the card switches only when the person switches it.
  const stayedOnLibrary = !library.element.hidden || phone;
  await sleep(300);
  const recent = await libraryStore.recent();

  lastImport = null;
  const again = performance.now();
  ready = waitFor(Events.SceneReady);
  await reopenRecent(recent[0], false);
  await ready;
  const reopenMs = Math.round(performance.now() - again);
  const reopenedFromCache = lastImport === null;

  showLibrary(true);
  await sleep(1500);
  const settled = engine.stats();
  await sleep(3000);
  const idle = engine.stats();
  const rows = [...library.element.querySelectorAll(".row")].map((r) => r.textContent.trim());

  if (!params.has("keep")) {
    await libraryStore.folders.disconnect(id);
    await forgetRecent(name);
    const opfs = await navigator.storage.getDirectory();
    await opfs.removeEntry("library-test", { recursive: true }).catch(() => {});
  }
  await post({ backend: libraryStore.kind, origin: location.origin, keptBefore, listed, walked, firstMs, imported,
               beside, besideLate, stayedOnLibrary, stillOnLibrary: !library.element.hidden || phone,
               recentFirst: recent[0]?.key,
               recentWhere: recent[0]?.where, reopenMs, reopenedFromCache,
               idleFrames: idle.frames - settled.frames, looping: idle.looping, rows });
}

// Draws fixtures' pictures in the gallery's picture worker, one after another as the gallery
// will, and reports how long each took, the most memory the worker held and how often it was
// replaced; the first eight go on a sheet, kept as a PNG.
async function runThumbsTest() {
  const { Thumbnailer } = await import("./thumbs.js");
  const files = (params.get("files") ?? "gallery-drive,gallery-motor").split(",");
  const count = Number(params.get("count") ?? 40);
  const thumbnailer = new Thumbnailer({ recycleMB: Number(params.get("recycle") ?? 256) });
  const blobs = await Promise.all(files.map(async (f) => (await fetch(`${fixtures}${f}.geoblob`)).blob()));
  const spec = { pixels: Number(params.get("size") ?? 256), style: Number(params.get("style") ?? 0),
                 colorMode: 1, pixelsPerPoint: 2, lineScale: 0.5 };
  const times = [];
  let firstMs = 0, maxHeapMB = 0, firstPicture = null;
  const kept = [];
  for (let i = 0; i < count; i++) {
    const started = performance.now();
    const picture = await thumbnailer.draw(blobs[i % blobs.length], spec, i % 4);
    const ms = performance.now() - started;
    if (i === 0) firstMs = ms;
    else times.push(ms);
    maxHeapMB = Math.max(maxHeapMB, thumbnailer.heapMB);
    firstPicture ??= { width: picture.width, partRect: picture.partRect, inkRect: picture.inkRect,
                       worldPerPixel: picture.worldPerPixel, pngBytes: picture.png.size };
    if (kept.length < 8) kept.push(picture.bitmap);
    else picture.bitmap.close();
  }
  thumbnailer.close();
  const sheet = new OffscreenCanvas(spec.pixels * kept.length, spec.pixels);
  const context = sheet.getContext("2d");
  context.fillStyle = "#f2ead8";
  context.fillRect(0, 0, sheet.width, sheet.height);
  kept.forEach((bitmap, i) => context.drawImage(bitmap, i * spec.pixels, 0));
  const png = await sheet.convertToBlob({ type: "image/png" });
  await fetch(`/png?label=${encodeURIComponent(testLabel())}`, { method: "POST", body: png }).catch(() => {});
  times.sort((a, b) => a - b);
  const at = (q) => Math.round(times[Math.min(times.length - 1, Math.floor(q * times.length))] * 100) / 100;
  await post({ files, count, size: spec.pixels, style: spec.style, firstMs: Math.round(firstMs),
               p50Ms: at(0.5), p90Ms: at(0.9), maxHeapMB, recycled: thumbnailer.recycled, firstPicture });
}

// The import worker's gallery messages: a STEP file's structure alone, as one model segment; and
// an import cancelled soon after it starts, which stops with its slices out.
async function runWorkerTest() {
  const name = params.get("file") ?? "pack.step";
  const file = new File([await (await fetch(`${fixtures}step/${name}`)).blob()], name);
  const worker = new Worker(new URL("./import-worker.js", import.meta.url), { type: "module" });
  const ask = (message, onSegment = () => {}) => new Promise((resolve) => {
    worker.onmessage = ({ data }) => {
      if (data.type === "segment") onSegment(data.bytes);
      else if (data.type !== "progress") resolve(data);
    };
    worker.postMessage(message);
  });
  let started = performance.now();
  const segments = [];
  const structure = await ask({ type: "structure", file }, (bytes) => segments.push(bytes.length));
  const structureMs = Math.round(performance.now() - started);

  started = performance.now();
  let progressed = false;
  const cancelled = new Promise((resolve) => {
    worker.onmessage = ({ data }) => {
      if (data.type === "progress" && data.done > 0 && !progressed) {
        progressed = true;
        worker.postMessage({ type: "cancel" });
      } else if (data.type === "done" || data.type === "failed") {
        resolve(data);
      }
    };
  });
  worker.postMessage({ type: "import", file, kind: "step", name, key: "worker-test", keepSource: false,
                       workers: importWorkers, threads: false, progressive: false });
  const outcome = await cancelled;
  const cancelMs = Math.round(performance.now() - started);
  worker.terminate();
  await forgetKeptKey("worker-test");
  await post({ file: name, structure: structure.type, structureMs, structureSegments: segments,
               cancelOutcome: outcome.type, cancelled: outcome.cancelled ?? false, cancelMs,
               message: outcome.message ?? "" });
}

// A served folder's gallery (?folder=test-models), measured as the Mac's --gallery-check measures
// its own: in Illustration, Blueprint and Studio, the folder and its first subfolders, every
// alignment group as painted, and how far anything was painted from where the core laid it. Then
// the view is scrolled through its tallest folder while long tasks are counted, and the 3D view's
// frames while the gallery covers it.
// Watches the gallery settle, as the Mac's --gallery-settle does: every 50 ms, where each part is
// drawn (its own box, from its picture's note, or its measured box in construction lines), until
// nothing in view waits and nothing has changed for 3 s, at most 90 s. Counts parts that moved,
// went or came, and scale bars that changed.
async function watchSettle(g, mode) {
  const start = performance.now();
  const partsDrawn = () => {
    const out = new Map(), seen = new Map();
    for (const item of g.core.items) {
      let file, rect = [item.x, item.y, item.width, item.height];
      if (item.kind === Kinds.Picture && (item.flags & ItemFlags.Turn) === 0) {
        file = item.file;
        const note = g.pictureNote(g.core.path(file));
        if (note?.width > 0) {
          const k = item.width / note.width;
          rect = [item.x + note.part[0] * k, item.y + note.part[1] * k, note.part[2] * k, note.part[3] * k];
        }
      } else if (item.kind === Kinds.Rect && (item.flags & ItemFlags.Dashed) !== 0 && item.targetKind === Targets.File) {
        file = item.target;
      } else {
        continue;
      }
      const path = g.core.path(file);
      const n = seen.get(path) ?? 0;
      seen.set(path, n + 1);
      out.set(`${path}#${n}`, rect);
    }
    return out;
  };
  const scaleBars = () => g.core.items.filter((item) => item.kind === Kinds.Text)
    .map((item) => g.core.text(item)).filter((text) => /^[\d.,]+ (mm|m|µm)$/.test(text));
  let previous = new Map(), previousBars = [];
  let moved = 0, went = 0, came = 0, rescaled = 0, changes = 0, samples = 0;
  let firstPart = null, firstChange = null, lastChange = null;
  for (;;) {
    await sleep(50);
    const t = (performance.now() - start) / 1000;
    ++samples;
    const now = partsDrawn(), bars = scaleBars();
    if (firstPart === null && now.size > 0) firstPart = t;
    let changed = false;
    for (const [key, rect] of now) {
      const before = previous.get(key);
      if (!before) {
        if (previous.size > 0) { ++came; changed = true; }
        continue;
      }
      if (rect.some((v, i) => Math.abs(v - before[i]) > 0.5)) { ++moved; changed = true; }
    }
    for (const key of previous.keys()) {
      if (!now.has(key)) { ++went; changed = true; }
    }
    if (previousBars.length > 0 && bars.join() !== previousBars.join()) { ++rescaled; changed = true; }
    if (changed) {
      ++changes;
      firstChange ??= t;
      lastChange = t;
    }
    previous = now;
    previousBars = bars;
    const quiet = t - (lastChange ?? firstPart ?? t);
    if ((t > 1 && g.waitingInView === 0 && quiet >= 3) || t > 90) break;
  }
  const round = (v) => v === null ? -1 : Math.round(v * 100) / 100;
  return { mode, seconds: round((performance.now() - start) / 1000), samples, changes, moved, went, came,
           rescaled, drawnAtEnd: previous.size, factsAtEnd: g.factsKnown, firstPart: round(firstPart),
           firstChange: round(firstChange), lastChange: round(lastChange) };
}

// Back and forward through the browser's history, as its Back button goes: a folder, a subfolder
// in it, a part opened there, then Back, Back, Forward, Forward, and Back and Forward again by the
// masthead's arrows. ?test=gallery&walk=1
async function walkCheck(g, settle) {
  const startUrl = location.href;
  const popped = () => new Promise((resolve) => {
    addEventListener("popstate", () => setTimeout(resolve, 400), { once: true });
  });
  const where = () => ({
    gallery: galleryShown, folder: galleryShown ? g.core.folder : null, files: shownFiles.length,
    selected: g.core.selected === null ? null : g.core.path(g.core.selected), view: g.core.view,
    scroll: Math.round(g.shown().scroll), at: navigation.at, steps: navigation.steps.length,
    back: navigation.canGoBack, forward: navigation.canGoForward, arrows: !masthead.element.querySelector(".arrows").hidden,
  });
  g.setView(0);
  await settle();
  const top = where();
  const plate = g.core.items.find((i) => i.targetKind === Targets.Folder);
  if (!plate) throw new Error("The folder has no subfolder to walk into.");
  g.view.clickTarget(Targets.Folder, plate.target);
  await sleep(700);
  await settle();
  // In the subfolder: Sheet, a file selected and the view scrolled, which Back is to bring back.
  g.setView(1);
  await settle();
  g.view.key(1); // → selects the first file
  g.restore({ ...g.shown(), scroll: 60 });
  const left = where();
  const ready = waitFor(Events.SceneReady);
  g.view.key(4); // ⏎ opens it
  await ready;
  await sleep(300);
  const opened = where();
  const opens = opensStarted;
  history.back();
  await popped();
  const back1 = where();
  const shot = async (name) => {
    if (!params.has("shots")) return;
    await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-walk-${name}`)}`);
    await sleep(1500);
  };
  await shot("gallery");
  history.back();
  await popped();
  const back2 = where();
  history.forward();
  await popped();
  const forward1 = where();
  history.forward();
  await popped();
  const forward2 = { ...where(), opensSince: opensStarted - opens };
  await shot("part");
  masthead.onBack();
  await popped();
  const arrowBack = where();
  masthead.onForward();
  await popped();
  const arrowForward = { ...where(), opensSince: opensStarted - opens };
  const same = (a, b) => a.folder === b.folder && a.selected === b.selected && a.view === b.view &&
                         Math.abs(a.scroll - b.scroll) <= 1;
  const passed = back1.gallery && same(back1, left) && back2.gallery && back2.folder === top.folder &&
                 forward1.gallery && forward1.folder === left.folder && !forward2.gallery &&
                 forward2.opensSince === 0 && arrowBack.gallery && same(arrowBack, left) &&
                 !arrowForward.gallery && arrowForward.opensSince === 0 && location.href === startUrl;
  return { passed, urlKept: location.href === startUrl, top, left, opened, back1, back2, forward1, forward2,
           arrowBack, arrowForward };
}

async function runGalleryTest() {
  const dir = params.get("folder") ?? "test-models";
  const name = dir.split("/").pop();
  let id, listing;
  if (libraryStore.kind === "shell") {
    // On the iPhone: the folder the shell connected from its own storage, walked as the gallery
    // walks it.
    id = (await libraryStore.folders.folders()).find((f) => f.name === name)?.id;
    if (!id) throw new Error(`The shell connected no folder named ${name}.`);
    listing = [];
    for await (const entry of libraryStore.folders.walk(id)) listing.push({ path: entry.path, folder: entry.kind === "folder" });
  } else {
    listing = await (await fetch(`/list?dir=${encodeURIComponent(dir)}`)).json();
    if (!libraryStore.folders.adoptRemote) throw new Error("Run with backend=visit.");
    id = libraryStore.folders.adoptRemote(name, listing, `/viewer/${dir}/`);
  }
  await library.refresh();
  const root = { id, name };
  const g = galleryFor();
  if (params.has("settle")) {
    // ?settle=cold: the folder shown in Plates and watched until it settles (this page's
    // storage starts empty, so cold is what it sees).
    g.setStyle(0);
    g.setView(0);
    const shown = showGallery(root, "");
    await post({ folder: dir, settle: await watchSettle(g, params.get("settle")) });
    await shown;
    return;
  }
  await showGallery(root, "");
  const settle = async () => {
    const started = performance.now();
    while (g.waitingInView > 0 && performance.now() - started < Number(params.get("wait") ?? 240000)) await sleep(250);
    await sleep(400);
    g.settleNow(); // what has arrived, laid out now rather than at the next step
    g.view.repaint();
    await new Promise(requestAnimationFrame);
    return Math.round(performance.now() - started) / 1000;
  };
  if (params.has("walk")) {
    await post({ folder: dir, walk: await walkCheck(g, settle) });
    return;
  }
  const subfolders = [...new Set(listing.filter((e) => e.folder && !e.path.includes("/")).map((e) => e.path))]
    .filter((p) => listing.some((e) => !e.folder && e.path.startsWith(`${p}/`))).sort().slice(0, 3);
  const runs = [];
  let worst = 0, over = 0, deviation = 0;
  // Every alignment group as painted, and how far each item was painted from where the core laid it.
  const measure = () => {
    const { lines, columns } = g.view.measured();
    const result = g.core.check(lines, columns, 0.5);
    const items = g.core.items;
    let off = 0, worstItem = null;
    for (let i = 0; i < items.length; i++) {
      const it = items[i];
      const d = Math.max(Number.isNaN(lines[i]) ? 0 : Math.abs(lines[i] - it.line),
                         it.column && !Number.isNaN(columns[i]) ? Math.abs(columns[i] - it.columnLine) : 0);
      if (d > off) {
        off = d;
        // The item furthest off, to look into: what it is, where laid and where painted.
        worstItem = { kind: it.kind, flags: it.flags, x: it.x, y: it.y, width: it.width, height: it.height,
                      line: it.line, painted: lines[i], column: it.columnLine, paintedColumn: columns[i],
                      lineWidth: it.lineWidth, fontSize: it.fontSize, group: it.group };
      }
    }
    deviation = Math.max(deviation, off);
    worst = Math.max(worst, ...result.over.map((o) => o.spread), 0);
    over += result.over.length;
    // The toolbar fits its room: folded as it must be, never cut off.
    const bar = galleryToolbar.element;
    return { groupsChecked: result.checked, over: result.over, painted: lines.filter((v) => !Number.isNaN(v)).length,
             maxDeviation: Math.round(off * 1000) / 1000, ...(off > 0.1 ? { worstItem } : {}), toolbarCut: Math.max(0, bar.scrollWidth - bar.clientWidth),
             toolbarFold: bar.classList.contains("tighter") ? 2 : bar.classList.contains("tight") ? 1 : 0 };
  };
  // checkViews (a list, "4" or "0,4") runs only those, for looking into one.
  const views = params.has("checkViews") ? params.get("checkViews").split(",").map(Number)
    : params.get("views") === "all" ? [0, 1, 2, 3, 4] : [0, 1];
  // scrollOnly skips the styles' runs, for timing a scroll alone; styles=0 runs Illustration only,
  // to keep a phone's run short.
  const styles = params.has("styles") ? params.get("styles").split(",").map(Number) : [0, 3, 5];
  for (const style of params.has("scrollOnly") ? [] : styles) {
    const next = Object.assign(Object.create(Object.getPrototypeOf(look)), look);
    next.choose(style);
    applyLook(next, { remember: false });
    for (const view of views) {
      g.setView(view);
      for (const path of ["", ...subfolders]) {
        await g.show(root, path);
        g.setView(view);
        await sleep(600); // past any move
        const waited = await settle();
        if (params.has("shots") && path === "") {
          // Whoever runs the browser takes a screenshot while the page waits.
          await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-${dir.replaceAll("/", "-")}-${["plates", "sheet", "ladders", "atlas", "catalogue"][view]}-${style}`)}`);
          await sleep(1500);
        }
        runs.push({ style, view, folder: path, waited, ...measure() });
        if (view === 4) {
          // Catalogue's other spreads: the contents, a plate and its table, the index.
          const { spreads } = g.core.catalogue;
          for (const spread of [...new Set([1, 2, 3, Math.floor(spreads / 2), spreads - 1])].filter((s) => s > 0 && s < spreads)) {
            g.catalogue({ spread });
            await sleep(200);
            await settle();
            if (params.has("shots") && path === "") {
              await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-${dir.replaceAll("/", "-")}-catalogue-${style}-s${spread}`)}`);
              await sleep(1500);
            }
            runs.push({ style, view, spread, folder: path, waited: 0, ...measure() });
          }
        }
        if (view === 3) {
          // Atlas closer in: the districts, then every part named.
          for (const level of [1, 2]) {
            g.atlas({ level });
            await sleep(300);
            await settle();
            runs.push({ style, view, level, folder: path, waited: 0, ...measure() });
          }
        }
      }
    }
  }
  if (params.has("lost")) {
    // The folder drawn, then unreadable, as when the browser's permission lapses: shown again from
    // what was kept, faded, with Reconnect; then readable again.
    g.setView(0);
    await g.show(root, "");
    await settle();
    await sleep(2500); // past the listing being kept
    const folders = libraryStore.folders;
    const { walk, file } = folders;
    const denied = () => { throw new DOMException("The folder cannot be read.", "NotAllowedError"); };
    folders.walk = async function* () { denied(); };
    folders.file = async () => denied();
    g.root = null;
    await g.show(root, "");
    await sleep(3000);
    g.view.repaint();
    await new Promise(requestAnimationFrame);
    const items = g.core.items;
    const pictures = items.filter((i) => i.kind === 2 && !(i.flags & 16));
    const shown = [...g.view.element.querySelectorAll(".gallery-content img.g-picture:not([hidden])")]
      .filter((img) => img.style.visibility !== "hidden" && img.src).length;
    const lost = { items: items.length, faded: items.filter((i) => i.flags & 128).length,
                   card: items.filter((i) => i.flags & 16).length, pictures: pictures.length, picturesShown: shown,
                   ...measure() };
    if (params.has("shots")) {
      await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-lost`)}`);
      await sleep(1500);
    }
    folders.walk = walk;
    folders.file = file;
    await g.reconnected();
    await settle();
    const back = { faded: g.core.items.filter((i) => i.flags & 128).length, items: g.core.items.length };
    await post({ folder: dir, lost, back });
    return;
  }
  if (params.has("poster")) {
    // The folder as a poster in each view: aligned as painted, and drawn as PNG.
    const posters = [];
    const names = ["plates", "sheet", "ladders", "atlas", "catalogue"];
    for (const view of params.get("views") === "all" ? [0, 1, 2, 3, 4] : [0, 1]) {
      await g.show(root, "");
      g.setView(view);
      setGalleryPoster(true);
      await sleep(600);
      await settle();
      const run = { view, ...measure(), contentHeight: Math.round(g.core.contentHeight) };
      const png = await g.view.posterPNG();
      run.pngBytes = png?.size ?? 0;
      // Its PDF too: a page, or in Catalogue the book, a spread a page.
      const pdfStart = performance.now();
      let counted = 0, label = "";
      const pdf = await g.posterPDF((page, pages) => {
        counted++;
        galleryToolbar.savingPDF(`Page ${page} of ${pages}\u2026`); // as the button counts them
        label = galleryToolbar.posterBar.textContent;
      });
      galleryToolbar.savingPDF(null);
      run.pdfPagesCounted = counted;
      run.pdfLabel = label;
      run.pdfBytes = pdf.size;
      run.pdfMs = Math.round(performance.now() - pdfStart);
      await fetch(`/png?type=pdf&label=${encodeURIComponent(`${params.get("label") ?? "web"}-poster-${names[view]}`)}`,
                  { method: "POST", body: pdf });
      if (png) await fetch(`/png?label=${encodeURIComponent(`${params.get("label") ?? "web"}-poster-${names[view]}`)}`, { method: "POST", body: png });
      if (params.has("shots")) {
        await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-poster-screen-${view}`)}`);
        await sleep(1500);
      }
      setGalleryPoster(false);
      posters.push(run);
    }
    await post({ folder: dir, posters, groupsOver: over, maxDeviation: Math.round(deviation * 1000) / 1000 });
    return;
  }
  const g3 = params.has("scrollOnly") ? null : await galleryMotionChecks(g, root, subfolders, measure, settle);
  // Scrolling the tallest folder: long tasks over 50 ms while it moves.
  const tall = params.get("scroll") ?? subfolders.at(-1) ?? "";
  await g.show(root, tall);
  await settle();
  if (params.has("expand")) {
    // Every size band shown whole: "show all" on each, then their pictures.
    for (let band = 0; band < 12; band++) g.view.act(g.core.click(3, band, false));
    await settle();
  }
  const longTasks = [];
  const observer = new PerformanceObserver((list) => {
    for (const entry of list.getEntries()) longTasks.push(Math.round(entry.duration));
  });
  try {
    observer.observe({ type: "longtask", buffered: false });
  } catch {
    // No long tasks reported here.
  }
  const clip = g.view.element.querySelector(".gallery-clip");
  const height = clip.scrollHeight - clip.clientHeight;
  const scrollStarted = performance.now();
  for (let i = 1; i <= 120; i++) {
    clip.scrollTop = (height * i) / 120;
    await new Promise(requestAnimationFrame);
  }
  const scrollMs = Math.round(performance.now() - scrollStarted);
  await sleep(200);
  observer.disconnect();
  // No 3D frames while the gallery covers the view.
  const before = engine.stats().frames;
  await sleep(2000);
  const framesWhileCovered = engine.stats().frames - before;
  // Detail pictures: Catalogue's plate figure, drawn large.
  const details = { galleryBefore: galleryShown };
  if (views.includes(4)) {
    await g.show(root, "");
    g.setView(4);
    g.catalogue({ spread: 2 });
    await settle();
    const detailStart = performance.now();
    const wanted = g.core.details().length;
    while (g.view.detailCount < wanted && performance.now() - detailStart < 60_000) await sleep(200);
    Object.assign(details, { catalogueWanted: wanted, catalogueShown: g.view.detailCount,
                             catalogueSeconds: Math.round(performance.now() - detailStart) / 1000 });
    if (params.has("shots")) {
      await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-detail-catalogue`)}`);
      await sleep(1500);
    }
  }
  // What the person found trying the gallery: Esc with the Look card open closes the card first,
  // and × leaves the gallery.
  const galleryBefore = galleryShown;
  toggleCard(lookCard);
  const lookOpened = !lookCard.element.hidden;
  // Pressed as a key is, at the page's focus: the window's capturing listener sees it first.
  document.body.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", code: "Escape", bubbles: true }));
  const escape = { galleryBefore, lookOpened, lookOpenAfter: !lookCard.element.hidden, galleryAfter: galleryShown };
  masthead.onClose();
  const close = { galleryAfter: galleryShown, viewHidden: g.view.element.hidden,
                  emptyShown: !status.element.hidden };
  await post({ folder: dir, files: listing.filter((e) => !e.folder).length, runs, groupsOver: over,
               window: { escape, close, details },
               worstSpread: worst, maxDeviation: Math.round(deviation * 1000) / 1000,
               scroll: { folder: tall, height: Math.round(height), frames: 120, ms: scrollMs, longTasks,
                         items: g.core.items.length,
                         longest: Math.max(0, ...longTasks) },
               framesWhileCovered, ...(g3 ? { g3 } : {}),
               // Nothing scrolls sideways, the page or the gallery, at any width.
               overflowX: { page: document.scrollingElement.scrollWidth - innerWidth,
                            gallery: clip.scrollWidth - clip.clientWidth, width: innerWidth } });
}

// G3's checks in the page: a heading of Sheet's stays at the top as its block scrolls under it; a
// search fades what it did not find; Peek is painted over the view and aligned; and each move plays
// for as long as the spec says, the selection kept.
async function galleryMotionChecks(g, root, subfolders, measure, settle) {
  const clip = g.view.element.querySelector(".gallery-clip");
  const out = {};
  // Sticky headings, in Sheet at the top, scrolled a third of the way.
  await g.show(root, "");
  g.setView(1);
  await sleep(600);
  await settle();
  clip.scrollTop = Math.round((clip.scrollHeight - clip.clientHeight) / 3);
  await new Promise(requestAnimationFrame);
  await new Promise(requestAnimationFrame);
  const top = clip.getBoundingClientRect().top;
  const items = g.core.items;
  let stuck = null;
  for (const [i, box] of g.view.paintedBoxes()) {
    const item = items[i];
    if (item.kind !== 0 || !(item.stickyUntil > 0)) continue;
    const dy = clip.scrollTop - item.stickyTop;
    if (dy > 0 && dy < item.stickyUntil) {
      // On screen, the band's top sits at the view's top.
      const node = [...clip.querySelectorAll(".g-rect")].find((n) => !n.hidden && Number(n.style.zIndex) === items.length + i);
      stuck = { stickyTop: item.stickyTop, scroll: clip.scrollTop,
                fromViewTop: node ? Math.round((node.getBoundingClientRect().top - top) * 1000) / 1000 : null,
                layoutTop: Math.round(box.y * 1000) / 1000 };
      break;
    }
  }
  out.sticky = { ...stuck, aligned: measure() };
  clip.scrollTop = 0;
  // A search: what it did not find painted at 22%.
  const probe = params.get("search") ?? g.core.path(g.core.wanted()[0]?.file ?? 0).split("/").pop().slice(0, 3);
  g.setSearch(probe);
  await new Promise(requestAnimationFrame);
  if (params.has("shots")) {
    await settle();
    await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-search`)}`);
    await sleep(1500);
  }
  const faded = [...g.view.element.querySelectorAll(".gallery-content > :not([hidden])")].filter((n) => n.style.opacity === "0.22").length;
  out.search = { query: probe, found: g.core.matches, fadedNodes: faded, aligned: measure() };
  g.setSearch("");
  // Peek over the first file of the first subfolder, in Sheet, where → selects a file. A folder
  // shows the view it last showed, so the view is chosen once in it.
  await g.show(root, subfolders[0] ?? "");
  g.setView(1);
  await sleep(600);
  await settle();
  g.view.key(1); // → selects the first file
  g.view.key(5); // Space
  await new Promise(requestAnimationFrame);
  const fixed = g.view.element.querySelectorAll(".gallery-fixed > :not([hidden])").length;
  out.peek = { file: g.core.peeking === null ? null : g.core.path(g.core.peeking), fixedNodes: fixed, aligned: measure() };
  if (params.has("shots")) {
    await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-peek`)}`);
    await sleep(1500);
  }
  // Peek's turntable: its frames come, then → turns the part a frame at a time.
  const turnStart = performance.now();
  while (!g.core.peekTurnable && performance.now() - turnStart < 60_000) await sleep(100);
  await new Promise(requestAnimationFrame);
  const turn = { seconds: Math.round(performance.now() - turnStart) / 1000, turnable: g.core.peekTurnable,
                 aligned: measure() };
  if (params.has("shots")) {
    await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-peek-turn-0`)}`);
    await sleep(1500);
  }
  for (let i = 0; i < 6; i++) g.view.key(1); // a quarter turn, at 24 frames
  turn.frameAfterSix = g.view.turnFrameShown;
  turn.peekingStill = g.core.peeking === null ? null : g.core.path(g.core.peeking);
  if (params.has("shots")) {
    await fetch(`/shot?name=${encodeURIComponent(`${params.get("label") ?? "web"}-gallery-peek-turn-6`)}`);
    await sleep(1500);
  }
  out.peekTurn = turn;
  g.view.key(6); // Esc closes Peek
  // A switch from Plates to Sheet, which shows more: its transition and tracks, and the animations
  // playing. Parts in both fly; those new to Sheet fade in.
  g.setView(0);
  await sleep(700);
  const selected = g.core.selected;
  g.setView(1);
  const t = g.core.transition, tracks = g.core.tracks;
  const playing = document.getAnimations().map((a) => a.effect?.getTiming?.()).filter(Boolean);
  out.switch = {
    transition: { kind: t.kind, duration: t.duration, fadeOut: t.fadeOut },
    fly: tracks.filter((k) => k.kind === 0).length, fadeIn: tracks.filter((k) => k.kind === 1).length,
    flyTiming: [...new Set(tracks.filter((k) => k.kind === 0).map((k) => `${k.delay}+${k.duration}`))],
    fadeTiming: [...new Set(tracks.filter((k) => k.kind === 1).map((k) => `${Math.round(k.delay)}+${Math.round(k.duration)}`))],
    animations: playing.length,
    animationTimings: [...new Set(playing.map((p) => `${Math.round(p.delay)}+${Math.round(p.duration)}`))],
    selectionKept: g.core.selected === selected && selected !== null,
  };
  await sleep(700);
  // Into a folder from its plate, and back out.
  await g.show(root, "");
  g.setView(0);
  await sleep(600);
  await settle();
  const plate = g.core.items.find((i) => i.targetKind === 1);
  if (plate) {
    g.view.act(g.core.click(1, plate.target, false));
    const into = g.core.transition;
    const zoom = document.getAnimations().map((a) => a.effect?.getTiming?.()).filter(Boolean);
    await sleep(600);
    g.view.key(6); // Esc: up again
    const back = g.core.transition;
    out.zoom = { into: { kind: into.kind, duration: into.duration, rect: into.rect.map(Math.round) },
                 out: { kind: back.kind, duration: back.duration, rect: back.rect.map(Math.round) },
                 animations: zoom.length, animationTimings: [...new Set(zoom.map((p) => `${Math.round(p.delay)}+${Math.round(p.duration)}`))] };
    await sleep(600);
  }
  return out;
}

// Waits for an imported file's scene, zooms in on the middle of the view, and reports how many
// triangles refinement brought, and how long after the view settled they were all in.
async function runRefineTest() {
  const ready = await waitFor(Events.SceneReady);
  if (ready.kind === Events.Failed) throw new Error(ready.message);
  await sleep(1500);
  const before = engine.stats().triangles;
  const { Pointer, Buttons } = await import("./engine.js");
  for (let i = 0; i < Number(params.get("zoom") ?? 6); ++i) {
    engine.pointer(Pointer.Scroll, Buttons.None, canvas.width / 2, canvas.height / 2, 120);
    await new Promise(requestAnimationFrame);
  }
  // Refinement starts once the view has been still a moment, and may run several jobs, finest
  // first; a job's segments can all come at its end, and count once a frame has drawn them. Done
  // after 3 s with no job running and the count steady.
  const zoomed = performance.now();
  let triangles = before, changed = zoomed, quietFrom = zoomed + 3000;
  const patience = Number(params.get("wait") ?? 120000);
  while (performance.now() - zoomed < patience) {
    await sleep(100);
    const now = engine.stats().triangles;
    if (now !== triangles) {
      triangles = now;
      changed = performance.now();
    }
    if (refinement) quietFrom = performance.now();
    if (performance.now() - Math.max(changed, quietFrom) >= 3000) break;
  }
  await post({ before, after: triangles, refinedMs: triangles === before ? null : Math.round(changed - zoomed),
               workers: importWorkers, refinements });
}

// What labels cost on this device, for the iOS shell's `loopback:viewer:model=ple120&test=labels`:
// the same turn of the view, a step a frame, with no layer and with `pins` labelled pins (500
// unless asked) scattered through the model's box, as E4.2 timed them natively. Each turn's frame
// intervals and the frames drawn are reported; the layer stays shown afterwards, to look at.
async function runLabelsTest() {
  const ready = await waitFor(Events.SceneReady);
  if (ready.kind === Events.Failed) throw new Error(ready.message);
  await sleep(1500);
  const { Pointer, Buttons } = await import("./engine.js");
  const { kTones } = await import("./structure.js");
  const count = Number(params.get("pins") ?? 500);
  const steps = Number(params.get("steps") ?? 360);
  const { min, max } = engine.sceneInfo();
  let seed = 7;
  const random = () => (seed = (seed * 1103515245 + 12345) % 2147483648) / 2147483648;
  const items = Array.from({ length: count }, (_, i) => ({
    id: `p${i}`, title: `Check ${i}`, label: `Check ${i}${"abcdefg".slice(0, i % 8)}`, tone: kTones[i % 6],
    shapes: [{ kind: "point", at: min.map((low, axis) => low + (max[axis] - low) * random()) }],
  }));
  const percentile = (sorted, q) => sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))];
  const round = (ms) => Math.round(ms * 100) / 100;
  // A drag across the view, a few points a frame: the turn a person makes.
  const turn = async () => {
    const x = canvas.width / 2, y = canvas.height / 2, step = canvas.width / steps;
    const drawn = engine.stats().frames;
    engine.pointer(Pointer.Down, Buttons.Left, x - canvas.width / 4, y);
    const times = [];
    for (let i = 0; i < steps; ++i) {
      engine.pointer(Pointer.Move, Buttons.Left, x - canvas.width / 4 + (i + 1) * step / 2, y);
      times.push(await new Promise(requestAnimationFrame));
    }
    engine.pointer(Pointer.Up, Buttons.Left, x + canvas.width / 4, y);
    const intervals = times.slice(1).map((t, i) => t - times[i]).sort((a, b) => a - b);
    await sleep(500);
    return { frames: engine.stats().frames - drawn, intervalMs: [0.5, 0.9, 0.99].map((q) => round(percentile(intervals, q))),
             longest: round(intervals.at(-1)), late: intervals.filter((ms) => ms > 20).length,
             gpuMs: round(engine.stats().gpuMs) };
  };
  await turn(); // warm
  const none = await turn();
  const reported = waitForReport("labels-test");
  engine.setAnnotations(JSON.stringify({ schema: "geometryview.annotations/1", id: "labels-test", title: "Labels",
                                         items }));
  const report = JSON.parse((await reported).message ?? "{}");
  await sleep(1000);
  await turn(); // warm
  const labelled = await turn();
  await post({ pins: count, steps, canvas: [canvas.width, canvas.height], targets: report.targets ?? null,
               none, labelled, ...(params.has("again") ? { again: await turn() } : {}) });
}

// What extensions inside the viewer do on this device, for the iOS shell's
// `loopback:viewer:model=ple120-kinds&test=extensions`, with no launcher: their sandbox, the
// geometry queries asked from inside, the hooks' answers timed and split, an HTML panel, and one
// stopped when busy. Each extension says what it found in a panel of its own; one report is posted.
// `steps` moves the pointer fewer times, where a hidden view (a WebKit harness) is slow to.
async function runExtensionsTest() {
  const ready = await waitFor(Events.SceneReady);
  if (ready.kind === Events.Failed) throw new Error(ready.message);
  await sleep(1500);
  const extensions = window.geometryViewExtensions;
  const round = (ms) => Math.round(ms * 100) / 100;
  // Each extension says what it found in a panel, its JSON split over text rows, as the programs
  // the page is given to show.
  const said = new Map(), clients = new Map();
  // The first starts the host: its hub, frame and Worker.
  let started = performance.now();
  await extensions.start({ id: "dev.first", name: "first", version: "1", module: "export function activate() {}" });
  const firstMs = round(performance.now() - started);
  await extensions.stop("dev.first");
  const programs = handlers.programs;
  handlers.programs = async (params) => {
    for (const program of params?.programs ?? []) {
      clients.set(program.name, program.client);
      for (const panel of program.panels ?? []) {
        const text = (panel.rows ?? []).map((row) => row.text ?? "").join("");
        const found = /^@([a-z]+)(\{.*\})@$/s.exec(text);
        if (found) said.set(found[1], JSON.parse(found[2]));
      }
    }
    return programs(params);
  };
  // What extension `id` said, once it has, or that it timed out; `stop` stops it then.
  const found = async (id, { ms = 30000, stop = true } = {}) => {
    for (const end = performance.now() + ms; performance.now() < end && !said.has(id);) await sleep(50);
    if (stop) await extensions.stop(`dev.${id}`);
    return said.get(id) ?? { timedOut: true };
  };
  const tell = (id) => `{
    const text = "@${id}" + JSON.stringify(r) + "@";
    const rows = [];
    for (let at = 0; at < text.length; at += 900) rows.push({ kind: "text", text: text.slice(at, at + 900) });
    await viewer.request("panels.set", { id: "r", title: "R", rows });
  }`;
  // How the page is isolated: by its headers, or, served as GitHub Pages serves it, by its worker.
  const report = { firstMs, isolated: { headers: self.crossOriginIsolated && !navigator.serviceWorker?.controller,
                                        worker: self.crossOriginIsolated && !!navigator.serviceWorker?.controller } };

  // Its sandbox: an origin of its own, none of the page's storage, no network but what it lists,
  // nothing a program outside alone may do, and WebAssembly.
  const sandbox = `export async function activate(viewer) {
    const r = { protocol: viewer.welcome.protocol, origin: self.origin, budgetMs: viewer.welcome.hooks?.budgetMs };
    try { indexedDB.open("library"); r.idb = "opened"; } catch (e) { r.idb = e.name; }
    try { await navigator.storage.getDirectory(); r.opfs = "opened"; } catch (e) { r.opfs = e.name; }
    try { await fetch(${JSON.stringify(location.origin + "/viewer/index.html")}, { mode: "no-cors" }); r.page = "reached"; }
    catch (e) { r.page = "refused"; }
    try { await viewer.request("open", { path: "/etc/hosts" }); r.open = "opened"; } catch (e) { r.open = e.code; }
    try { await WebAssembly.instantiate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0])); r.wasm = "ran"; } catch (e) { r.wasm = e.name; }
    ${tell("sandbox")}
  }`;
  started = performance.now();
  await extensions.start({ id: "dev.sandbox", name: "sandbox", version: "1", module: sandbox });
  report.startMs = round(performance.now() - started);
  report.sandbox = await found("sandbox");

  // The geometry queries, asked from inside, of the gearbox: as gcli measure answers them on a Mac.
  const queries = `export function activate(viewer) { setTimeout(() => measure(viewer), 0); }
  async function measure(viewer) {
    const r = {};
    const timed = async (method, params) => {
      const started = performance.now();
      try {
        const answer = await Promise.race([viewer.request(method, params),
          new Promise((_, no) => setTimeout(() => no(new Error("no answer in 15 s")), 15000))]);
        return { ms: performance.now() - started, answer };
      } catch (e) { return { ms: performance.now() - started, error: { code: e.code, message: e.message } }; }
    };
    const root = "planetary_neugart_ple_3stage";
    const box = await timed("scene.box", { nodes: [0] });
    r.box = box.error ?? { ms: box.ms, ...box.answer.boxes[0] };
    const faces = await timed("scene.faces", { node: 2 });
    r.faces = faces.error ?? { ms: faces.ms, count: faces.answer.faces.length,
      area: faces.answer.faces.reduce((sum, f) => sum + f.area, 0),
      kinds: faces.answer.faces.reduce((k, f) => ({ ...k, [f.kind ?? "none"]: (k[f.kind ?? "none"] ?? 0) + 1 }), {}) };
    const mesh = await timed("scene.mesh", { node: 2 });
    r.mesh = mesh.error ?? { ms: mesh.ms, positions: mesh.answer.positions.length, triangles: mesh.answer.triangles.length,
                             faceIds: mesh.answer.faceIds.length };
    const packed = await timed("scene.mesh", { node: 2, encoding: "base64" });
    r.packed = packed.error ?? { ms: packed.ms, positions: atob(packed.answer.positions).length / 4 };
    const apart = await timed("scene.distance", { a: { names: [root, "stage1"] }, b: { names: [root, "stage3"] } });
    r.distance = apart.error ?? { ms: apart.ms, distance: apart.answer.distance };
    const whole = await timed("scene.distance", { a: { names: [root, "housing"] }, b: { names: [root, "stage2"] } });
    r.housing = whole.error ?? { ms: whole.ms, distance: whole.answer.distance };
    const view = await viewer.request("camera.get");
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    const at = await timed("scene.at", { x, y });
    r.at = at.error ?? { ms: at.ms, part: at.answer.part, normal: at.answer.normal, path: Boolean(at.answer.path) };
    ${tell("queries")}
  }`;
  await extensions.start({ id: "dev.queries", name: "queries", version: "1", module: queries });
  report.queries = await found("queries", { ms: 60000 });

  // The hooks, answered inside: hover's as the pointer crosses the model, then click's. Each is
  // timed from the page's ask to the answer reaching it, and split where it was heard inside (the
  // clocks of page and Worker agree, both counting from 1970). And the way there and back with
  // nothing drawing: a request of the extension's, answered by the page while the view is still.
  const now = () => performance.timeOrigin + performance.now();
  const asks = new Map(), answers = new Map(), frames = [];
  const send = sendProtocolEvent;
  sendProtocolEvent = (event, params) => {
    if (event === "hook.ask") asks.set(params.ask, { point: params.point, at: now() });
    send(event, params);
  };
  const answer = handlers["hook.answer"];
  handlers["hook.answer"] = async (params) => {
    answers.set(params?.ask, now());
    return answer(params);
  };
  const hooks = `export function activate(viewer) {
    const heard = { hover: [], click: [] };
    const off = [];
    viewer.on("hooks.off", ({ point, why }) => off.push({ point, why, at: performance.timeOrigin + performance.now() }));
    viewer.handle("hook.hover", ({ under }) => {
      heard.hover.push(performance.timeOrigin + performance.now());
      return under.path ? { show: [{ target: { occurrence: under.path }, colour: "#ff0000", lit: true }] } : {};
    });
    viewer.handle("hook.click", () => { heard.click.push(performance.timeOrigin + performance.now()); return { default: true }; });
    viewer.on("command", async ({ command }) => {
      if (command !== "report") return;
      const still = [];
      for (let i = 0; i < 40; ++i) {
        const started = performance.now();
        await viewer.request("camera.get");
        still.push(Math.round((performance.now() - started) * 100) / 100);
      }
      const r = { heard, off, still };
      ${tell("hooks")}
    });
    viewer.request("commands.set", { commands: [{ id: "report", title: "Report" }] });
    viewer.request("hooks.set", { points: ["hover", "click"] });
  }`;
  await extensions.start({ id: "dev.hooks", name: "hooks", version: "1", module: hooks });
  await sleep(500);
  const { Pointer, Buttons } = await import("./engine.js");
  const steps = Number(params.get("steps") ?? 240);
  let last = performance.now();
  for (let i = 0; i < steps; ++i) {
    engine.pointer(Pointer.Move, Buttons.None, canvas.width * (0.2 + 0.6 * i / steps),
                   canvas.height * (0.35 + 0.3 * Math.abs(Math.sin(i / 20))));
    // A frame's move, or 20 ms's where the view is hidden and draws none.
    await Promise.race([new Promise(requestAnimationFrame), sleep(20)]);
    frames.push(performance.now() - last);
    last = performance.now();
  }
  engine.pointer(Pointer.Leave, Buttons.None, 0, 0);
  await sleep(500);
  for (let i = 0; i < 10; ++i) {
    const x = canvas.width * (0.45 + 0.01 * i), y = canvas.height / 2;
    engine.pointer(Pointer.Down, Buttons.Left, x, y);
    await sleep(30);
    engine.pointer(Pointer.Up, Buttons.Left, x, y);
    await sleep(400);
  }
  // The extension's report, asked for as a command is.
  sendProtocolEvent("command", { client: clients.get("hooks"), command: "report" });
  const heard = await found("hooks", { ms: 20000 });
  sendProtocolEvent = send;
  handlers["hook.answer"] = answer;
  const ms = (list) => {
    const sorted = list.filter(Number.isFinite).sort((a, b) => a - b);
    const at = (q) => round(sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))] ?? NaN);
    return { n: sorted.length, p50: at(0.5), p90: at(0.9), max: round(sorted.at(-1) ?? NaN) };
  };
  const split = (point) => {
    const asked = [...asks].filter(([, a]) => a.point === point);
    const inside = heard[point] ?? heard.heard?.[point] ?? [];
    const there = [], back = [], whole = [];
    asked.forEach(([id, a], i) => {
      const done = answers.get(id);
      if (done !== undefined) whole.push(done - a.at);
      if (inside[i] !== undefined) {
        there.push(inside[i] - a.at);
        if (done !== undefined) back.push(done - inside[i]);
      }
    });
    return { asked: asked.length, answered: whole.length, whole: ms(whole), there: ms(there), back: ms(back),
             late: whole.filter((t) => t > (point === "hover" ? 4 : 16)).length };
  };
  report.hooks = { hover: split("hover"), click: split("click"), off: heard.off ?? null, still: ms(heard.still ?? []),
                   frames: ms(frames) };

  // An HTML panel: beside the view, sandboxed, off the network, with the viewer's fonts.
  const page = `<script>
    const found = { origin: self.origin };
    try { parent.document; found.parent = "reached"; } catch (e) { found.parent = e.name; }
    fetch(${JSON.stringify(location.origin + "/viewer/index.html")}, { mode: "no-cors" })
      .then(() => { found.fetch = "reached"; }, () => { found.fetch = "refused"; });
    geometryView.onmessage = async (message) => {
      await document.fonts.ready;
      await new Promise((d) => setTimeout(d, 200));
      found.fonts = document.fonts.check("12px 'Plex Mono'");
      geometryView.post({ pong: message.ping, found });
    };
  </script><p>Controls</p>`;
  const panel = `export function activate(viewer) { setTimeout(() => show(viewer), 0); }
  async function show(viewer) {
    let r = null;
    viewer.on("html.message", ({ message }) => { r = message; });
    await viewer.request("html.show", { id: "controls", title: "Controls", html: ${JSON.stringify(page)}, height: 150 });
    await viewer.request("html.post", { id: "controls", message: { ping: 3 } });
    for (let i = 0; i < 200 && !r; ++i) await new Promise((d) => setTimeout(d, 50));
    ${tell("panel")}
  }`;
  await extensions.start({ id: "dev.panel", name: "panel", version: "1", module: panel });
  await sleep(500);
  const card = document.querySelector(".html-panels .html-panel");
  const frame = card?.querySelector("iframe");
  const rect = card?.getBoundingClientRect();
  const shown = { title: card?.querySelector(".title")?.textContent ?? null, sandbox: frame?.getAttribute("sandbox") ?? null,
                  height: frame ? Math.round(frame.getBoundingClientRect().height) : null,
                  card: rect ? [rect.left, rect.top, rect.width, rect.height].map(Math.round) : null,
                  window: [innerWidth, innerHeight] };
  report.panel = { said: await found("panel"), ...shown };

  // Busy for 5 seconds on end: stopped, and said why.
  started = performance.now();
  await extensions.start({ id: "dev.busy", name: "busy", version: "1",
                           module: "export function activate() { setTimeout(() => { for (;;) {} }, 100); }" });
  let busy = null;
  while (performance.now() - started < 12000 && busy?.state !== "stopped") {
    busy = extensions.list().find((e) => e.id === "dev.busy");
    await sleep(100);
  }
  report.busy = { state: busy?.state ?? null, why: busy?.why ?? null, seconds: round((performance.now() - started) / 1000) };
  handlers.programs = programs;
  await post(report);
}

// The page's calls into the engine while a test watches, each named with its time in ms since
// the watch began: whatever wakes a view that should be still, short of the engine's own clock.
function watchEngineCalls() {
  const calls = [];
  let since = null;
  const prototype = Object.getPrototypeOf(engine);
  for (const name of Object.getOwnPropertyNames(prototype)) {
    const original = Object.getOwnPropertyDescriptor(prototype, name).value;
    if (name === "constructor" || name === "stats" || typeof original !== "function") continue;
    engine[name] = function (...args) {
      if (since !== null && calls.length < 20) calls.push(`${name}@${Math.round(performance.now() - since)}`);
      return original.apply(this, args);
    };
  }
  return {
    start() { calls.length = 0; since = performance.now(); },
    stop() { since = null; return calls.slice(); },
  };
}

// Waits for the scene, then measures: frames submitted while nothing happens, frames while the
// pointer drags the view, hover picks, and the memory held.
async function runTest() {
  const opened = performance.now();
  const ready = await waitFor(Events.SceneReady);
  if (ready.kind === Events.Failed) throw new Error(ready.message);
  const loadMs = performance.now() - opened;
  const watch = watchEngineCalls();
  await sleep(1500);
  const settled = engine.stats();
  watch.start();
  await sleep(3000);
  const idle = engine.stats();
  const idleCalls = watch.stop();
  // A drag across the middle, one move per frame for 2 s.
  const { width, height } = canvas;
  const { Pointer, Buttons } = await import("./engine.js");
  engine.pointer(Pointer.Down, Buttons.Left, width / 2, height / 2);
  const dragStart = engine.stats();
  const started = performance.now();
  for (let i = 1; i <= 120; ++i) {
    engine.pointer(Pointer.Move, Buttons.None, width / 2 + i * 4, height / 2 + i);
    await new Promise(requestAnimationFrame);
  }
  engine.pointer(Pointer.Up, Buttons.Left, width / 2 + 480, height / 2 + 120);
  const dragMs = performance.now() - started;
  const dragged = engine.stats();
  // Hover over the middle, where the model is.
  engine.pointer(Pointer.Move, Buttons.None, width / 2, height / 2);
  watch.start();
  await sleep(1000);
  const hover = engine.stats();
  await sleep(2000);
  const after = engine.stats();
  const afterCalls = watch.stop();
  if (!params.has("nosnapshot")) await postSnapshot();
  await post({
    width, height, startupMs, loadMs: Math.round(loadMs),
    idleFrames: idle.frames - settled.frames, idleSettledFrames: idle.settledFrames - settled.settledFrames,
    looping: idle.looping, loopCause: idle.loopCause, idleCalls,
    dragFrames: dragged.frames - dragStart.frames, dragMs: Math.round(dragMs),
    gpuMs: dragged.gpuMs, hovered: hover.hovered,
    settledAfterDrag: after.settledFrames - dragged.settledFrames,
    loopingAfter: after.looping, loopCauseAfter: after.loopCause, afterCalls,
    bufferMB: after.bufferMB, targetMB: after.targetMB, heapMB: after.heapMB,
    triangles: after.triangles, read: engine.lastRead,
    // The toolbar's tools that show, by name: what folds into More on this screen.
    tools: [...toolbar.element.querySelectorAll("[data-tool]")].filter((e) => e.getClientRects().length > 0)
      .map((e) => e.dataset.tool),
  });
}
