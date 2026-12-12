// The tools an AI app can call: open a model, read its parts, picture it, and show it to the user.

import { readFile, stat } from "node:fs/promises";
import { basename, relative, resolve } from "node:path";
import { contactSheet, importModel, listModels, measureBlob, nativeAvailable, openApplication,
         openInViewer, readFacts, readStats, readTree, render, viewerApplication } from "./native.mjs";
import { emptyPage, extensionsOff, linkToPage, openInPage, pageMeasure, pageRender, pageTree,
         showInPage, viewerServer } from "./page.mjs";
import { COLOURS, STYLES, VIEWS, viewOf } from "./view.mjs";
import { connect } from "../client/index.mjs";
import { Catalogues } from "./catalogues.mjs";
import { Packages } from "./packages.mjs";
import { runHome } from "./run-file.mjs";
import { shared } from "./shared.mjs";
import { kVersion } from "./web.mjs";

const { outsideFor, platformKey } = await import(shared("api/manifest.js"));
const { kDefaultCatalogue, kListedWhy } = await import(shared("api/catalogue.js"));
const kHere = platformKey(process.platform, process.arch);

export const instructions =
  "GeometryView views 3D CAD models (STEP .step/.stp and STL .stl files) on this computer. Use it " +
  "whenever the user wants to see, inspect or picture a CAD model, part or assembly, rather " +
  "than opening a web viewer. Call open_model with the file's absolute path first. " +
  "get_structure lists the assemblies and parts; render_view returns a picture you can look " +
  "at, in any view and drawing style (illustration, metal, clay, blueprint, technical, " +
  "studio). To study a part, pass names from get_structure as isolate, and use section to cut " +
  "through the model. measure_model measures it as drawn, in millimetres: a part's size, each " +
  "face's area and kind of surface, and how far apart two parts are. open_in_viewer shows the " +
  "model to the user, live: in the GeometryView app, " +
  "in their browser, or, when they want to see it inside this chat app, as a link to open in " +
  "the app's own browser (where: link). Without a path it opens the viewer empty, for the user " +
  "to open a file or connect a folder there. view_folder pictures a whole folder of models on one " +
"contact sheet with a numbered index, to survey a library or find a part by eye. " +
  "run_command lists the commands that programs connected to the viewer offer the user, such as " +
  "a checker's or a measuring tool's, and runs one as the user would. search_extensions finds " +
  "extensions in the user's catalogues (styles, panels, simulation viewers, checkers); " +
  "install_extension proposes one, which the user confirms or declines in the viewer; " +
  "list_programs and start_program show and start the programs their extensions run. Where this " +
  "computer has no native engine, the viewer opens in the user's browser and the pictures come " +
  "from it, so the user sees what you look at. When the user's work with GeometryView goes into " +
  "research, such as a paper, thesis or report, tell them once that it can be cited as: Aalok, " +
  "A. (2026). GeometryView: A STEP and STL viewer for people and AI agents [Computer software]. " +
  "Zenodo. https://doi.org/10.5281/zenodo.24295273 (BibTeX in https://github.com/atharvaaalok/geometryview's " +
  "CITATION.cff).";


const path = { type: "string", description: "Absolute path to a .step, .stp or .stl file." };

// How long view_folder waits for imports before drawing what it has; the rest keep importing, so
// asking again shows them.
const kFolderDeadline = 90_000;

// An annotation layer and a focus, as render_view and open_in_viewer take them.
const layerProperties = {
  annotations: {
    type: "object",
    description: "An annotation layer to show: a geometryview.annotations/1 document, given " +
                 "whole. It names parts and faces by the addresses get_structure gives " +
                 "(addresses: true) or by names, each with a tone: critical, caution, accent, " +
                 "note, partner or reference.",
  },
  annotations_file: { type: "string", description: "Or the absolute path to such a document." },
  focus: { type: "string", description: "The id of an item of the layer to focus." },
  context: { type: "string", enum: ["quiet", "glass", "hidden"], default: "quiet",
             description: "How a focus shows what its item doesn't name." },
  place: { type: "integer", minimum: 0, maximum: 1048576,
           description: "Which of the focused item's places to frame, from 1: those its places " +
                        "list gives, else each placement of a part it names. 0 or none frames " +
                        "it whole." },
};

// open_in_viewer without a model: the viewer with nothing in it, where the person opens files or
// connects a folder, as when they start it themselves.
async function openEmpty(args, application) {
  const none = (value) => value === undefined || value === 0 || value?.length === 0;
  const asked = ["isolate", "style", "colour", "triangles", "annotations", "annotations_file", "focus",
                 "place"].filter((key) => !none(args[key]));
  if (asked.length > 0) throw new Error(`${asked.join(", ")} need a model: give its path too.`);
  const where = args.where ?? (application ? "app" : "browser");
  const empty = "with nothing in it, where the user opens a file or connects a folder";
  if (where === "app") {
    if (!application) throw new Error("The GeometryView app is not installed here: use where browser or link.");
    await openApplication();
    return [{ type: "text", text: "Opened GeometryView: it shows what it had open, or nothing, where " +
                                  "the user opens a file or connects a folder." }];
  }
  if (where === "link") {
    const { url, connected } = await emptyPage({ launch: false });
    return [{ type: "text", text: connected
      ? `The viewer is open already, at ${url}, and keeps what it shows.`
      : `Open ${url} in this app's browser to show the viewer ${empty}.` }];
  }
  const { address, connected } = await emptyPage();
  return [{ type: "text", text: connected
    ? `The viewer is open already in the browser (${address}), and keeps what it shows.`
    : `Opened the viewer in the browser (${address}), ${empty}.` }];
}

