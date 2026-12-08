// The Extensions page (ADR 0023, decision 8): what the person has installed, the catalogues to find
// more in, and the install sheet, the one way a package is installed from a viewer. The same page
// on every surface: in the page over the view, and in the Mac app's sheet. Its `backend` answers
// the calls the launcher answers for it (Launcher/src/catalogues.mjs, `extensionCalls`), or, where
// there is no launcher, the page's own store (extensions-store.js): `call(method, params)`.
//
// GeometryView vouches for nothing it didn't check: a catalogue other than its own, and each entry
// from one, is marked "Not checked by GeometryView", and the install sheet says so before Install.
// Another publisher's entry in its own is marked as listed by it, its files checked, its code not
// reviewed.

import { kListed, kListedWhy } from "./api/catalogue.js";
import { sheetLines } from "./api/install.js";
import { el, pill, segmented } from "./ui.js";

const kUnchecked = "Not checked by GeometryView";

const mark = (text, kind = "") => el(`span.mark${kind ? `.${kind}` : ""}`, { text });
// How far GeometryView vouches for where an entry came from: not at all, or listed alone.
const vouched = (entry) => (entry.catalogue && !entry.catalogue.checked ? mark(kUnchecked, "unchecked")
                            : entry.listed ? mark(kListed, "listed") : null);

export class ExtensionsPage {
  element;
  #backend;
  #card;
  #tabs;
  #search;
  #body;
  #status;
  #tab = 0;
  #query = "";
  #searching = 0;
  #shown = null; // the entry whose page shows, or null for the list
  #sheet = null; // { prepared, resolve } while the install sheet shows
  #onClose;

