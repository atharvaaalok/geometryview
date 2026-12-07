// The person's order of programs (ADR 0023, decision 3): the first in it that registers for a hook
// point owns it, and one that passes with `default` hands it to the next. Kept in
// ~/.geometryview/extensions.json as {"order": [names]}, beside what else that file comes to hold;
// a program not yet in it goes last, the first time it registers for a hook point, so what hover
// does never depends on which program happened to start first.

import { readFileSync, renameSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const kMostNames = 1000;

export class ProgramOrder {
  #path;
  #names = [];

  /// `home` is the launcher's folder (run-file.mjs); without one, the order lasts while it runs.
  constructor(home) {
    this.#path = home ? join(home, "extensions.json") : null;
  }

  // The file as it is now: the person may have changed it since.
  #read() {
    if (!this.#path) return { order: this.#names };
    try {
      const kept = JSON.parse(readFileSync(this.#path, "utf8"));
      if (kept && typeof kept === "object" && !Array.isArray(kept)) {
        const order = Array.isArray(kept.order) ? kept.order.filter((n) => typeof n === "string") : [];
        return { ...kept, order: [...new Set(order)].slice(0, kMostNames) };
      }
    } catch {
      // none yet, or not readable: begun again
    }
    return { order: [] };
  }

  #write(kept) {
    this.#names = kept.order;
    if (!this.#path) return;
    const temporary = `${this.#path}.${process.pid}.tmp`;
    try {
      writeFileSync(temporary, `${JSON.stringify(kept, null, 2)}\n`, { mode: 0o600 });
      renameSync(temporary, this.#path);
    } catch {
      // kept for this run only
    }
  }

  /// The names in order, each program's place; those named and not yet in it are added last.
  ranks(names) {
    const kept = this.#read();
    const missing = [...new Set(names)].filter((name) => !kept.order.includes(name));
    if (missing.length > 0 && kept.order.length < kMostNames) {
      kept.order = [...kept.order, ...missing].slice(0, kMostNames);
      this.#write(kept);
    } else {
      this.#names = kept.order;
    }
    return new Map(kept.order.map((name, index) => [name, index]));
  }

  /// The order, first to last.
  get names() {
    return [...this.#read().order];
  }

  /// Puts `name` at `index` in the order (the Programs view moves a program up or down).
  move(name, index) {
    const kept = this.#read();
    const order = kept.order.filter((n) => n !== name);
    order.splice(Math.max(0, Math.min(index, order.length)), 0, name);
    kept.order = order.slice(0, kMostNames);
    this.#write(kept);
    return [...kept.order];
  }
}