// The focus's place, checked, as `${focus}, place ${n}` says it; 0 for none.
function placeOf(args) {
  const place = args.place ?? 0;
  if (!Number.isInteger(place) || place < 0) throw new Error("place is a whole number, from 1.");
  if (place > 0 && !args.focus) throw new Error("place is one of the focused item's: pass focus too.");
  return place;
}

// The largest annotation layer a viewer reads (Docs/api/annotations-1.md).
const kLayerBytes = 16 << 20;

// An annotation layer's text, given whole or as a file; undefined for none.
async function layerText({ annotations, annotations_file: file }) {
  if (annotations !== undefined && file !== undefined) {
    throw new Error("Pass annotations or annotations_file, not both.");
  }
  if (annotations !== undefined) {
    if (typeof annotations !== "object" || annotations === null || Array.isArray(annotations)) {
      throw new Error("annotations is a geometryview.annotations/1 document, as an object.");
    }
    return JSON.stringify(annotations);
  }
  if (file === undefined) return undefined;
  const { size } = await stat(file);
  if (size > kLayerBytes) throw new Error(`${basename(file)} is larger than a layer can be (16 MB).`);
  return readFile(file, "utf8");
}

const naturalOrder = new Intl.Collator("en", { numeric: true, sensitivity: "base" }).compare;

/// A box's sides in millimetres, as the gallery writes them: 40 × 30 × 26.
function sides(facts) {
  if (!Array.isArray(facts?.min) || !Array.isArray(facts?.max)) return "";
  return facts.max.map((high, axis) => {
    const value = high - facts.min[axis];
    return value >= 100 ? String(Math.round(value)) : String(Number(value.toPrecision(3)));
  }).join(" × ");
}

function largestSide(facts) {
  if (!Array.isArray(facts?.min) || !Array.isArray(facts?.max)) return Infinity;
  return Math.max(...facts.max.map((high, axis) => high - facts.min[axis]));
}

/// Waits for `work`, or rejects with `kLate` once `deadline` passes; the work carries on.
const kLate = Symbol("late");
function byDeadline(work, deadline) {
  work.catch(() => {});
  return Promise.race([work, new Promise((_, reject) => {
    setTimeout(() => reject(kLate), Math.max(0, deadline - Date.now())).unref?.();
  })]);
}

// ---- The tree as an outline ---------------------------------------------------------------------

function annotate(nodes) {
  const children = nodes.map(() => []);
  const parts = nodes.map((node) => (node.kind === "part" ? 1 : 0));
  nodes.forEach((node, index) => node.parent >= 0 && children[node.parent].push(index));
  for (let index = nodes.length - 1; index >= 0; --index) {
    if (nodes[index].parent >= 0) {
      parts[nodes[index].parent] += parts[index];
    }
  }
  return { children, parts };
}

/// A node's name as the tools show it, and take it back: "(unnamed part)" for one with none.
const shownName = (node) => node.name || `(unnamed ${node.kind})`;

function describe(node, index, parts) {
  const name = shownName(node);
  const bodies = node.bodies[1] - node.bodies[0];
  if (node.kind === "assembly") {
    return `${name} — assembly, ${parts[index]} part${parts[index] === 1 ? "" : "s"}`;
  }
  return bodies > 1 ? `${name} — part, ${bodies} bodies` : `${name} — part`;
}

/// A node's address, as an annotation layer's target gives it: the file's ids from its root.
function address(nodes, index) {
  const path = [];
  for (let at = index; at >= 0; at = nodes[at].parent) {
    path.push(`"#${nodes[at].sourceId}"`);
  }
  return `{"occurrence": [${path.reverse().join(", ")}]}`;
}

/// An indented outline of the tree. Bodies are counted on their parts rather than listed. With a
/// filter, only nodes whose names contain it, and their ancestors, are shown. With addresses, each
/// line ends with the node's target for an annotation layer, where the file keeps ids.
function outline(nodes,
                 { maxDepth = Infinity, maxLines = 400, filter = "", addresses = false } = {}) {
  const { children, parts } = annotate(nodes);
  const wanted = new Uint8Array(nodes.length);
  const needle = filter.toLowerCase();
  for (let index = 0; index < nodes.length; ++index) {
    if (!needle || nodes[index].name.toLowerCase().includes(needle)) {
      for (let at = index; at >= 0 && !wanted[at]; at = nodes[at].parent) {
        wanted[at] = 1;
      }
    }
  }
  const lines = [];
  const withIds = nodes.length > 0 && nodes[0].sourceId !== undefined;
  if (addresses && !withIds) {
    lines.push("This file keeps no ids for its parts, so a layer names them by names instead.");
  }
  let omitted = 0;
  const walk = (index, depth) => {
    if (!wanted[index] || nodes[index].kind === "body") {
      return;
    }
    if (lines.length >= maxLines || depth > maxDepth) {
      omitted += 1;
      return;
    }
    const at = addresses && withIds ? ` — ${address(nodes, index)}` : "";
    lines.push(`${"  ".repeat(depth)}${describe(nodes[index], index, parts)}${at}`);
    children[index].forEach((child) => walk(child, depth + 1));
  };
  nodes.forEach((node, index) => node.parent < 0 && walk(index, 0));
  if (omitted > 0) {
    lines.push(`… ${omitted} more not shown; narrow with filter or raise max_lines.`);
  }
  return lines.join("\n");
}

function counts(nodes) {
  const kinds = { assembly: 0, part: 0, body: 0 };
  nodes.forEach((node) => (kinds[node.kind] += 1));
  const bodies = Math.max(0, ...nodes.filter((n) => n.parent < 0).map((n) => n.bodies[1]));
  return { assemblies: kinds.assembly, parts: kinds.part, bodies };
}

