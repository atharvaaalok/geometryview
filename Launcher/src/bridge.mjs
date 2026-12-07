// The bridge between the launcher and its viewers: requests from the AI app's tools and from
// programs that drive the viewer to the viewer most recently connected or asked for, its answers,
// and the events it sends. A viewer is a page in a browser, or the Mac app, which joins through its
// network service (ADR 0020, decision 11). Messages are JSON:
//   launcher to viewer:  { id, method, params }
//   viewer to launcher:  { id, result }, { id, error, code }, or { event, params }

export class Bridge {
  /// Called with (event, params) for each event the newest viewer sends.
  onevent = null;
  /// Called once a viewer connects, with nothing: to tell it again what it should send.
  onattach = null;
  /// Called when the viewer requests go to may have changed: one connected, went, or was preferred.
  onchange = null;
  #pages = [];
  #kinds = new WeakMap();
  #pending = new Map();
  #next = 1;
  #waiting = [];

  /// Takes a viewer's connection, from acceptWebSocket: a page's ("browser"), or the Mac app's
  /// ("mac").
  attach(connection, { kind = "browser" } = {}) {
    this.#kinds.set(connection, kind);
    this.#pages.push(connection);
    connection.onmessage = (text) => {
      let message;
      try {
        message = JSON.parse(text);
      } catch {
        return;
      }
      if (typeof message?.event === "string" && message.id === undefined) {
        if (connection === this.#pages.at(-1)) this.onevent?.(message.event, message.params ?? {});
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
      this.onchange?.();
      for (const [id, pending] of this.#pending) {
        if (pending.page === connection) {
          this.#pending.delete(id);
          clearTimeout(pending.timer);
          pending.reject(new Error("The viewer's page was closed."));
        }
      }
    };
    for (const waiting of this.#waiting.filter((w) => !w.kind || w.kind === kind)) waiting.done(connection);
    this.onattach?.();
    this.onchange?.();
  }

  /// The viewer requests go to, or null with none connected.
  /// Every viewer connected, oldest first.
  get pages() { return [...this.#pages]; }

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

  /// Whether a viewer of `kind` is connected.
  has(kind) { return this.#pages.some((page) => this.#kinds.get(page) === kind); }

  /// Sends requests to the newest viewer of `kind` from now on, waiting up to `timeoutMs` for one
  /// to connect.
  async prefer(kind, timeoutMs) {
    const page = await this.page(timeoutMs, kind);
    this.#pages = [...this.#pages.filter((p) => p !== page), page];
    this.onattach?.();
    this.onchange?.();
  }

  /// The newest viewer, of `kind` if given, waiting up to `timeoutMs` for one to connect.
  page(timeoutMs, kind = null) {
    const found = this.#pages.findLast((page) => !kind || this.#kinds.get(page) === kind);
    if (found) return Promise.resolve(found);
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.#waiting = this.#waiting.filter((w) => w !== waiting);
        reject(new Error(kind === "mac" ? "The GeometryView app did not join in time."
                                        : "The viewer did not open in a browser in time."));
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
    const page = await this.page(waitMs);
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