  /// `backend.call(method, params)` answers as the launcher does. `onClose` hears the page close.
  constructor({ backend, onClose = () => {} }) {
    this.#backend = backend;
    this.#onClose = onClose;
    this.#tabs = segmented(["Installed", "Find", "Catalogues"], {
      help: "Extensions", onChange: (i) => this.#show(i),
    });
    this.#search = el("input.search", { type: "search", placeholder: "Search the catalogues", "aria-label": "Search the catalogues",
                                        spellcheck: "false" });
    this.#search.addEventListener("input", () => {
      this.#query = this.#search.value;
      clearTimeout(this.#searching);
      this.#searching = setTimeout(() => this.#render(), 200);
    });
    this.#body = el("div.body");
    this.#status = el("p.status", { hidden: true, role: "status" });
    this.#card = el("section.card.extensions-page", { role: "dialog", "aria-label": "Extensions",
                                                      onclick: (e) => e.stopPropagation() }, [
      el("div.head", {}, [el("h2", { text: "Extensions" }),
                          pill({ title: "Close", style: "ghostly", help: "Close the Extensions page", onPress: () => this.close() })]),
      el("div.controls", {}, [this.#tabs.element, this.#search]),
      this.#status,
      this.#body,
    ]);
    this.element = el("div.sheet.extensions", { hidden: true, onclick: () => this.close() }, [this.#card]);
    this.element.addEventListener("keydown", (event) => {
      if (event.key === "Escape") {
        event.stopPropagation();
        if (this.#sheet) this.#closeSheet(false);
        else if (this.#shown) this.#back();
        else this.close();
      }
    });
  }

  get shown() { return !this.element.hidden; }

  /// Opens the page: on Installed, or on `tab` ("installed", "find" or "catalogues").
  open(tab = "installed") {
    this.element.hidden = false;
    this.#show(Math.max(0, ["installed", "find", "catalogues"].indexOf(tab)));
    if (tab === "find") this.#search.focus();
  }

  /// Opens the page on `id`'s entry in the person's catalogues, as a link to it asks
  /// (`?extension=<id>`): its page, where the person installs it or doesn't; Find, searching for
  /// it, if no catalogue lists it.
  async show(id) {
    this.open("find");
    this.#search.value = id;
    this.#query = id;
    try {
      const { results } = await this.#call("extensions.search", { query: id });
      const entry = results.find((r) => r.id === id);
      if (entry && this.#query === id) return this.#open({ ...entry, kind: "found" });
    } catch {
      // Find says why, as it renders.
    }
    return this.#render();
  }

  close() {
    if (this.#sheet) this.#closeSheet(false);
    this.element.hidden = true;
    this.#onClose();
  }

  /// Shows the install sheet for `id`, as an AI app proposed: resolves `{ installed, version?,
  /// name? }` once the person chose. The page is left as it was: closed again if it was closed.
  async propose({ id, catalogue = null }) {
    const wasShown = this.shown;
    this.element.hidden = false;
    this.#show(1);
    const answer = await this.#install({ id, catalogue: catalogue ? { url: catalogue } : null, name: id }, { proposed: true });
    if (!wasShown && this.shown) this.close();
    return answer;
  }

  /// Asks the person to start a program an AI app asked for, one they start themselves: resolves
  /// `{ started }` once they chose. The page is left as it was.
  async proposeStart({ name, command }) {
    const wasShown = this.shown;
    this.element.hidden = false;
    this.#show(0);
    const chosen = await new Promise((resolve) => {
      this.#sheet = { resolve };
      this.#card.append(el("div.install-sheet", { role: "alertdialog", "aria-label": `Start ${name}` }, [
        el("div.panel", {}, [
          el("h3", { text: `Start ${name}?` }),
          el("p.proposed", { text: "An AI app asked to start it. Nothing starts unless you choose to." }),
          el("dl.facts", {}, [
            el("dt", { text: "Runs" }),
            el("dd", { text: command }),
          ]),
          el("p.warning", { text: "The program can read and change your files and reach the network, as your own " +
                                   "programs can." }),
          this.#actions("Start"),
        ]),
      ]));
      this.#card.querySelector(".install-sheet .cancel")?.focus();
    });
    if (!wasShown && this.shown) this.close();
    return { started: chosen };
  }

  // A sheet's Cancel and its choice; Cancel is marked so it can have the focus.
  #actions(title) {
    const cancel = pill({ title: "Cancel", style: "ghostly", onPress: () => this.#closeSheet(false) });
    cancel.classList.add("cancel");
    const confirm = pill({ title, onPress: () => this.#closeSheet(true) });
    confirm.classList.add("confirm");
    return el("div.actions", {}, [cancel, confirm]);
  }

  #show(tab) {
    this.#tab = tab;
    this.#tabs.selected = tab;
    this.#shown = null;
    this.#search.hidden = tab !== 1;
    this.#render();
  }

  #say(text, { error = false } = {}) {
    this.#status.hidden = !text;
    this.#status.textContent = text ?? "";
    this.#status.classList.toggle("error", error);
  }

  async #call(method, params = {}) {
    return this.#backend.call(method, params);
  }

  async #render() {
    const tab = this.#tab;
    const query = this.#query;
    this.#say("");
    try {
      let content;
      if (this.#shown) content = this.#entryPage(this.#shown);
      else if (tab === 0) content = await this.#installed();
      else if (tab === 1) content = await this.#found(query);
      else content = await this.#catalogues();
      // Left as it is if the person moved on meanwhile.
      if (tab === this.#tab && query === this.#query) this.#body.replaceChildren(...[].concat(content));
    } catch (error) {
      if (tab === this.#tab) {
        this.#body.replaceChildren();
        this.#say(error.message, { error: true });
      }
    }
  }

  // ---- Installed ------------------------------------------------------------------------------

  async #installed() {
    const { installed, updates } = await this.#call("extensions.list");
    if (installed.length === 0) {
      return el("p.empty", { text: "Nothing is installed. Find extensions in the catalogues, or add a package of your own " +
                                   "with geometryview extensions add." });
    }
    const updating = new Map(updates.map((u) => [u.id, u]));
    return el("ul.rows", {}, installed.sort((a, b) => a.name.localeCompare(b.name)).map((entry) => {
      const update = updating.get(entry.id);
      return this.#row(entry, [
        !entry.enabled ? mark("Disabled") : null,
        entry.enabled && entry.program?.state === "running" ? mark("Running") : null,
        entry.enabled && entry.program?.state === "failed" ? mark("Program failed", "bad") : null,
        entry.linked ? mark("Linked") : null,
        entry.problems.length > 0 ? mark("Can't run", "bad") : null,
        vouched(entry),
        update ? mark(`Update: ${update.version}`, "update") : null,
      ], () => this.#open({ ...entry, kind: "installed", update }));
    }));
  }

  #row(entry, marks, onOpen) {
    return el("li", {}, [el("button.row", { type: "button", onclick: onOpen }, [
      el("div.line", {}, [el("span.name", { text: entry.name }), el("span.version", { text: entry.version }),
                          el("span.publisher", { text: entry.publisher ? `by ${entry.publisher}` : "" })]),
      entry.description ? el("div.description", { text: entry.description }) : null,
      el("div.marks", {}, marks.filter(Boolean)),
    ])]);
  }

  // ---- Find -----------------------------------------------------------------------------------

  async #found(query) {
    const { results } = await this.#call("extensions.search", { query });
    if (results.length === 0) {
      return el("p.empty", { text: query ? `Nothing in your catalogues matches “${query}”.` : "Your catalogues list nothing yet." });
    }
    return el("ul.rows", {}, results.map((entry) => this.#row(entry, [
      vouched(entry),
      entry.installed ? mark(entry.update ? `Installed ${entry.installed}; update` : "Installed", entry.update ? "update" : "") : null,
      entry.runs ? null : mark("Doesn't run here", "bad"),
    ], () => this.#open({ ...entry, kind: "found" }))));
  }

  // ---- An entry's page ------------------------------------------------------------------------

  #open(entry) {
    this.#shown = entry;
    this.#search.hidden = true;
    this.#render();
  }

  #back() {
    this.#shown = null;
    this.#search.hidden = this.#tab !== 1;
    this.#render();
  }

  #entryPage(entry) {
    const facts = [];
    const fact = (key, value) => facts.push(el("dt", { text: key }), el("dd", {}, [].concat(value)));
    fact("Version", entry.installed && entry.kind === "found" && entry.installed !== entry.version
      ? `${entry.version}; ${entry.installed} installed` : entry.version);
    if (entry.catalogue) {
      fact("From", [entry.catalogue.name ?? entry.catalogue.url, vouched(entry)]);
    } else if (entry.kind === "installed") {
      fact("From", entry.linked ? "A folder on this computer, linked" : "Added by you");
    }
    if (entry.kind === "installed") fact("Signed", entry.signed ? "Yes: updates must be signed by the same key" : "No");
    fact("Does", el("ul.abilities", {}, sheetLines(entry).map((line) => el("li", { text: line }))));
    if (entry.program) fact("Its program", entry.program.why ? `${entry.program.state}: ${entry.program.why}` : entry.program.state);
    if (entry.problems?.length > 0) fact("Can't run", el("ul.abilities", {}, entry.problems.map((p) => el("li", { text: p }))));
    if (entry.homepage) fact("Homepage", el("a", { href: entry.homepage, target: "_blank", rel: "noreferrer noopener", text: entry.homepage }));

    const actions = [];
    if (entry.kind === "found") {
      if (entry.runs && (!entry.installed || entry.update)) {
        actions.push(pill({ title: entry.installed ? `Update to ${entry.version}` : "Install…", onPress: () => this.#install(entry) }));
      }
      if (!entry.runs) actions.push(el("span.why", { text: entry.why }));
    } else {
      if (entry.update) {
        actions.push(pill({ title: `Update to ${entry.update.version}…`, onPress: () =>
          this.#install({ ...entry, catalogue: { url: entry.update.catalogue } }, { version: entry.update.version }) }));
      }
      // Its program, where a launcher runs it.
      if (entry.enabled && entry.program && entry.program.state !== "disabled") {
        const running = entry.program.state === "running" || entry.program.state === "restarting";
        actions.push(pill({ title: running ? "Stop" : "Start", onPress: () => this.#startOrStop(entry, running ? "stop" : "start") }));
      }
      actions.push(pill({ title: entry.enabled ? "Disable" : "Enable", onPress: () => this.#change(
        "extensions.enable", { id: entry.id, enabled: !entry.enabled }, `${entry.name} is ${entry.enabled ? "disabled" : "enabled"}.`) }));
      actions.push(pill({ title: "Uninstall", onPress: () => this.#change(
        "extensions.remove", { id: entry.id }, `${entry.name} is uninstalled. What it kept stays.`) }));
    }
    return el("article.entry", {}, [
      pill({ title: "← Back", style: "ghostly", help: "Back to the list", onPress: () => this.#back() }),
      el("h3", { text: entry.name }),
      el("p.byline", { text: `${entry.publisher ? `by ${entry.publisher} · ` : ""}${entry.id}` }),
      entry.description ? el("p.description", { text: entry.description }) : null,
      el("dl.facts", {}, facts),
      el("div.actions", {}, actions),
    ]);
  }

  // Starts or stops an installed package's program, and shows its page again as it is now.
  async #startOrStop(entry, which) {
    try {
      const { installed } = await this.#call(`extensions.${which}`, { id: entry.id });
      this.#shown = { ...installed, kind: "installed", update: entry.update };
      await this.#render();
      this.#say(which === "start" ? `${entry.name}'s program is running.` : `${entry.name}'s program is stopped.`);
    } catch (error) {
      this.#say(error.message, { error: true });
    }
  }

  async #change(method, params, said) {
    try {
      await this.#call(method, params);
      this.#shown = null;
      this.#tab = 0;
      this.#tabs.selected = 0;
      this.#search.hidden = true;
      await this.#render();
      this.#say(said);
    } catch (error) {
      this.#say(error.message, { error: true });
    }
  }

  // ---- The install sheet ----------------------------------------------------------------------

  // Downloads and checks the package, then asks: resolves { installed, version? }.
  async #install(entry, { version = null, proposed = false } = {}) {
    this.#say(`Downloading ${entry.name} and checking it…`);
    let prepared;
    try {
      prepared = await this.#call("extensions.prepare", { id: entry.id, catalogue: entry.catalogue?.url ?? null,
                                                          ...(version ? { version } : {}) });
    } catch (error) {
      this.#say(error.message, { error: true });
      if (proposed) return { installed: false, why: error.message };
      return { installed: false };
    }
    this.#say("");
    const chosen = await new Promise((resolve) => {
      this.#sheet = { prepared, resolve };
      this.#card.append(this.#sheetElement(prepared, proposed));
      // Cancel has the focus, so a stray Return installs nothing.
      this.#card.querySelector(".install-sheet .cancel")?.focus();
    });
    if (!chosen) {
      await this.#call("extensions.cancel", { ticket: prepared.ticket }).catch(() => {});
      return { installed: false };
    }
    try {
      const { installed } = await this.#call("extensions.install", { ticket: prepared.ticket });
      this.#shown = null;
      this.#show(0);
      this.#say(`${installed.name} ${installed.version} is installed.`);
      return { installed: true, version: installed.version, name: installed.name };
    } catch (error) {
      this.#say(error.message, { error: true });
      return { installed: false, why: error.message };
    }
  }

  #sheetElement(prepared, proposed) {
    const unchecked = !prepared.catalogue.checked;
    return el("div.install-sheet", { role: "alertdialog", "aria-label": `Install ${prepared.name}` }, [
      el("div.panel", {}, [
        el("h3", { text: `${prepared.installed ? "Update" : "Install"} ${prepared.name} ${prepared.version}?` }),
        proposed ? el("p.proposed", { text: "An AI app proposed this. Nothing is installed unless you choose to." }) : null,
        el("p.byline", { text: `by ${prepared.publisher} · ${prepared.id}` }),
        el("dl.facts", {}, [
          el("dt", { text: "From" }),
          el("dd", {}, [prepared.catalogue.name, vouched(prepared)]),
          el("dt", { text: "Signed" }),
          el("dd", { text: prepared.signed ? `With key ${prepared.signed.key}` : "No" }),
          el("dt", { text: "Does" }),
          el("dd", {}, [el("ul.abilities", {}, sheetLines(prepared).map((line) => el("li", { text: line })))]),
          ...(prepared.installed ? [el("dt", { text: "Replaces" }), el("dd", { text: prepared.installed })] : []),
        ]),
        unchecked ? el("p.warning", { text: `${kUnchecked}: what it does is its publisher's to answer for. ` +
                                            "Install it only if you trust them." }) : null,
        !unchecked && prepared.listed ? el("p.warning", { text: `${kListedWhy}. What it does is its publisher's to ` +
                                                                "answer for: install it only if you trust them." }) : null,
        this.#actions(prepared.installed ? "Update" : "Install"),
      ]),
    ]);
  }

  #closeSheet(chosen) {
    const sheet = this.#sheet;
    if (!sheet) return;
    this.#sheet = null;
    this.#card.querySelector(".install-sheet")?.remove();
    sheet.resolve(chosen);
  }

  // ---- Catalogues -----------------------------------------------------------------------------

  async #catalogues() {
    const { catalogues } = await this.#call("extensions.catalogues", { fresh: true });
    const field = el("input.url", { type: "url", placeholder: "https://…/geometryview-catalogue.json",
                                    "aria-label": "A catalogue's address", spellcheck: "false" });
    const add = async () => {
      if (!field.value.trim()) return;
      this.#say("Reading the catalogue…");
      try {
        const { catalogue } = await this.#call("extensions.addCatalogue", { url: field.value.trim() });
        await this.#render();
        this.#say(`${catalogue.name} is added: ${catalogue.count} extensions. ${kUnchecked}: what it lists is its owner's to answer for.`);
      } catch (error) {
        this.#say(error.message, { error: true });
      }
    };
    field.addEventListener("keydown", (event) => {
      if (event.key === "Enter") add();
    });
    return [
      el("ul.rows.catalogues", {}, catalogues.map((c) => el("li", {}, [el("div.row", {}, [
        el("div.line", {}, [el("span.name", { text: c.name }),
                            el("span.version", { text: c.error ? "" : `${c.count} extensions` })]),
        el("div.description", { text: c.url }),
        c.error ? el("div.description.error", { text: c.error }) : null,
        c.left > 0 ? el("div.description", { text: `${c.left} entr${c.left === 1 ? "y" : "ies"} left out: ${c.problems[0] ?? ""}` }) : null,
        el("div.marks", {}, [c.checked ? mark("GeometryView's own") : mark(kUnchecked, "unchecked"),
                             c.checked ? null : pill({ title: "Remove", style: "ghostly", help: `Remove ${c.name}`,
                                                       onPress: () => this.#change("extensions.removeCatalogue", { url: c.url },
                                                                                   `${c.name} is removed. What you installed from it stays.`)
                                                         .then(() => this.#show(2)) })]),
      ])]))),
      el("div.add", {}, [field, pill({ title: "Add catalogue", onPress: add })]),
      el("p.note", { text: "A catalogue is a list of packages at an address, kept by whoever publishes it. GeometryView " +
                          "checks its own alone." }),
    ];
  }
}