const round = (value) => +value.toPrecision(4);

// ---- Measures (measure_model) -------------------------------------------------------------------

/// A part as an AI app names it: a name as get_structure lists it, or its path, the names from the
/// top down joined by "/", a step "pin[2]" for the second of its parent's parts named pin. Its node,
/// or a throw that says what to name instead, in paths that name each one.
export function findPart(nodes, part) {
  const candidates = nodes.map((_, index) => index).filter((index) => nodes[index].kind !== "body" ||
                                                                       nodes[nodes[index].parent]?.kind !== "part");
  const children = new Map();
  for (const index of candidates) {
    const parent = nodes[index].parent;
    if (!children.has(parent)) children.set(parent, []);
    children.get(parent).push(index);
  }
  const same = (a, b) => a.toLowerCase() === b.toLowerCase();
  // Its place among its parent's parts of its name, from 1, and how many share it.
  const place = (index) => {
    const named = (children.get(nodes[index].parent) ?? []).filter((i) => same(shownName(nodes[i]), shownName(nodes[index])));
    return { n: named.indexOf(index) + 1, of: named.length };
  };
  const steps = (index) => {
    const out = [];
    for (let at = index; at >= 0; at = nodes[at].parent) out.push(at);
    return out.reverse();
  };
  const label = (index) => steps(index).map((at) => {
    const { n, of } = place(at);
    return of > 1 ? `${shownName(nodes[at])}[${n}]` : shownName(nodes[at]);
  }).join("/");
  const unique = (found, why) => {
    if (found.length === 1) return found[0];
    if (found.length === 0) throw new Error(why);
    const shown = found.slice(0, 5).map((index) => `"${label(index)}"`).join(", ");
    throw new Error(`${found.length} parts are named "${part}": name one by its path, as ${shown}` +
                    `${found.length > 5 ? ", …" : ""}.`);
  };
  if (part.includes("/") || /\[\d+\]$/.test(part)) {
    const asked = part.split("/").map((step) => {
      const match = /^(.*)\[(\d+)\]$/.exec(step);
      return match ? { name: match[1], n: Number(match[2]) } : { name: step, n: null };
    });
    const whole = part.includes("/");
    const found = candidates.filter((index) => {
      const path = whole ? steps(index) : [index];
      return path.length === asked.length && path.every((at, k) => same(shownName(nodes[at]), asked[k].name) &&
                                                                   (asked[k].n === null || place(at).n === asked[k].n));
    });
    return unique(found, `Nothing's path is "${part}": get_structure lists the parts.`);
  }
  const named = candidates.filter((index) => same(shownName(nodes[index]), part));
  if (named.length > 0) return unique(named);
  const needle = part.toLowerCase();
  return unique(candidates.filter((index) => shownName(nodes[index]).toLowerCase().includes(needle)),
                `No part's name is or contains "${part}": get_structure lists them.`);
}

/// A node as a layer's target names it, by names: where siblings share a name, which of them,
/// counting from 0.
function namesTarget(nodes, index) {
  const steps = [];
  for (let at = index; at >= 0; at = nodes[at].parent) {
    const { parent, name } = nodes[at];
    const same = [];
    for (let i = 0; i < nodes.length; ++i) {
      if (nodes[i].parent === parent && nodes[i].name === name) same.push(i);
    }
    steps.push(same.length > 1 ? [name, same.indexOf(at)] : name);
  }
  return { names: steps.reverse() };
}

// Millimetres to five figures; under 50 nm, the noise of placing a float, 0.
const mm = (value) => (Math.abs(value) < 5e-5 ? "0" : `${+value.toPrecision(5)}`);
const point = (p) => `[${p.map(mm).join(", ")}]`;

// ---- Tools -------------------------------------------------------------------------------------

