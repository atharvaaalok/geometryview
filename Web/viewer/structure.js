// The assembly tree of everything open, with search, after the Mac's StructureCard and TreeRows.
// Rows come from walking nodes depth first and jumping over each collapsed subtree, so the work
// grows with what is shown; and only the rows in view are made into elements, so a tree of a
// million nodes scrolls as one of ten.

import { Actions, NodeActions, NodeKinds } from "./engine.js";
import { iconNode, icons } from "./icons.js";
import { paintPanel } from "./chrome.js";
import { el, pill, segmented, VirtualList } from "./ui.js";

// A row's height, as the Mac's; a phone's are taller, for fingers.
const rowHeight = () => (document.body.classList.contains("phone") ? 30 : 28);
const kIndent = 14;
const kNoNode = 0xFFFFFFFF;
const kInk = [0x23, 0x1e, 0x16];
const kDocumentRow = -1;

// The annotation layers shown and their items, as the engine lists them, in rows: each layer's
// own, then its items unless it is folded, each group's under its heading. A search keeps the items
// whose title, label, group or id has it, in every layer, folded or not.
export const kTones = ["critical", "caution", "accent", "note", "partner", "reference"];
export class AnnotationRows {
  layers = [];
  rows = []; // { layer, item, heading? }: item -1 for the layer's own row, or a group's heading
  query = ""; // what the list is searched for, in lower case
  #folded = new Set(); // ids of layers folded away

