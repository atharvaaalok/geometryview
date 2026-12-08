// The library an extension inside the viewer runs with (ADR 0023, decision 4): the Worker its
// frame makes (extension-frame.html) runs this first, as a classic script from a data: URL, then
// the extension's module, and calls the module's `activate(viewer)`.
//
// `viewer` is the client the JavaScript library's `connect()` gives a program outside
// (Launcher/client/index.mjs): `welcome`, `request`, `on`, `off`, `subscribe`, `handle`, `close`
// and `onclose`, over the port the page gave it rather than a WebSocket, with the hello said by
// the page. `fetch` is the page's, for the origins the extension's manifest lists: the frame's own
// network is none.
//
// The module is one file (a bundle): a data: URL has no folder to import others from.

"use strict";
{
  const kMethodsOfFetch = new Set(["GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"]);
  // Taken before the extension's module runs, so what it changes of the globals reaches neither
  // the ports nor what is said on them.
  const post = Function.prototype.call.bind(MessagePort.prototype.postMessage);
  const { parse, stringify } = JSON;
  let port = null;
  let control = null;

  class ViewerError extends Error {
    constructor({ code, message, data }) {
      super(message);
      this.code = code;
      this.data = data;
    }
  }

  // The connection to the viewer, as a program outside has it.
  class Viewer {
    welcome = null;
    onclose = null;
    #pending = new Map();
    #listeners = new Map();
    #handlers = new Map();
    #next = 1;
    #open = true;

    constructor(welcome) {
      this.welcome = welcome;
    }

    message(text) {
      let message;
      try {
        message = parse(text);
      } catch {
        return;
      }
      if (typeof message.method === "string" && message.id !== undefined && message.id !== null) {
        this.#answer(message);
      } else if (message.id !== undefined && message.id !== null && this.#pending.has(message.id)) {
        const { resolve, reject } = this.#pending.get(message.id);
        this.#pending.delete(message.id);
        if (message.error) reject(new ViewerError(message.error));
        else resolve(message.result);
      } else if (typeof message.method === "string") {
        // What this extension is offered changed, as the viewer did (api/2.3).
        if (message.method === "host" && message.params && typeof message.params === "object") this.welcome = message.params;
        for (const listener of this.#listeners.get(message.method) ?? []) {
          try {
            listener(message.params);
          } catch (error) {
            console.error(error);
          }
        }
      }
    }

    // The viewer asks: a hook's question. Its handler's answer goes back, or an error.
    async #answer({ id, method, params }) {
      const heard = performance.now();
      const handler = this.#handlers.get(method);
      let reply;
      try {
        if (!handler) throw Object.assign(new Error(`This extension doesn't answer ${method}.`), { code: -32601 });
        reply = { jsonrpc: "2.0", id, result: (await handler(params)) ?? {} };
      } catch (error) {
        reply = { jsonrpc: "2.0", id, error: { code: Number.isInteger(error?.code) ? error.code : -32603,
                                               message: String(error?.message ?? error) } };
      }
      // How long it took here, which its hook's budget counts: not the viewer's own wait, before
      // the question reached it or after the answer left.
      reply.tookMs = performance.now() - heard;
      if (this.#open) post(port, { rpc: stringify(reply) });
    }

    closed() {
      if (!this.#open) return;
      this.#open = false;
      for (const { reject } of this.#pending.values()) reject(new Error("The connection to the viewer closed."));
      this.#pending.clear();
      this.onclose?.();
    }

    /// Asks the viewer to do `method`, and returns its result; throws a ViewerError for its errors.
    request(method, params = {}) {
      if (!this.#open) return Promise.reject(new Error("The connection to the viewer is closed."));
      const id = this.#next++;
      return new Promise((resolve, reject) => {
        this.#pending.set(id, { resolve, reject });
        post(port, { rpc: stringify({ jsonrpc: "2.0", id, method, params }) });
      });
    }

    /// Calls `listener(params)` for each `event` the viewer sends. Events come only once subscribed.
    on(event, listener) {
      if (!this.#listeners.has(event)) this.#listeners.set(event, new Set());
      this.#listeners.get(event).add(listener);
      return this;
    }

    off(event, listener) {
      this.#listeners.get(event)?.delete(listener);
      return this;
    }

    /// Answers the viewer's `method` (a hook's question, as `hook.hover`) with `handler(params)`,
    /// or its promise; none to stop answering.
    handle(method, handler) {
      if (handler) this.#handlers.set(method, handler);
      else this.#handlers.delete(method);
      return this;
    }

    /// Asks for these events, in place of any asked for before.
    subscribe(events) {
      return this.request("subscribe", { events });
    }

    /// Ends the extension's session: the page stops it.
    close() {
      if (this.#open) post(port, { close: true });
      this.closed();
    }
  }

  // The network, through the page: it allows the origins the manifest lists, without the
  // person's cookies, and follows no redirect.
  let nextFetch = 1;
  const fetches = new Map();
  const pageFetch = async (input, init = {}) => {
    const request = new Request(input, init);
    const method = request.method.toUpperCase();
    if (!kMethodsOfFetch.has(method)) throw new TypeError(`fetch: ${method} is not offered.`);
    const body = method === "GET" || method === "HEAD" ? null : await request.arrayBuffer();
    const id = nextFetch++;
    const answer = await new Promise((resolve) => {
      fetches.set(id, resolve);
      post(port, { fetch: { id, url: request.url, method, headers: [...request.headers], body } }, body ? [body] : []);
    });
    if (answer.error) throw new TypeError(answer.error);
    return new Response(answer.body, { status: answer.status, statusText: answer.statusText,
                                       headers: answer.headers });
  };
  Object.defineProperty(self, "fetch", { value: pageFetch, writable: false, configurable: false });
  // No Worker of its own: one would run beyond the frame's watch on a busy extension.
  Object.defineProperty(self, "Worker", { value: undefined, writable: false, configurable: false });

  const start = async ({ port: given, control: watched, module, welcome }) => {
    port = given;
    control = watched;
    control.onmessage = ({ data }) => {
      if (data?.ping !== undefined) post(control, { pong: data.ping });
    };
    const viewer = new Viewer(welcome);
    port.onmessage = ({ data }) => {
      if (typeof data?.rpc === "string") viewer.message(data.rpc);
      else if (data?.fetched) {
        fetches.get(data.fetched.id)?.(data.fetched);
        fetches.delete(data.fetched.id);
      } else if (data?.closed) viewer.closed();
    };
    try {
      const bytes = new TextEncoder().encode(module);
      let binary = "";
      for (let i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
      const loaded = await import(`data:text/javascript;base64,${btoa(binary)}`);
      if (typeof loaded.activate !== "function") throw new Error("Its module exports no activate(viewer).");
      await loaded.activate(viewer);
      post(control, { ready: true });
    } catch (error) {
      post(control, { failed: String(error?.message ?? error) });
    }
  };

  self.addEventListener("message", (event) => {
    if (event.data?.start && !port) start(event.data.start);
  }, { once: true });
}
