// The bridge between the launcher and its viewers: requests from the AI app's tools and from
// programs that drive the viewer to the viewer most recently connected or asked for, its answers,
// and the events it sends. A viewer is a page in a browser, or the Mac app, which joins through its
// network service (ADR 0020, decision 11). Messages are JSON:
//   launcher to viewer:  { id, method, params }
//   viewer to launcher:  { id, result }, { id, error, code }, or { event, params }
// A viewer may call on the launcher too, for what its own interface does there, such as its
// Extensions page (ADR 0023, decision 8):
//   viewer to launcher:  { call, method, params }
//   launcher to viewer:  { reply, result }, or { reply, error, code }

export class Bridge {
  /// Answers a viewer's call: (method, params, viewer) to its result, or throws. Null for none.
  oncall = null;
  /// Called with (event, params, viewer) for each event the newest viewer sends.
  onevent = null;
  /// Called when the viewer requests go to changes, a viewer connecting, preferred or the newest
  /// closing: with the one they went to before, if it is still connected, to clear what was shown
  /// there, else null. The newest is to be told again what it should send and show.
  onattach = null;
  /// Called when the last viewer connected went: requests have none to go to, until one connects.
  ondetach = null;
  /// Called when the viewer requests go to may have changed: one connected, went, or was preferred.
  onchange = null;
  #pages = [];
  #current = null; // the newest, as onattach was last told
  #kinds = new WeakMap();
  #versions = new WeakMap(); // the GeometryView a viewer is, where it said: the Mac app's
  #pending = new Map();
  #next = 1;
  #waiting = [];

  /// Takes a viewer's connection, from acceptWebSocket: a page's ("browser"), or the Mac app's
  /// ("mac"), with the `version` of GeometryView it is, where it says. A page is the launcher's own.
  attach(connection, { kind = "browser", version = null } = {}) {
    this.#kinds.set(connection, kind);
    if (version) this.#versions.set(connection, version);
    this.#pages.push(connection);
    connection.onmessage = (text) => {
      let message;
      try {
        message = JSON.parse(text);
      } catch {
        return;
      }
      if (typeof message?.event === "string" && message.id === undefined) {
        if (connection === this.#pages.at(-1)) this.onevent?.(message.event, message.params ?? {}, connection);
        return;
      }
      if (message?.call !== undefined && typeof message.method === "string") {
        this.#answerCall(connection, message);
        return;
      }
      const pending = this.#pending.get(message?.id);
      if (!pending) return;
      this.#pending.delete(message.id);
      clearTimeout(pending.timer);
      if (message.error !== undefined) {
        pending.reject(Object.assign(new Error(String(message.error)),
                                     Number.isInteger(message.code) ? { code: message.code } : {}));
      } else {
        pending.resolve(message.result);
      }
    };
    connection.onclose = () => {
      this.#pages = this.#pages.filter((page) => page !== connection);
      this.#newestChanged();
      this.onchange?.();
      for (const [id, pending] of this.#pending) {
        if (pending.page === connection) {
          this.#pending.delete(id);
          clearTimeout(pending.timer);
          pending.reject(Object.assign(new Error("The viewer's page was closed."), { gone: true }));
        }
      }
    };
    for (const waiting of this.#waiting.filter((w) => !w.kind || w.kind === kind)) waiting.done(connection);
    this.#newestChanged();
    this.onchange?.();
  }

  // Tells onattach if the viewer requests go to changed, or ondetach if there is none now.
  #newestChanged() {
    const newest = this.#pages.at(-1) ?? null;
    if (newest === this.#current) return;
    const previous = this.#pages.includes(this.#current) ? this.#current : null;
    this.#current = newest;
    if (newest) this.onattach?.(previous);
    else this.ondetach?.();
  }

  async #answerCall(connection, { call, method, params }) {
    const send = (reply) => {
      if (this.#pages.includes(connection)) connection.send(JSON.stringify({ reply: call, ...reply }));
    };
    try {
      if (!this.oncall) throw Object.assign(new Error(`The launcher does not know ${method}.`), { code: -32601 });
      send({ result: (await this.oncall(method, params && typeof params === "object" ? params : {}, connection)) ?? {} });
    } catch (error) {
      send({ error: String(error?.message ?? error), ...(Number.isInteger(error?.code) ? { code: error.code } : {}) });
    }
  }

  /// Every viewer connected, oldest first.
  get pages() { return [...this.#pages]; }

  /// The viewer requests go to, or null with none connected.
  get newest() {
    return this.#pages.at(-1) ?? null;
  }

  /// Tells one viewer something it needn't answer.
  tell(page, method, params = {}) {
    if (this.#pages.includes(page)) page.send(JSON.stringify({ method, params }));
  }

  get connected() { return this.#pages.length > 0; }

  /// The kind of the viewer requests go to, or null with none connected.
  get kind() { return this.#pages.length > 0 ? this.#kinds.get(this.#pages.at(-1)) : null; }

  /// The version of GeometryView the viewer requests go to is, where it said; else null.
  get version() { return this.#pages.length > 0 ? this.#versions.get(this.#pages.at(-1)) ?? null : null; }

  /// Whether a viewer of `kind` is connected.
  has(kind) { return this.#pages.some((page) => this.#kinds.get(page) === kind); }

  /// Sends requests to the newest viewer of `kind` from now on, waiting up to `timeoutMs` for one
  /// to connect.
  async prefer(kind, timeoutMs) {
    const page = await this.page(timeoutMs, kind);
    this.#pages = [...this.#pages.filter((p) => p !== page), page];
    this.#newestChanged();
    this.onchange?.();
  }

  /// The newest viewer, of `kind` if given, waiting up to `timeoutMs` for one to connect.
  page(timeoutMs, kind = null) {
    const found = this.#pages.findLast((page) => !kind || this.#kinds.get(page) === kind);
    if (found) return Promise.resolve(found);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.#waiting = this.#waiting.filter((w) => w !== waiting);
        reject(Object.assign(new Error(kind === "mac" ? "The GeometryView app did not join in time."
                                                      : "The viewer did not open in a browser in time."),
                             { gone: true }));
      }, timeoutMs);
      const waiting = {
        kind,
        done: (page) => {
          clearTimeout(timer);
          this.#waiting = this.#waiting.filter((w) => w !== waiting);
          resolve(page);
        },
      };
      this.#waiting.push(waiting);
    });
  }

  /// Asks the newest page to do `method`, and returns its result.
  async request(method, params = {}, { timeoutMs = 120_000, waitMs = 30_000 } = {}) {
    return this.requestTo(await this.page(waitMs), method, params, { timeoutMs });
  }

  /// Asks one viewer, connected, to do `method`, and returns its result.
  async requestTo(page, method, params = {}, { timeoutMs = 120_000 } = {}) {
    if (!this.#pages.includes(page)) throw Object.assign(new Error("That viewer is gone."), { gone: true });
    const id = this.#next++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.#pending.delete(id);
        reject(new Error(`The viewer did not answer ${method} in time.`));
      }, timeoutMs);
      this.#pending.set(id, { resolve, reject, timer, page });
      page.send(JSON.stringify({ id, method, params }));
    });
  }

  close() {
    for (const page of this.#pages) page.close();
  }
}
