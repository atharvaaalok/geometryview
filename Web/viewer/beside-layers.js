// The annotation layers beside a model opened from a connected folder (Docs/api/annotations-1.md):
// its own, motor.annotations.json beside motor.step, and others under its name,
// motor.<name>.annotations.json, as a linter writes. The page isn't told when a file changes, so
// while it shows, it looks every 2 seconds for layers new, changed or gone.
//
// Each file is a layer of its own: one whose id another file shown has takes -2, -3 … after it,
// and one whose id is a program's form, c1:…, file- before it. Layer files dropped or opened count
// in that too, though they aren't looked at again.

const kSuffix = ".annotations.json";
const kLayerBytes = 16 << 20;

const kModel = /\.(step|stp|stl)$/i;

/**
 * Whether `name` is a layer beside a model whose name without its extension is `stem`. `models`
 * are the names of the model files in the same folder: motor.v2.annotations.json is motor.v2.step's
 * own where that is there, not a layer named v2 on motor.step.
 */
export function isBeside(name, stem, models = []) {
  if (name.length < stem.length + kSuffix.length || !name.startsWith(`${stem}.`) || !name.endsWith(kSuffix)) {
    return false;
  }
  const between = name.slice(stem.length, name.length - kSuffix.length);
  if (between === "") return true;
  if (between.length <= 1 || between.includes(".", 1)) return false;
  return !models.some((model) => kModel.test(model) && model.replace(/\.[^.]*$/, "") === stem + between);
}

/**
 * The id a layer file shows under: its own, unless another file shown has it, then with -2, -3 …
 * after it. One in the form a program's layers take on the viewer, c1:…, is the file's: file-c1:…,
 * so no program's layer replaces it, and it no program's.
 */
export function uniqueId(own, taken) {
  const base = /^c\d+:/.test(own) ? `file-${own}`.slice(0, 64) : own;
  let id = base;
  for (let n = 2; taken.has(id); n += 1) id = `${base.slice(0, 60)}-${n}`;
  return id;
}

const stemOf = (name) => name.replace(/\.[^.]*$/, "");

export class BesideLayers {
  #folders;
  #show;
  #clear;
  #every;
  #onTooLarge;
  #models = []; // [{ root, dir, stem }]
  #files = new Map(); // a key to { root, dir, name, lastModified, size, text, id }
  #timer = 0;
  #looking = null;
  #generation = 0;

  /**
   * `folders` lists and reads the connected folders ({ list, file }); `show(text)` and `clear(id)`
   * are the engine's. `onTooLarge(name)` hears of a layer past 16 MB.
   */
  constructor({ folders, show, clear, every = 2000, onTooLarge = () => {} }) {
    this.#folders = folders;
    this.#show = show;
    this.#clear = clear;
    this.#every = every;
    this.#onTooLarge = onTooLarge;
  }

  /** The ids of the layer files shown, by file name. */
  get shown() {
    return new Map([...this.#files.values()].filter((f) => f.id).map((f) => [f.name, f.id]));
  }

  /**
   * Follows the layers beside these models, each `{ root, path }` in a connected folder, and looks
   * at once. None stops looking. Layers beside a model no longer open went with it.
   */
  follow(models) {
    this.#generation += 1;
    this.#models = models.map(({ root, path }) => {
      const cut = path.lastIndexOf("/");
      return { root, dir: cut < 0 ? "" : path.slice(0, cut), stem: stemOf(path.slice(cut + 1)) };
    });
    for (const [key, file] of this.#files) {
      if (file.root !== undefined && !this.#besideOne(file.root, file.dir, file.name)) this.#files.delete(key);
    }
    clearInterval(this.#timer);
    this.#timer = 0;
    if (this.#models.length === 0) return Promise.resolve();
    this.#timer = setInterval(() => {
      if (globalThis.document?.visibilityState !== "hidden") this.look({ queue: false });
    }, this.#every);
    return this.look();
  }

  /** Forgets every layer file: what they were on closed, and their layers with it. */
  reset() {
    this.follow([]);
    this.#files.clear();
  }

  /**
   * Shows a layer file dropped or opened: not looked at again, but its id counts. `key` tells it
   * from other files, as a link's address does; a file shown again under the same key replaces it.
   * Resolves with the id it shows under, or null for one that can't be read.
   */
  async showFile(file, key = `\n${file.name}`) {
    const text = await file.text();
    return this.#showAs(key, { name: file.name, lastModified: file.lastModified, size: file.size, text });
  }

  /**
   * Looks once: shows the layers new or changed, and takes away those gone. A look asked for while
   * one runs follows it, unless `queue` is false, as the timer's are.
   */
  look({ queue = true } = {}) {
    if (this.#looking && !queue) return this.#looking;
    const run = (this.#looking ?? Promise.resolve()).then(() => this.#lookOnce())
      .finally(() => { if (this.#looking === run) this.#looking = null; });
    this.#looking = run;
    return run;
  }

  #besideOne(root, dir, name, models) {
    return this.#models.some((m) => m.root === root && m.dir === dir && isBeside(name, m.stem, models));
  }

  async #lookOnce() {
    const generation = this.#generation;
    const folders = new Map();
    for (const { root, dir } of this.#models) folders.set(`${root}\n${dir}`, { root, dir });
    for (const { root, dir } of folders.values()) {
      let entries;
      try {
        entries = await this.#folders.list(root, dir);
      } catch {
        continue; // not readable now: what shows stays
      }
      if (generation !== this.#generation) return;
      const here = new Set();
      // In order of their names, as the Mac takes them: a model's own layer keeps its id.
      entries.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
      const models = entries.filter((e) => e.kind === "file" && kModel.test(e.name)).map((e) => e.name);
      for (const { name, kind } of entries) {
        if (kind !== "file" || !this.#besideOne(root, dir, name, models)) continue;
        const path = dir ? `${dir}/${name}` : name;
        const key = `${root}/${path}`;
        here.add(key);
        const file = await this.#folders.file(root, path).catch(() => null);
        if (generation !== this.#generation) return;
        const known = this.#files.get(key);
        if (!file || (known && known.lastModified === file.lastModified && known.size === file.size)) continue;
        const record = { root, dir, name, lastModified: file.lastModified, size: file.size, text: null };
        if (file.size > kLayerBytes) {
          this.#files.set(key, { ...record, id: known?.id ?? null });
          this.#onTooLarge(name);
          continue;
        }
        record.text = await file.text();
        if (generation !== this.#generation) return;
        if (known?.text === record.text) this.#files.set(key, { ...record, id: known.id });
        else this.#showAs(key, record);
      }
      for (const [key, file] of this.#files) {
        if (file.root === root && file.dir === dir && !here.has(key)) {
          if (file.id) this.#clear(file.id);
          this.#files.delete(key);
        }
      }
    }
  }

  // Shows a layer under an id no other file shown has, and gives that id. One that can't be read
  // keeps the id it had, and the engine says what is wrong with it.
  #showAs(key, record) {
    let layer = null;
    try {
      layer = JSON.parse(record.text);
    } catch {
      layer = null;
    }
    const before = this.#files.get(key)?.id ?? null;
    const own = typeof layer?.id === "string" ? layer.id : null;
    let id = before;
    if (own !== null) {
      id = uniqueId(own, new Set([...this.#files].filter(([k]) => k !== key).map(([, f]) => f.id)));
      if (before && before !== id) this.#clear(before);
    }
    this.#files.set(key, { ...record, id });
    this.#show(own !== null && id !== own ? JSON.stringify({ ...layer, id }) : record.text);
    return id;
  }
}