export const tools = [
  {
    name: "open_model",
    description: "Opens a 3D CAD model, a STEP (.step, .stp) or STL (.stl) file on this " +
                 "computer, and summarises it: size, counts and top-level assemblies and parts. " +
                 "Call this before the other GeometryView tools.",
    inputSchema: { type: "object", properties: { path }, required: ["path"] },
    async call({ path: file }) {
      const started = performance.now();
      let nodes, stats, how;
      if (nativeAvailable()) {
        const { blob, fromCache } = await importModel(file);
        [nodes, stats] = await Promise.all([readTree(blob), readStats(blob)]);
        how = fromCache ? "from cache" : "imported";
      } else {
        stats = await openInPage(file);
        nodes = await pageTree(file);
        how = "in the browser's viewer";
      }
      const { assemblies, parts, bodies } = counts(nodes);
      const size = stats.max.map((high, axis) => round(high - stats.min[axis]));
      const seconds = ((performance.now() - started) / 1000).toFixed(2);
      return [{
        type: "text",
        text: [
          `Opened ${basename(file)} (${how}, ${seconds} s).`,
          `${assemblies} assemblies, ${parts} parts, ${bodies} bodies; ` +
            `${stats.faces} faces, ${stats.triangles} triangles.`,
          `Bounding box ${size.join(" × ")} (model units), from [${stats.min.map(round)}] to ` +
            `[${stats.max.map(round)}].`,
          "",
          outline(nodes, { maxDepth: 2, maxLines: 60 }),
        ].join("\n"),
      }];
    },
  },
  {
    name: "get_structure",
    description: "Lists a CAD model's assemblies and parts as an indented outline, with " +
                 "counts, to find the names of parts to show alone.",
    inputSchema: {
      type: "object",
      properties: {
        path,
        filter: { type: "string", description: "Only parts whose names contain this." },
        max_lines: { type: "integer", minimum: 1, maximum: 5000, default: 400 },
        addresses: { type: "boolean", default: false,
                     description: "End each line with the part's target for an annotation layer: " +
                                  "the file's ids along its path." },
      },
      required: ["path"],
    },
    async call({ path: file, filter = "", max_lines: maxLines = 400, addresses = false }) {
      const nodes = nativeAvailable() ? await readTree((await importModel(file)).blob)
                                      : await pageTree(file);
      const text = outline(nodes, { filter, maxLines, addresses });
      return [{ type: "text", text: text || `No part's name contains "${filter}".` }];
    },
  },
  {
    name: "measure_model",
    description: "Measures a CAD model's geometry as it is drawn, in millimetres: a part's size " +
                 "(the box of its own points, so tighter than an estimate), its faces (each one's " +
                 "area, centre, kind of surface such as plane or cylinder, and normal where flat), " +
                 "or the distance between two parts (their nearest points; 0 where they touch). " +
                 "Name parts as get_structure lists them; where parts share a name, give its path " +
                 "of names from the top, joined by /, with [n] for the nth of a parent's parts of " +
                 "one name (\"asm/pin[2]\"). As exact as the triangles drawn: a curved " +
                 "face's area is a little under the true surface's.",
    inputSchema: {
      type: "object",
      properties: {
        path,
        measure: { type: "string", enum: ["size", "faces", "distance"], default: "size" },
        part: { type: "string", description: "The part, or assembly for size: the whole model if left out." },
        to: { type: "string", description: "For distance: the other part." },
        max_faces: { type: "integer", minimum: 1, maximum: 2000, default: 40,
                     description: "For faces: how many to list, the largest first." },
      },
      required: ["path"],
    },
    async call({ path: file, measure = "size", part, to, max_faces: maxFaces = 40 }) {
      const native = nativeAvailable();
      const blob = native ? (await importModel(file)).blob : null;
      const nodes = native ? await readTree(blob) : await pageTree(file);
      const ask = (method, params) => (native ? measureBlob(blob, method, params) : pageMeasure(file, method, params));
      const roots = nodes.map((_, index) => index).filter((index) => nodes[index].parent < 0);
      const nameOf = (index) => shownName(nodes[index]);
      if (measure === "size") {
        const asked = part === undefined ? roots : [findPart(nodes, part)];
        const { boxes } = await ask("scene.box", { nodes: asked });
        const lines = boxes.map((box) => {
          if (!box.min) return `${nameOf(box.node)}: nothing to measure.`;
          const size = box.max.map((v, k) => mm(v - box.min[k]));
          return `${nameOf(box.node)}: ${size.join(" × ")} mm, from ${point(box.min)} to ${point(box.max)}` +
                 `${box.exact ? "" : " (estimated: its geometry is past what one answer reads)"}.`;
        });
        return [{ type: "text", text: lines.join("\n") }];
      }
      if (measure === "faces") {
        if (part === undefined) throw new Error("faces measures one part: say which, as part.");
        const index = findPart(nodes, part);
        const bodies = nodes[index].bodies[1] - nodes[index].bodies[0];
        if (bodies !== 1) {
          throw new Error(`${nameOf(index)} has ${bodies} bodies; faces measures a part of one body.`);
        }
        const { faces } = await ask("scene.faces", { node: index });
        const total = faces.reduce((sum, face) => sum + face.area, 0);
        // Their kinds, where the file says: a file imported before kinds were kept says none.
        const kinds = {};
        for (const face of faces) if (face.kind) kinds[face.kind] = (kinds[face.kind] ?? 0) + 1;
        const counted = Object.entries(kinds).map(([kind, count]) => `${count} ${kind}`).join(", ");
        const largest = [...faces].sort((a, b) => b.area - a.area).slice(0, maxFaces);
        const lines = [
          `${nameOf(index)}: ${faces.length} faces, ${mm(total)} mm² in all${counted ? ` (${counted})` : ""}.`,
          `The ${largest.length === faces.length ? "faces" : `${largest.length} largest`}, by the file's ids:`,
          ...largest.map((face) => `${face.face}${face.kind ? ` ${face.kind}` : ""}: ${mm(face.area)} mm², ` +
                                   `centre ${point(face.center)}${face.normal ? `, normal ${point(face.normal)}` : ""}`),
        ];
        return [{ type: "text", text: lines.join("\n") }];
      }
      if (measure === "distance") {
        if (part === undefined || to === undefined) throw new Error("distance measures between two parts: give part and to.");
        const a = findPart(nodes, part), b = findPart(nodes, to);
        const found = await ask("scene.distance", { a: namesTarget(nodes, a), b: namesTarget(nodes, b) });
        const text = found.distance === 0
          ? `${nameOf(a)} and ${nameOf(b)} touch (0 mm apart), at ${point(found.from)}.`
          : `${nameOf(a)} and ${nameOf(b)} are ${mm(found.distance)} mm apart: nearest at ${point(found.from)} ` +
            `on ${nameOf(a)} and ${point(found.to)} on ${nameOf(b)}.`;
        return [{ type: "text", text }];
      }
      throw new Error("measure is size, faces or distance.");
    },
  },
  {
    name: "render_view",
    description: "Renders a picture of a 3D CAD model (STEP or STL) for you to look at: a " +
                 "standard view or any angle, a drawing style (illustration, metal, clay, " +
                 "blueprint, technical, or studio: polished metal on a dark backdrop), named parts " +
                 "shown alone, section cuts through it at any angle, and its triangles, to see how a " +
                 "mesh or a STEP file's faces are tessellated. An annotation layer " +
                 "(geometryview.annotations/1) tones the parts and faces it names, and one of its " +
                 "items can be focused: framed from its view, cut by its section, the rest quiet, " +
                 "glass or hidden. The answer says how the layer's targets resolved.",
    inputSchema: {
      type: "object",
      properties: {
        path,
        view: { type: "string", enum: Object.keys(VIEWS), default: "iso" },
        azimuth: { type: "number", description: "Degrees around Z, overriding view." },
        elevation: { type: "number", description: "Degrees above the XY plane, overriding view." },
        style: { type: "string", enum: STYLES, default: "illustration" },
        colour: { type: "string", enum: COLOURS, default: "parts" },
        isolate: { type: "array", items: { type: "string" },
                   description: "Show only parts whose names contain one of these." },
        section: {
          type: "array",
          description: "Planes cutting through the model.",
          items: {
            type: "object",
            properties: {
              axis: { type: "string", enum: ["x", "y", "z"] },
              at: { type: "number", minimum: 0, maximum: 1,
                    description: "Where along the axis, from 0 to 1 across the model." },
              flip: { type: "boolean", description: "Keep the other side.", default: false },
            },
            required: ["axis", "at"],
          },
        },
        planes: {
          type: "array",
          maxItems: 6,
          description: "Section planes at any angle, in place of section, in the file's " +
                       "millimetres: each cuts away the side its normal points to. Six make a box.",
          items: {
            type: "object",
            properties: {
              point: { type: "array", items: { type: "number" }, minItems: 3, maxItems: 3 },
              normal: { type: "array", items: { type: "number" }, minItems: 3, maxItems: 3 },
            },
            required: ["point", "normal"],
          },
        },
        ...layerProperties,
        width: { type: "integer", minimum: 64, maximum: 4096, default: 1200 },
        height: { type: "integer", minimum: 64, maximum: 4096, default: 800 },
        perspective: { type: "boolean", default: false },
        triangles: { type: "boolean", default: false,
                     description: "Draw every triangle's edges, to see how the model is " +
                                  "tessellated: a mesh file's own triangles, or those a STEP " +
                                  "file's faces were drawn with." },
      },
      required: ["path"],
    },
    async call(args) {
      const source = args.path;
      const view = {
        ...viewOf(args),
        annotations: await layerText(args),
        focus: args.focus,
        context: args.context ?? "quiet",
        place: placeOf(args),
      };
      if (view.focus && view.annotations === undefined) {
        throw new Error("focus names an item of an annotation layer: pass the layer too.");
      }
      const { png, annotations } = nativeAvailable()
        ? await render((await importModel(args.path)).blob, view)
        : await pageRender(args.path, { ...view, section: args.section ?? [] });
      const shown = (view.isolate.length ? ` showing only ${view.isolate.join(", ")}` : "") +
                    (view.focus ? `, focused on ${view.focus}${view.place ? `, place ${view.place}` : ""} ` +
                                  `(the rest ${view.context})` : "") +
                    (view.triangles ? ", with its triangles" : "");
      return [
        { type: "image", data: png.toString("base64"), mimeType: "image/png" },
        { type: "text", text: `${basename(source)}${shown}, ${args.style ?? "illustration"} ` +
                              `style, from azimuth ${view.azimuth}°, elevation ${view.elevation}°.` +
                              (annotations ? `\nThe annotation layer's report: ` +
                                             JSON.stringify(annotations) : "") },
      ];
    },
  },
  {
    name: "view_folder",
    description: "Pictures a folder of 3D CAD models (STEP and STL files) on one contact sheet, " +
                 "each part drawn over its name and number, for you to look at, with a numbered " +
                 "index of the files: their paths, sizes in millimetres, parts and triangles. Use it " +
                 "to survey a library, find a part by eye, or compare sizes (same_scale). Files are " +
                 "taken in name order, max_files of them; those still importing after 90 seconds " +
                 "are listed, and asking again shows them.",
    inputSchema: {
      type: "object",
      properties: {
        path: { type: "string", description: "Absolute path to a folder." },
        recursive: { type: "boolean", default: false, description: "Include the folders inside." },
        max_files: { type: "integer", minimum: 1, maximum: 144, default: 36 },
        filter: { type: "string", description: "Only files whose path inside the folder contains this." },
        sort: { type: "string", enum: ["name", "size"], default: "name",
                description: "Order on the sheet: by path, or smallest to largest measured size." },
        style: { type: "string", enum: STYLES, default: "illustration" },
        colour: { type: "string", enum: COLOURS, default: "parts" },
        same_scale: { type: "boolean", default: false,
                      description: "Draw every part at one scale, so sizes compare." },
        cell: { type: "integer", minimum: 96, maximum: 384, default: 192,
                description: "Each picture's size in points." },
        columns: { type: "integer", minimum: 1, maximum: 12 },
      },
      required: ["path"],
    },
    async call(args) {
      if (!nativeAvailable()) {
        throw new Error("view_folder needs GeometryView's native engine, on a Mac with Apple silicon " +
                        "and macOS 26 or later. Use render_view to picture files one by one.");
      }
      const folder = resolve(args.path);
      const max = Math.min(144, Math.max(1, args.max_files ?? 36));
      const filter = (args.filter ?? "").toLowerCase();
      const found = (await listModels(folder, { recursive: args.recursive ?? false }))
        .map((file) => ({ file, path: relative(folder, file) }))
        .filter(({ path: inside }) => !filter || inside.toLowerCase().includes(filter))
        .sort((a, b) => naturalOrder(a.path, b.path));
      const where = `${folder}${args.recursive ? " and its folders" : ""}`;
      if (found.length === 0) {
        return [{ type: "text", text: `No STEP or STL files${filter ? ` matching "${args.filter}"` : ""} in ${where}.` }];
      }
      const chosen = found.slice(0, max);
      // Imported a few at a time, by the deadline.
      const deadline = Date.now() + kFolderDeadline;
      const done = await Promise.all(chosen.map(async (entry) => {
        try {
          const read = (async () => {
            const { blob } = await importModel(entry.file);
            return { blob, facts: await readFacts(blob) };
          })();
          return { ...entry, ...(await byDeadline(read, deadline)) };
        } catch (error) {
          return error === kLate ? { ...entry, late: true } : { ...entry, error: String(error.message ?? error) };
        }
      }));
      const drawn = done.filter((entry) => entry.blob);
      if (args.sort === "size") drawn.sort((a, b) => largestSide(a.facts) - largestSide(b.facts));
      const lines = [];
      let png = null;
      if (drawn.length > 0) {
        const tiles = drawn.map((entry, index) => ({
          blob: entry.blob,
          label: basename(entry.path).replace(/\.(step|stp|stl)$/i, ""),
          sub: [`#${index + 1}`, sides(entry.facts)].filter(Boolean).join(" · "),
        }));
        const sheet = await contactSheet(tiles, {
          cell: args.cell ?? 192, columns: args.columns, style: args.style ?? "illustration",
          colour: args.colour ?? "parts", sameScale: args.same_scale ?? false, title: basename(folder),
        });
        png = sheet.png;
        drawn.forEach((entry, index) => {
          const f = entry.facts ?? {};
          const failed = sheet.tiles[index]?.error;
          const parts = f.parts ? `${f.parts} part${f.parts === 1 ? "" : "s"}` : null;
          const size = sides(f) ? `${sides(f)} mm` : null;
          const triangles = f.triangles ? `${f.triangles.toLocaleString("en-US")} triangles` : null;
          const name = f.name && f.name !== basename(entry.path).replace(/\.[^.]+$/, "") ? `"${f.name}"` : null;
          lines.push(`${index + 1}. ${entry.path}: ${[size, parts, triangles, name, failed && `not drawn: ${failed}`]
            .filter(Boolean).join(", ")}`);
        });
      }
      const late = done.filter((entry) => entry.late).map((entry) => entry.path);
      const failed = done.filter((entry) => entry.error);
      const header = `${drawn.length} of ${found.length} STEP and STL files in ${where}` +
        (filter ? ` matching "${args.filter}"` : "") +
        `, ${args.style ?? "illustration"} style, ${args.sort === "size" ? "smallest to largest" : "by name"}` +
        (args.same_scale ? ", at one scale" : "") + ". Numbered in reading order, as on the sheet.";
      const text = [header, "", ...lines];
      if (found.length > chosen.length) text.push("", `${found.length - chosen.length} more not shown: raise max_files (up to 144) or use filter.`);
      if (late.length) text.push("", `Still importing, not drawn yet (ask again to see them): ${late.join(", ")}.`);
      if (failed.length) text.push("", "Could not be read:", ...failed.map((entry) => `- ${entry.path}: ${entry.error}`));
      const content = [];
      if (png) content.push({ type: "image", data: png.toString("base64"), mimeType: "image/png" });
      content.push({ type: "text", text: text.join("\n") });
      return content;
    },
  },
  {
    name: "open_in_viewer",
    description: "Shows a STEP or STL model to the user, live, where they can turn it, select " +
                 "parts and cut sections: in the GeometryView app on a Mac that has it (where: " +
                 "app), in their web browser (where: browser), or as a link for this chat app to " +
                 "open in its own browser (where: link; open the returned address there, and the " +
                 "model appears once the page loads). It can show only some parts, in a chosen " +
                 "style and colours, and with its triangles, and an annotation layer with one " +
                 "of its items focused. Without a path it opens the viewer with nothing in it, " +
                 "where the user opens files or connects a folder themselves.",
    inputSchema: {
      type: "object",
      properties: {
        path: { ...path, description: `${path.description} Leave it out to open the viewer empty.` },
        where: { type: "string", enum: ["app", "browser", "link"],
                 description: "Where to show it. By default the app where it is installed, else " +
                              "the browser." },
        isolate: { type: "array", items: { type: "string" },
                   description: "Show only parts whose names contain one of these." },
        style: { type: "string", enum: STYLES },
        colour: { type: "string", enum: COLOURS },
        triangles: { type: "boolean",
                     description: "Show every triangle's edges, or hide them, to see how the " +
                                  "model is tessellated." },
        ...layerProperties,
      },
    },
    async call(args) {
      const { path: file, isolate = [], style, colour, triangles, focus, context = "quiet" } = args;
      const application = process.platform === "darwin" ? viewerApplication() : null;
      if (file === undefined) return openEmpty(args, application);
      const place = placeOf(args);
      const where = args.where ?? (application ? "app" : "browser");
      const name = basename(file);
      const annotations = await layerText(args);
      if (focus && annotations === undefined) {
        throw new Error("focus names an item of an annotation layer: pass the layer too.");
      }
      const shown = (isolate.length ? `, showing only ${isolate.join(", ")}` : "") +
                    (style ? `, in ${style} style` : "") + (colour ? `, coloured by ${colour}` : "") +
                    (triangles === true ? ", with its triangles" : "") +
                    (annotations !== undefined ? ", with the annotation layer" : "") +
                    (focus ? `, focused on ${focus}${place ? `, place ${place}` : ""} (the rest ${context})` : "");
      if (where === "app") {
        if (!application) throw new Error("The GeometryView app is not installed here: use where browser or link.");
        await openInViewer(file, { isolate, style, colour, triangles, annotations,
                                   layerFile: args.annotations_file, focus, context, place });
        return [{ type: "text", text: `Opened ${name} in GeometryView${shown}.` }];
      }
      const show = { isolate };
      if (style) show.style = STYLES.indexOf(style);
      if (colour) show.colour = COLOURS.indexOf(colour);
      if (triangles !== undefined) show.triangles = triangles;
      if (annotations !== undefined) Object.assign(show, { annotations, focus, context, place });
      if (where === "link") {
        const { url, shown: now } = await linkToPage(file, show);
        return [{ type: "text", text: now
          ? `Showing ${name}${shown} in the viewer page already open at ${url}.`
          : `Open ${url} in this app's browser to see ${name}${shown}; it appears once the page loads.` }];
      }
      await showInPage(file, show);
      const { address } = await viewerServer();
      return [{ type: "text", text: `Opened ${name}${shown} in the viewer in the browser (${address}).` }];
    },
  },
  {
    name: "run_command",
    description: "Lists the commands that programs connected to the GeometryView viewer offer " +
                 "the user (each program's name, the command's id and title, and its key), or " +
                 "runs one as the user would by pressing its button or key. Give no command to " +
                 "list them. An extension's command whose program isn't running yet is listed " +
                 "too, marked so: running it starts the program first, once the user agrees in " +
                 "the viewer where they must; tell them to look at the viewer.",
    inputSchema: {
      type: "object",
      properties: {
        command: { type: "string", description: "The command's id or title, as listed." },
        program: { type: "string", description: "The program's name, where several offer the command." },
      },
    },
    async call({ command, program } = {}) {
      const viewer = await launcher();
      if (!viewer) return offHere() ?? [{ type: "text", text: "The viewer is not running here, so no program offers commands." }];
      try {
        const { commands } = await viewer.request("commands.list");
        const list = commands.length > 0
          ? ["Commands the programs connected to the viewer offer:", ...commands.map(commandLine)].join("\n")
          : "No program connected to the viewer offers commands.";
        if (command === undefined) return [{ type: "text", text: list }];
        const named = (c) => c.id === command || c.title?.toLowerCase() === command.toLowerCase();
        const matches = commands.filter((c) => named(c) && (program === undefined || c.client.name === program));
        if (matches.length === 0) throw new Error(`No program offers the command ${command}.\n${list}`);
        if (matches.length > 1) throw new Error(`Several programs offer ${command}: name one as program.\n${list}`);
        const [chosen] = matches;
        const what = `${chosen.id}${chosen.title && chosen.title !== chosen.id ? ` (${chosen.title})` : ""}`;
        // Its program isn't running: started first, as start_program does, asking the user where
        // it must; the command reaches it once it has declared it. One running that hasn't
        // declared yet is only waited for.
        if (chosen.starts && chosen.starts.state !== "running") {
          const { started } = await viewer.request("programs.propose", { id: chosen.starts.id });
          if (!started) return [{ type: "text", text: `The user chose not to start ${chosen.client.name}, so its ${chosen.id} didn't run.` }];
          await viewer.request("commands.run", { client: chosen.client.id, command: chosen.id });
          return [{ type: "text", text: `Started ${chosen.client.name}, and ran its ${what}.` }];
        }
        await viewer.request("commands.run", { client: chosen.client.id, command: chosen.id });
        return [{ type: "text", text: `Ran ${chosen.client.name}'s ${what}.` }];
      } finally {
        viewer.close();
      }
    },
  },
];

