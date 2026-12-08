// The viewer's scripted checks, which the page (viewer.js) imports only with ?test=: each drives
// the page as a person would, measures it, and posts a report: to the server that served it
// (Tools/web_report.mjs, Launcher/test/hosted.test.mjs), or to the iOS shell's census.
//
// viewer/?test=idle&label=...   the view idle, dragged and hovered (runTest)
// viewer/?test=<check>          import, library, refine, thumbs, worker, gallery, labels, extensions
//
// What they read of the page comes from viewer.js's exports, live as the page changes it; what
// they change of it, through its forChecks.

import { Events } from "./engine.js";
import { Flags as ItemFlags, Kinds, Targets } from "./gallery-core.js";
import { forget as forgetKeptKey } from "./kept.js";
import { libraryEntries } from "./library.js";
import { applyLook, canvas, engine, errors, fixtureAt, galleryFor, galleryShown,
         galleryToolbar, handlers, importing, importStarted, importWorkers, lastImport, library, libraryStore,
         look, lookCard, masthead, model, moved, names, navigation, openFromFolder, opensStarted, params,
         phone, refinement, refinements, reopenRecent, run, samples, sendProtocolEvent, setGalleryPoster,
         showConnected, showGallery, showLibrary, shownFiles, shownLayers, startupMs, status, structure,
         toggleCard, toolbar, waitFor, waitForReport, forChecks, sleep } from "./viewer.js";

/// Runs the check `test` names, and posts its report, or why it failed.
export function runCheck(test) {
  if (test === "import") runImportTest().catch((error) => post({ error: error.message }));
  else if (test === "library") runLibraryTest().catch((error) => post({ error: error.message }));
  else if (test === "refine") runRefineTest().catch((error) => post({ error: error.message }));
  else if (test === "thumbs") runThumbsTest().catch((error) => post({ error: error.message }));
  else if (test === "worker") runWorkerTest().catch((error) => post({ error: error.message }));
  else if (test === "gallery") runGalleryTest().catch((error) => post({ error: error.message, stack: error.stack }));
  else if (test === "labels") runLabelsTest().catch((error) => post({ error: error.message, stack: error.stack }));
  else if (test === "extensions") runExtensionsTest().catch((error) => post({ error: error.message, stack: error.stack }));
  else runTest().catch((error) => post({ error: error.message }));
}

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
//
// It touches only what it made: its folder, its file's kept import and its Recent entry. The
// person's Recent is put back as it found it, a file of the same name's entry included.
async function runLibraryTest() {
  const name = params.get("file") ?? "pack.step";
  const stem = name.replace(/\.[^.]*$/, "");
  const besideLayer = (title) => JSON.stringify({ schema: "geometryview.annotations/1", id: "beside", title,
                                                  model: { name }, items: [{ id: "a", title: "A" }] });
  const layersShown = () => shownLayers.layers.map((l) => `${l.id}:${l.title}`).sort();
  const keptBefore = (await libraryEntries()).map((e) => e.name);
  const recentBefore = [...await libraryStore.recent()];
  let id;
  if (libraryStore.kind === "shell") {
    id = (await libraryStore.folders.folders()).find((f) => f.name === "library-test")?.id;
    if (!id) throw new Error("The shell connected no test folder.");
  } else {
    const bytes = await (await fetch(fixtureAt(`step/${name}`))).blob();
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
  // Its file's kept import, from an earlier run, so the first open imports it.
  const ownKey = await forChecks.keyInFolder(id, `sub/${name}`);
  if (!params.has("keep")) await forgetKeptKey(ownKey);
  const listed = (await libraryStore.folders.list(id, "")).map((e) => e.name).sort();
  // A gallery's walk: its folders and model files, by path.
  const walked = [];
  for await (const entry of libraryStore.folders.walk(id)) walked.push(`${entry.kind}:${entry.path}`);

  forChecks.forgetLastImport();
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

  forChecks.forgetLastImport();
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
    await libraryStore.forget(name);
    await forgetKeptKey(ownKey);
    const opfs = await navigator.storage.getDirectory();
    await opfs.removeEntry("library-test", { recursive: true }).catch(() => {});
  }
  // The person's Recent as it was, oldest first, so each goes back in its place.
  for (const entry of [...recentBefore].reverse()) await libraryStore.remember(entry);
  await library.refresh();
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
  const blobs = await Promise.all(files.map(async (f) => (await fetch(fixtureAt(`${f}.geoblob`))).blob()));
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
  const file = new File([await (await fetch(fixtureAt(`step/${name}`))).blob()], name);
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
  forChecks.sendProtocolEvent = (event, params) => {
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
  forChecks.sendProtocolEvent = send;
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