  set(list) {
    this.layers = list?.layers ?? [];
    const ids = new Set(this.layers.map((layer) => layer.id));
    for (const id of [...this.#folded]) if (!ids.has(id)) this.#folded.delete(id);
    this.#rebuild();
  }

  isExpanded(layer) { return this.query !== "" || !this.#folded.has(this.layers[layer]?.id); }

  // Keeps the items `text` is in, or every item again when it is empty.
  search(text) {
    this.query = text.trim().toLowerCase();
    this.#rebuild();
  }

  // How many items the search keeps.
  get found() { return this.rows.filter((row) => row.item >= 0).length; }

  toggle(layer) {
    const id = this.layers[layer]?.id;
    if (this.#folded.has(id)) this.#folded.delete(id);
    else this.#folded.add(id);
    this.#rebuild();
  }

  // The row of item `item` of layer `layer`, unfolding its layer; -1 if there is none.
  reveal(layerId, itemId) {
    const layer = this.layers.findIndex((l) => l.id === layerId);
    if (layer < 0) return -1;
    if (this.#folded.delete(layerId)) this.#rebuild();
    return this.rows.findIndex((row) => row.layer === layer && this.layers[layer].items[row.item]?.id === itemId);
  }

  #rebuild() {
    this.rows = [];
    const q = this.query;
    const matches = (item) => [item.title, item.label, item.group, item.id].some((t) => t?.toLowerCase().includes(q));
    this.layers.forEach((layer, l) => {
      this.rows.push({ layer: l, item: -1 });
      if (!this.isExpanded(l)) return;
      // The engine lists a group's items together, after those of none.
      let group = "";
      layer.items.forEach((item, i) => {
        if (q && !matches(item)) return;
        if (item.group && item.group !== group) this.rows.push({ layer: l, item: -1, heading: item.group });
        group = item.group ?? "";
        this.rows.push({ layer: l, item: i });
      });
    });
  }
}

// The visible rows across all open documents.
export class TreeRows {
  documents = [];
  rows = []; // { document, node, depth }, node kDocumentRow for a file's own row

  reset() {
    this.documents = [];
    this.rows = [];
  }

  addDocument(name) {
    this.documents.push({ name, model: null, depths: null, partCounts: null,
                          expanded: new Set(), documentExpanded: true });
    this.#rebuild();
  }

  setModel(document, model) {
    const d = this.documents[document];
    if (!d) return;
    // A parent always comes before its children, so one pass down gives every depth and one pass
    // back up every count of parts.
    const depths = new Uint16Array(model.length);
    const parts = new Uint32Array(model.length);
    for (let i = 0; i < model.length; ++i) {
      if (model[i].parent >= 0) depths[i] = depths[model[i].parent] + 1;
    }
    for (let i = model.length - 1; i >= 0; --i) {
      if (model[i].kind === NodeKinds.Part) parts[i] += 1;
      if (model[i].parent >= 0) parts[model[i].parent] += parts[i];
    }
    Object.assign(d, { model, depths, partCounts: parts });
    // Roots start open, and a root with few children opens its sub-assemblies too.
    for (let i = 0; i < model.length; ++i) {
      if (model[i].parent >= 0) continue;
      d.expanded.add(i);
      const children = [];
      for (let child = i + 1; child < model[i].end && children.length <= 12; child = model[child].end) {
        children.push(child);
      }
      if (children.length > 12) continue;
      for (const child of children) if (model[child].kind === NodeKinds.Assembly) d.expanded.add(child);
    }
    this.#rebuild();
  }

  // A file's own row heads its tree when several files are open, or while its tree is on its way.
  #headed(d) { return this.documents.length > 1 || !d.model; }

  hasChildren(row) {
    const d = this.documents[row.document];
    if (row.node === kDocumentRow) return (d.model?.length ?? 0) > 0;
    return d.model !== null && d.model[row.node].end > row.node + 1;
  }

  isExpanded(row) {
    const d = this.documents[row.document];
    return row.node === kDocumentRow ? d.documentExpanded : d.expanded.has(row.node);
  }

  toggle(row) {
    const d = this.documents[row.document];
    if (row.node === kDocumentRow) d.documentExpanded = !d.documentExpanded;
    else if (d.expanded.has(row.node)) d.expanded.delete(row.node);
    else d.expanded.add(row.node);
    this.#rebuild();
  }

  // Opens every ancestor of a node and returns its row's index.
  reveal(document, node) {
    const d = this.documents[document];
    if (!d?.model || node >= d.model.length) return -1;
    d.documentExpanded = true;
    for (let parent = d.model[node].parent; parent >= 0; parent = d.model[parent].parent) {
      d.expanded.add(parent);
    }
    this.#rebuild();
    return this.rows.findIndex((row) => row.document === document && row.node === node);
  }

  name(document, node) {
    const d = this.documents[document];
    if (node === kDocumentRow) return d.name;
    if (!d.model) return "";
    const n = d.model[node];
    if (n.name) return n.name;
    if (n.kind === NodeKinds.Assembly) return "Unnamed assembly";
    if (n.kind === NodeKinds.Body) {
      // Its place among its parent's bodies, from 1.
      let ordinal = 1;
      if (n.parent >= 0) {
        for (let sibling = n.parent + 1; sibling < node; sibling = d.model[sibling].end) {
          if (d.model[sibling].kind === NodeKinds.Body) ordinal += 1;
        }
      }
      return `Body ${ordinal}`;
    }
    return "Unnamed part";
  }

  // The names of a node's ancestors, from the file down.
  path(document, node) {
    const d = this.documents[document];
    if (node === kDocumentRow || !d.model) return "";
    const names = [];
    for (let parent = d.model[node].parent; parent >= 0; parent = d.model[parent].parent) {
      names.push(this.name(document, parent));
    }
    names.push(d.name);
    return names.reverse().join(" / ");
  }

  // The parts in an assembly or a file, or ×N on a part made of N bodies.
  count(row) {
    const d = this.documents[row.document];
    if (!d.model) return "";
    if (row.node === kDocumentRow) {
      let parts = 0;
      d.model.forEach((n, i) => { if (n.parent < 0) parts += d.partCounts[i]; });
      return parts > 0 ? String(parts) : "";
    }
    const n = d.model[row.node];
    if (n.kind === NodeKinds.Assembly) return d.partCounts[row.node] > 0 ? String(d.partCounts[row.node]) : "";
    if (n.kind === NodeKinds.Part) {
      const bodies = n.end - row.node - 1;
      return bodies > 1 ? `×${bodies}` : "";
    }
    return "";
  }

  #rebuild() {
    const rows = [];
    this.documents.forEach((d, document) => {
      const headed = this.#headed(d);
      if (headed) rows.push({ document, node: kDocumentRow, depth: 0 });
      if ((headed && !d.documentExpanded) || !d.model) return;
      const indent = headed ? 1 : 0;
      for (let node = 0; node < d.model.length;) {
        rows.push({ document, node, depth: d.depths[node] + indent });
        node = d.expanded.has(node) ? node + 1 : d.model[node].end;
      }
    });
    this.rows = rows;
  }
}

// The card: Library and Structure switch, search, the rows, and a footer for what is hidden.
export class StructureCard {
  tree = new TreeRows();
  #engine;
  #list;
  #nothing;
  #search;
  #matchLabel;
  #footer;
  #hiddenLabel;
  #ghostedLabel;
  #showAll;
  #unghostAll;
  #matches = [];
  #matchIndex = 0;
  #states = []; // per document, one NodeVisibility per node
  #swatches = { colors: new Uint32Array(0), bases: new Uint32Array(0) };
  #selected = null; // { document, node } of the selection's focus row
  #highlighted = null; // from the pointer in the view
  #highlightedItem = null; // the annotation item hovered in the view, {layer, item}
  #pointerNote = ""; // the item whose row is under the pointer, as "layer\nitem"
  #noteSearch;
  #noteMatch;
  #noteSearchbox;
  #noteFound = -1; // the item Return last focused, among those the search keeps
  #pointerRow = -1;
  // The annotation layers, in place of the tree while their segment is chosen.
  annotations = new AnnotationRows();
  #mode = "parts"; // or "annotations", or "programs"
  #modes;
  #programsPanel = null; // what programs declare, as the core laid it out
  #programsContent = el("div.panel-content");
  #programsView = el("div.programs-view", { hidden: true }, [this.#programsContent]);
  #programsAscents = new Map();
  #notes;
  #searchbox;
  #context;
  #contextFooter;
  #counts = false; // the footer has counts to show
  #nothingShown = false;
  #focus = null; // { layer, item, placement, placements } focused
  #toneColor;
  #onArrived;

  constructor(engine, { onSwitch, onHide, onArrived, onContext, toneColor }) {
    this.#engine = engine;
    this.#toneColor = toneColor;
    this.#onArrived = onArrived;
    this.#modes = this.#makeModes(["parts"]);
    this.#programsView.addEventListener("click", (e) => {
      const control = e.target.closest?.("[data-target]");
      if (control) this.#engine.useProgram(Number(control.dataset.target));
    });
    this.#notes = new VirtualList({ role: "list", rowHeight, count: () => this.annotations.rows.length,
                                    row: (index) => this.#noteRow(index) });
    this.#notes.element.classList.add("notes");
    // Its search: the items whose title, label, group or id has it; Return focuses each in turn.
    this.#noteSearch = el("input.search", { type: "search", placeholder: "Search annotations",
                                            "aria-label": "Search annotations", spellcheck: "false" });
    this.#noteMatch = el("span.match");
    this.#noteSearch.addEventListener("input", () => this.#noteSearchChanged());
    this.#noteSearch.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        this.#noteSearch.value = "";
        this.#noteSearchChanged();
        this.#noteSearch.blur();
      } else if (e.key === "Enter") {
        this.#focusNextFound();
      }
    });
    this.#noteSearchbox = el("label.searchbox.notes-search", {}, [el("span.glyph", { html: icons.search(14) }),
                                                                this.#noteSearch, this.#noteMatch]);
    this.#notes.element.addEventListener("pointerleave", () => this.#hoverNote(null, null));
    this.#context = segmented(["Quiet", "Glass", "Hidden"], {
      selected: 0, help: "How the rest shows while an item is focused",
      onChange: (i) => onContext?.(i),
    });
    this.#contextFooter = el("div.footer.context", {}, [el("span.label", { text: "Around a focused item" }),
                                                        this.#context.element]);
    this.switcher = segmented(["Library", "Structure"], { selected: 1, help: "Library or structure",
                                                          onChange: (i) => onSwitch?.(i === 0) });
    this.#search = el("input.search", { type: "search", placeholder: "Search parts",
                                         "aria-label": "Search parts", spellcheck: "false" });
    this.#search.addEventListener("input", () => this.#searchChanged());
    this.#search.addEventListener("keydown", (e) => {
      if (e.key === "Enter" && this.#matches.length > 0) {
        this.#matchIndex = (this.#matchIndex + 1) % this.#matches.length;
        this.#showMatch();
      } else if (e.key === "Escape") {
        this.clearSearch();
        this.#search.blur();
      }
    });
    this.#matchLabel = el("span.match");
    this.#list = new VirtualList({ role: "tree", rowHeight, count: () => this.tree.rows.length,
                                   row: (index) => this.#row(index) });
    this.#list.element.addEventListener("pointerleave", () => this.#hoverRow(-1));
    this.#hiddenLabel = el("span");
    this.#ghostedLabel = el("span");
    this.#showAll = pill({ title: "Show all", help: "Show everything, ghosts included (⇧H)",
                          onPress: () => engine.perform(Actions.ShowAll) });
    this.#unghostAll = pill({ title: "Unghost all", onPress: () => engine.perform(Actions.UnghostAll) });
    this.#footer = el("div.footer", { hidden: true }, [
      el("div.counts", {}, [this.#hiddenLabel, this.#ghostedLabel]),
      el("div.buttons", {}, [this.#showAll, this.#unghostAll]),
    ]);
    this.#nothing = el("p.nothing", { hidden: true, text: "Nothing open yet." });
    // On a desktop the card can be put away, for the whole window.
    const hide = pill({ icon: icons.sidebar, help: "Hide the sidebar (⌥S)", onPress: () => onHide?.() });
    hide.classList.add("desktop-only");
    this.#searchbox = el("label.searchbox", {}, [el("span.glyph", { html: icons.search(14) }), this.#search,
                                                 this.#matchLabel]);
    this.element = el("section.card.structure", { "aria-label": "Structure" }, [
      el("div.header", {}, [this.switcher.element, hide]),
      this.#modes.element,
      this.#nothing,
      this.#searchbox,
      this.#list.element,
      this.#noteSearchbox,
      this.#notes.element,
      this.#programsView,
      this.#footer,
      this.#contextFooter,
    ]);
    this.#applyMode();
  }

  // With nothing open, the card says so in place of the search and the tree.
  showNothing(nothing) {
    this.#nothing.hidden = !nothing;
    this.#nothingShown = nothing;
    this.#applyMode();
  }

  // ---- Annotations -------------------------------------------------------------------------

  // The layers shown and their items, as the engine lists them. The first to arrive shows them.
  layersChanged(list) {
    const before = this.annotations.layers.length;
    this.annotations.set(list);
    const now = this.annotations.layers.length;
    if (before === 0 && now > 0) {
      this.#mode = "annotations";
      this.#onArrived?.();
    } else if (now === 0 && this.#mode === "annotations") {
      this.#mode = "parts";
    }
    this.#applyMode();
  }

  // ---- What programs declare -----------------------------------------------------------------

  // The Programs view as the core laid it out, or null once no program declares anything. The
  // first to arrive shows it.
  programsChanged(panel) {
    const before = this.#programsPanel !== null;
    this.#programsPanel = panel;
    if (panel) paintPanel(this.#programsContent, this.#programsAscents, panel);
    if (!before && panel) {
      this.#mode = "programs";
      this.#onArrived?.();
    }
    else if (!panel && this.#mode === "programs") this.#mode = this.annotations.layers.length > 0 ? "annotations" : "parts";
    this.#applyMode();
  }

  // The switch between the modes there are: the parts, the annotations while layers show, and what
  // programs declare while any do.
  #makeModes(modes) {
    const titles = { parts: "Parts", annotations: "Annotations", programs: "Programs" };
    const control = segmented(modes.map((mode) => titles[mode]), {
      selected: Math.max(0, modes.indexOf(this.#mode)), help: "Parts, annotations or programs",
      onChange: (i) => { this.#mode = modes[i]; this.#applyMode(); },
    });
    control.element.classList.add("modes");
    control.modes = modes;
    return control;
  }

  // The item focused, from the engine: marked, and revealed in the list.
  focusChanged(focus) {
    this.#focus = focus;
    if (focus) {
      const index = this.annotations.reveal(focus.layer, focus.item);
      if (index >= 0 && this.#mode === "annotations") this.#notes.scrollToRow(index);
    }
    this.#notes.render();
  }

  // How the rest shows while an item is focused: 0 quiet, 1 glass, 2 hidden.
  set context(context) { this.#context.selected = context; }

  // The annotations in place of the tree, or the tree again.
  showAnnotations(shown) {
    this.#mode = shown ? "annotations" : "parts";
    this.#applyMode();
  }

  get showingAnnotations() { return this.#mode === "annotations" && this.annotations.layers.length > 0; }

  get showingPrograms() { return this.#mode === "programs" && this.#programsPanel !== null; }

  #applyMode() {
    const modes = ["parts", ...(this.annotations.layers.length > 0 ? ["annotations"] : []),
                   ...(this.#programsPanel ? ["programs"] : [])];
    if (!modes.includes(this.#mode)) this.#mode = "parts";
    if (modes.join() !== this.#modes.modes.join()) {
      const replaced = this.#makeModes(modes);
      this.#modes.element.replaceWith(replaced.element);
      this.#modes = replaced;
    }
    const notes = this.showingAnnotations;
    const programs = this.showingPrograms;
    // Programs' panels show with nothing open too: a program may declare them first.
    const nothing = this.#nothingShown && !programs;
    const tree = !notes && !programs;
    this.#modes.selected = modes.indexOf(this.#mode);
    this.#modes.element.hidden = modes.length < 2 || (this.#nothingShown && !this.#programsPanel);
    this.#nothing.hidden = !this.#nothingShown || programs;
    this.#searchbox.hidden = !tree || nothing;
    this.#list.element.hidden = !tree || nothing;
    this.#notes.element.hidden = !notes || nothing;
    this.#noteSearchbox.hidden = !notes || nothing;
    this.#programsView.hidden = !programs;
    this.#footer.hidden = !tree || !this.#counts;
    this.#contextFooter.hidden = !notes || nothing;
    if (notes) this.#notes.render();
    else if (tree) this.#render();
  }

  /** Embedded in a page of its site: no Library to switch to, so Parts and Annotations head the card. */
  embed() {
    this.switcher.element.replaceWith(this.#modes.element);
  }

  #noteRow(index) {
    const row = this.annotations.rows[index];
    const layer = this.annotations.layers[row.layer];
    const element = el("div.row", { role: "listitem", "data-index": index });
    element.classList.toggle("hidden-node", !layer.shown);
    if (row.heading !== undefined) {
      // A group's heading: its name, muted, and how many it holds.
      element.classList.add("heading");
      element.style.paddingLeft = `${8 + kIndent}px`;
      element.append(el("span.chevron"), el("span.name", { text: row.heading }),
                     el("span.count", { text: String(layer.items.filter((i) => i.group === row.heading).length) }));
      element.addEventListener("pointerenter", () => this.#hoverNote(null, null));
      return element;
    }
    if (row.item < 0) {
      // The layer's own row: folds its items away, and hides or shows it.
      element.classList.add("layer");
      element.style.paddingLeft = "8px";
      const chevron = el("button.chevron", { type: "button", "aria-label": "Expand" }, [iconNode("chevron", 12)]);
      chevron.classList.toggle("open", this.annotations.isExpanded(row.layer));
      element.append(chevron, el("span.glyph", {}, [iconNode("layer", 16)]),
                     el("span.name", { text: layer.title }));
      element.append(el("span.actions", {}, [
        this.#rowButton(layer.shown ? "Hide this layer" : "Show this layer", layer.shown ? "eye" : "eyeSlash",
                        !layer.shown, () => this.#engine.showAnnotations(layer.id, !layer.shown)),
      ]));
      if (!layer.shown) element.append(el("span.mark", {}, [iconNode("eyeSlash", 12)]));
      else element.append(el("span.count", { text: layer.resolved ? String(layer.items.length) : "…" }));
      element.addEventListener("click", () => {
        this.annotations.toggle(row.layer);
        this.#notes.render();
      });
      element.addEventListener("pointerenter", () => this.#hoverNote(null, null));
      return element;
    }
    // An item: its tone's mark and its title. Choosing it focuses it, and again leaves it.
    const item = layer.items[row.item];
    element.style.paddingLeft = `${8 + kIndent * (item.group ? 2 : 1)}px`;
    const focused = Boolean(this.#focus && this.#focus.layer === layer.id && this.#focus.item === item.id);
    element.classList.toggle("selected", focused);
    const tone = el("span.tone", { title: item.tone, "aria-label": item.tone });
    const color = this.#toneColor?.(kTones.indexOf(item.tone));
    if (color) tone.style.backgroundColor = color;
    element.append(el("span.chevron"), tone, el("span.name", { text: item.title }));
    if (focused && this.#focus.placements) {
      element.append(el("span.count", { text: `${this.#focus.placement} of ${this.#focus.placements}` }));
    } else if (item.problem) {
      element.append(el("span.mark.problem", { title: "A target did not resolve" }, [iconNode("alert", 12)]));
    }
    const lit = this.#highlightedItem;
    element.classList.toggle("highlighted", Boolean(lit && lit.layer === layer.id && lit.item === item.id));
    element.addEventListener("click", () => {
      if (!layer.shown) return;
      if (focused) this.#engine.perform(Actions.LeaveFocus);
      else this.#engine.focus(layer.id, item.id);
    });
    // Under the pointer, the view shows it as its focus would.
    element.addEventListener("pointerenter", () => this.#hoverNote(layer.id, item.id));
    return element;
  }

  #noteSearchChanged() {
    this.annotations.search(this.#noteSearch.value);
    this.#noteFound = -1;
    const found = this.annotations.found;
    this.#noteMatch.textContent = !this.annotations.query ? "" : found === 0 ? "no match" : `${found} found`;
    this.#notes.render();
  }

  // Return in the search: the next item it keeps, focused.
  #focusNextFound() {
    const found = this.annotations.rows.map((row, index) => (row.item >= 0 ? index : -1)).filter((i) => i >= 0);
    if (!this.annotations.query || found.length === 0) return;
    this.#noteFound = (this.#noteFound + 1) % found.length;
    const row = this.annotations.rows[found[this.#noteFound]];
    const layer = this.annotations.layers[row.layer];
    if (layer.shown) this.#engine.focus(layer.id, layer.items[row.item].id);
    this.#noteMatch.textContent = `${this.#noteFound + 1} of ${found.length}`;
    this.#notes.scrollToRow(found[this.#noteFound]);
  }

  // The item whose row is under the pointer, or none.
  #hoverNote(layer, item) {
    const key = item === null ? "" : `${layer}\n${item}`;
    if (key === this.#pointerNote) return;
    this.#pointerNote = key;
    this.#engine.hoverItem(layer ?? "", item ?? "");
  }

  // The annotation item hovered in the view, or none: its row is lit.
  highlightItem(layer, item) {
    const next = item ? { layer, item } : null;
    const lit = this.#highlightedItem;
    if (next?.layer === lit?.layer && next?.item === lit?.item) return;
    this.#highlightedItem = next;
    if (this.showingAnnotations) this.#notes.render();
  }

  reset() {
    this.tree.reset();
    this.#states = [];
    this.#selected = null;
    this.clearSearch();
    this.#render();
  }

  addDocument(name) {
    this.tree.addDocument(name);
    this.#render();
  }

  modelReady(document) {
    const model = this.#engine.model(document);
    if (model) this.tree.setModel(document, model);
    this.#states[document] = this.#engine.nodeStates(document);
    this.#render();
  }

  // The selection's focus, from the engine: revealed and marked, or nothing.
  reveal(document, node) {
    if (node === kNoNode) {
      this.#selected = null;
      this.#render();
      return;
    }
    this.#selected = { document, node };
    const index = this.tree.reveal(document, node);
    if (index >= 0) this.#scrollToRow(index);
    this.#render();
  }

  // The part under the pointer in the view.
  highlight(document, node) {
    this.#highlighted = node === kNoNode ? null : { document, node };
    this.#schedule();
  }

  visibilityChanged(hidden, ghosted) {
    this.tree.documents.forEach((_, document) => {
      this.#states[document] = this.#engine.nodeStates(document);
    });
    this.#hiddenLabel.textContent = hidden > 0 ? `${hidden.toLocaleString("en-US")} ${hidden === 1 ? "body" : "bodies"} hidden` : "";
    this.#ghostedLabel.textContent = ghosted > 0 ? `${ghosted.toLocaleString("en-US")} ${ghosted === 1 ? "body" : "bodies"} ghosted` : "";
    this.#showAll.hidden = hidden === 0;
    this.#unghostAll.hidden = ghosted === 0;
    this.#counts = hidden > 0 || ghosted > 0;
    this.#footer.hidden = !this.#counts || this.showingAnnotations;
    this.#schedule();
  }

  looksChanged() {
    this.#swatches = this.#engine.swatches();
    this.#schedule();
    this.#notes.schedule(); // the tones' marks follow the style
  }

  clearSearch() {
    this.#search.value = "";
    this.#matches = [];
    this.#matchLabel.textContent = "";
  }

  focusSearch() { this.#search.focus(); }

  // ---- Search ------------------------------------------------------------------------------

  #searchChanged() {
    const query = this.#search.value.trim().toLowerCase();
    this.#matches = [];
    this.#matchIndex = 0;
    if (!query) {
      this.#matchLabel.textContent = "";
      return;
    }
    this.tree.documents.forEach((d, document) => {
      d.model?.forEach((n, node) => {
        if (n.name.toLowerCase().includes(query)) this.#matches.push({ document, node });
      });
    });
    this.#showMatch();
  }

  #showMatch() {
    const total = this.#matches.length;
    this.#matchLabel.textContent = total === 0 ? "no match" : `${this.#matchIndex + 1} of ${total}`;
    const match = this.#matches[this.#matchIndex];
    if (!match) return;
    this.#selected = match;
    const index = this.tree.reveal(match.document, match.node);
    if (index >= 0) this.#scrollToRow(index);
    this.#render();
  }

  // ---- Rows --------------------------------------------------------------------------------

  #scrollToRow(index) { this.#list.scrollToRow(index); }
  #schedule() { this.#list.schedule(); }
  #render() { this.#list.render(); }

  #state(row) {
    if (row.node === kDocumentRow) return null;
    return this.#states[row.document]?.[row.node] ?? 0;
  }

  #row(index) {
    const row = this.tree.rows[index];
    const isDocument = row.node === kDocumentRow;
    const state = this.#state(row);
    const d = this.tree.documents[row.document];
    const kind = isDocument ? null : d.model?.[row.node]?.kind;
    const element = el("div.row", { role: "treeitem", "data-index": index });
    element.style.paddingLeft = `${8 + row.depth * kIndent}px`;
    const selected = this.#selected && this.#selected.document === row.document &&
                     this.#selected.node === row.node;
    const highlighted = this.#highlighted && !isDocument &&
                        this.#highlighted.document === row.document && this.#highlighted.node === row.node;
    element.classList.toggle("selected", Boolean(selected));
    element.classList.toggle("highlighted", Boolean(highlighted) || index === this.#pointerRow);
    element.classList.toggle("hidden-node", state === 1);
    element.classList.toggle("ghosted-node", state === 2);

    if (this.tree.hasChildren(row)) {
      const chevron = el("button.chevron", { type: "button", "aria-label": "Expand" }, [iconNode("chevron", 12)]);
      chevron.classList.toggle("open", this.tree.isExpanded(row));
      chevron.addEventListener("click", (e) => {
        e.stopPropagation();
        this.tree.toggle(row);
        this.#render();
      });
      element.append(chevron);
    } else {
      element.append(el("span.chevron"));
    }
    if (isDocument) {
      element.append(el("span.glyph", {}, [iconNode("file", 14)]));
    } else if (kind === NodeKinds.Assembly) {
      element.append(el("span.glyph", {}, [iconNode("assembly", 16)]));
    } else {
      const swatch = el(`span.swatch${kind === NodeKinds.Body ? ".small" : ""}`);
      const chip = this.#chipOf(row);
      if (chip !== null) swatch.style.backgroundImage = chip;
      element.append(swatch);
    }
    element.append(el("span.name", { text: this.tree.name(row.document, row.node) }));
    if (!isDocument) {
      const ghosted = state === 2, hidden = state === 1;
      const actions = el("span.actions", {}, [
        this.#rowButton(ghosted ? "Unghost" : "Ghost", "ghost", ghosted, () =>
          this.#engine.nodeAction(row.document, row.node, ghosted ? NodeActions.Unghost : NodeActions.Ghost)),
        this.#rowButton(hidden ? "Show" : "Hide", hidden ? "eyeSlash" : "eye", hidden, () =>
          this.#engine.nodeAction(row.document, row.node, hidden ? NodeActions.Show : NodeActions.Hide)),
        this.#rowButton("Show only this, framed", "scope", false, () =>
          this.#engine.nodeAction(row.document, row.node, NodeActions.Isolate)),
      ]);
      element.append(actions);
    }
    const mark = state === 1 ? "eyeSlash" : state === 2 ? "ghost" : state === 3 ? "seeThrough" : null;
    if (mark) element.append(el("span.mark", {}, [iconNode(mark, 12)]));
    else {
      const count = this.tree.count(row);
      if (count) element.append(el("span.count", { text: count }));
    }

    element.addEventListener("click", (e) => {
      if (isDocument) {
        this.tree.toggle(row);
        this.#render();
        return;
      }
      this.#selected = { document: row.document, node: row.node };
      this.#engine.selectNode(row.document, row.node, e.shiftKey || e.metaKey || e.ctrlKey);
      this.#render();
    });
    element.addEventListener("pointerenter", () => this.#hoverRow(index));
    return element;
  }

  #rowButton(help, icon, on, press) {
    const button = el(`button.rowbutton${on ? ".on" : ""}`, { type: "button", title: help,
                                                            "aria-label": help }, [iconNode(icon, 13)]);
    button.addEventListener("click", (e) => {
      e.stopPropagation();
      press();
    });
    return button;
  }

  #hoverRow(index) {
    if (index === this.#pointerRow) return;
    this.#pointerRow = index;
    const row = this.tree.rows[index];
    if (!row || row.node === kDocumentRow) this.#engine.hoverNode(0, kNoNode);
    else this.#engine.hoverNode(row.document, row.node);
  }

  // The colour the part is drawn in, from its first occurrence's swatch, as its chip: the colour,
  // and past a diagonal 55% of the way across, the colour 16% toward ink.
  #chipOf(row) {
    const d = this.tree.documents[row.document];
    const n = d.model?.[row.node];
    if (!n || n.occurrenceEnd <= n.firstOccurrence) return null;
    const base = this.#swatches.bases[row.document];
    const color = base === undefined ? 0 : this.#swatches.colors[base + n.firstOccurrence] ?? 0;
    if (color === 0) return null;
    const rgb = [color & 255, (color >>> 8) & 255, (color >>> 16) & 255];
    const shade = rgb.map((c, i) => Math.round(c * 0.84 + kInk[i] * 0.16));
    return `linear-gradient(to bottom right, rgb(${rgb}) 55%, rgb(${shade}) 55%)`;
  }
}