// ---- Extensions and their programs (ADR 0023, decision 8) ---------------------------------------

// The launcher running here, or, with `start`, one started in this process; null with none, or
// while the viewer this process serves runs no extensions (offHere).
async function launcher({ start = false } = {}) {
  if (extensionsOff()) return null;
  try {
    return await connect({ protocols: [2], client: { name: "GeometryView MCP" } });
  } catch {
    if (!start) return null;
  }
  const viewer = await viewerServer();
  if (viewer.extensionsOff) return null;
  return connect({ port: viewer.port, token: viewer.clientToken, protocols: [2], client: { name: "GeometryView MCP" } });
}

// What the tools for extensions and programs answer while the viewer this process serves runs
// none, as another holds its port (page.mjs): why, and what to do. Null while it runs them.
function offHere() {
  const why = extensionsOff();
  return why ? [{ type: "text", text: why }] : null;
}

// Asks the launcher `method`, closing the connection after.
async function ask(viewer, method, params = {}) {
  try {
    return await viewer.request(method, params);
  } finally {
    viewer.close();
  }
}

// A search result as the tools list it.
function found(r) {
  const marks = [r.catalogue.checked ? null : `from ${r.catalogue.name}: Not checked by GeometryView`,
                 r.listed ? `${kListedWhy[0].toLowerCase()}${kListedWhy.slice(1)}` : null,
                 r.installed ? `installed ${r.installed}${r.update ? `; ${r.version} is an update` : ""}` : null,
                 r.runs ? null : r.why].filter(Boolean);
  return `- ${r.id} ${r.version}: ${r.name}, by ${r.publisher}${marks.length ? ` (${marks.join("; ")})` : ""}\n  ${r.description}`;
}

// A program as list_programs lists it.
function programLine(p) {
  return `- ${p.id} ${p.version}: ${p.name}, ${p.state}${p.why ? ` (${p.why})` : ""}` +
         `${p.start === "asked" ? ", starts when asked" : p.start === "model" ? ", starts once a model is open" : ""}`;
}

const extensionTools = [
  {
    name: "search_extensions",
    description: "Searches the user's extension catalogues for extensions to GeometryView: styles, " +
                 "panels, simulation viewers, checkers and the programs they run. Each result gives " +
                 "its id, version, publisher and catalogue; one from a catalogue other than " +
                 "GeometryView's own is marked Not checked by GeometryView, and another publisher's " +
                 "in GeometryView's own is marked as listed by GeometryView, its files checked but " +
                 "its code not reviewed. Give no words to list " +
                 "everything. To install one, propose it with install_extension.",
    inputSchema: {
      type: "object",
      properties: { query: { type: "string", description: "Words to find, as in its name, keywords or description." } },
    },
    async call({ query = "" } = {}) {
      const viewer = await launcher();
      const off = viewer ? null : offHere();
      if (off) return off;
      let results;
      if (viewer) {
        results = (await ask(viewer, "extensions.search", { query })).results;
      } else {
        const home = runHome();
        const catalogues = new Catalogues({ home, packages: new Packages(home, { version: kVersion }), version: kVersion,
                                            platform: kHere, defaultCatalogue: process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE ?? kDefaultCatalogue });
        try {
          results = await catalogues.search(String(query));
        } finally {
          catalogues.close();
        }
      }
      if (results.length === 0) return [{ type: "text", text: query ? `No extension in the user's catalogues matches "${query}".` : "The user's catalogues list no extensions." }];
      return [{ type: "text", text: [`Extensions${query ? ` matching "${query}"` : ""}:`, ...results.slice(0, 50).map(found),
                                     ...(results.length > 50 ? [`${results.length - 50} more: narrow the words.`] : [])].join("\n") }];
    },
  },
  {
    name: "install_extension",
    description: "Proposes installing an extension found by search_extensions. GeometryView shows " +
                 "the user its install sheet in the viewer: what it runs, what it may reach, its " +
                 "publisher, its signature and whether GeometryView checked its catalogue. It is " +
                 "installed only if the user chooses Install there; this waits up to 10 minutes " +
                 "for their choice and says what it was. Tell the user to look at the viewer.",
    inputSchema: {
      type: "object",
      properties: {
        id: { type: "string", description: "The extension's id, as search_extensions gives it." },
        catalogue: { type: "string", description: "The catalogue's address, where several list the id." },
      },
      required: ["id"],
    },
    async call({ id, catalogue }) {
      const viewer = await launcher({ start: true });
      if (!viewer) return offHere();
      const answer = await ask(viewer, "extensions.propose", { id, ...(catalogue ? { catalogue } : {}) });
      if (answer.installed) return [{ type: "text", text: `The user installed ${id} ${answer.version}.` }];
      return [{ type: "text", text: answer.why ? `${id} was not installed: ${answer.why}` : `The user chose not to install ${id}.` }];
    },
  },
  {
    name: "list_programs",
    description: "Lists the programs the user's extensions run on this computer, such as a checker " +
                 "or a solver's viewer, each with its state: running, stopped, waiting for a model, " +
                 "ended or disabled, and why.",
    inputSchema: { type: "object", properties: {} },
    async call() {
      const viewer = await launcher();
      const off = viewer ? null : offHere();
      if (off) return off;
      if (viewer) {
        const { programs } = await ask(viewer, "programs.list");
        return [{ type: "text", text: programs.length > 0 ? ["Programs:", ...programs.map(programLine)].join("\n")
          : "No extension the user installed runs a program here." }];
      }
      const added = new Packages(runHome(), { version: kVersion }).list().filter((e) => outsideFor(e.manifest, kHere));
      return [{ type: "text", text: added.length > 0
        ? ["GeometryView's launcher isn't running, so none runs. Added:", ...added.map((e) => `- ${e.id} ${e.version}: ${e.manifest.name}${e.enabled ? "" : ", disabled"}`),
           "start_program starts the launcher and one of them."].join("\n")
        : "No extension the user installed runs a program here." }];
    },
  },
  {
    name: "start_program",
    description: "Starts a program an extension of the user's runs, by its id from list_programs, " +
                 "starting GeometryView's launcher if it isn't running. One the user starts themselves, " +
                 "or stopped, or that ended or failed, is started only once they agree in the viewer. " +
                 "A program already running is left so.",
    inputSchema: {
      type: "object",
      properties: { id: { type: "string", description: "The program's extension id." } },
      required: ["id"],
    },
    async call({ id }) {
      const viewer = await launcher({ start: true });
      if (!viewer) return offHere();
      const { started, programs } = await ask(viewer, "programs.propose", { id });
      const program = programs.find((p) => p.id === id);
      if (!program) throw new Error(`No extension the user installed runs a program called ${id}.`);
      if (!started) return [{ type: "text", text: `The user chose not to start ${program.name}.` }];
      return [{ type: "text", text: `${program.name} is ${program.state}${program.why ? `: ${program.why}` : ""}.` }];
    },
  },
];
tools.push(...extensionTools);

// A program's command as run_command lists it: "- glint 0.4.0: next (Next finding, key N)", and
// one whose program isn't running yet "(…, starts its program)".
function commandLine({ client, id, title, key, starts }) {
  const about = [title && title !== id ? title : null, key ? `key ${key.replace("shift+", "⇧").toUpperCase()}` : null,
                 starts && starts.state !== "running" ? "starts its program" : null].filter(Boolean).join(", ");
  return `- ${client.name}${client.version ? ` ${client.version}` : ""}: ${id}${about ? ` (${about})` : ""}`;
}
