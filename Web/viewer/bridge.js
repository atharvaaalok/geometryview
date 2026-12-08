// The page's side of the launcher's bridge: when the launcher opened this page, it passes a token,
// and the page takes requests from the AI app's tools and from programs that drive the viewer over
// a WebSocket to the launcher, and answers them; and sends the events those programs asked for.
// See Launcher/src/bridge.mjs.
//
//   launcher to page:  { id, method, params }
//   page to launcher:  { id, result }, { id, error, code }, or { event, params }
// and the page calls on the launcher, for its own interface, such as the Extensions page:
//   page to launcher:  { call, method, params }
//   launcher to page:  { reply, result }, or { reply, error, code }

// `left()` hears that the launcher went: what its programs showed is to go with it.
export function connectBridge(token, handlers, { left = () => {} } = {}) {
  let socket = null;
  let nextCall = 1;
  const calls = new Map();
  const connect = () => {
    socket = new WebSocket(`${location.protocol === "https:" ? "wss" : "ws"}://${location.host}` +
                           `/bridge?token=${encodeURIComponent(token)}`);
    socket.onmessage = async (event) => {
      let message;
      try {
        message = JSON.parse(event.data);
      } catch {
        return;
      }
      if (message?.reply !== undefined) {
        const call = calls.get(message.reply);
        calls.delete(message.reply);
        if (message.error !== undefined) call?.reject(Object.assign(new Error(String(message.error)), { code: message.code }));
        else call?.resolve(message.result);
        return;
      }
      const { id, method, params } = message;
      const answer = (reply) => {
        if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ id, ...reply }));
      };
      try {
        const handler = Object.hasOwn(handlers, method) ? handlers[method] : null;
        if (!handler) throw Object.assign(new Error(`The viewer does not know ${method}.`), { code: -32601 });
        answer({ result: await handler(params ?? {}) });
      } catch (error) {
        answer({ error: String(error?.message ?? error), ...(error?.code ? { code: error.code } : {}) });
      }
    };
    // The launcher may restart: keep trying, quietly. It keeps the page's token from one run to the
    // next, so this page joins it again. The programs connected went with it, and what they asked
    // for and showed: a launcher that starts has none, and numbers its sessions from 1 again.
    socket.onclose = () => {
      for (const call of calls.values()) call.reject(new Error("The launcher went away."));
      calls.clear();
      handlers.clients?.({ sessions: [] });
      handlers.subscribe?.({ events: [] });
      handlers.programs?.({ programs: [] });
      handlers["hooks.set"]?.({ points: [] });
      left();
      setTimeout(connect, 2000);
    };
  };
  connect();
  return {
    /** Sends an event a program asked for; dropped while the launcher is away. */
    emit(event, params) {
      if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ event, params }));
    },
    /** Calls on the launcher: resolves with its answer, or rejects with why. */
    call(method, params = {}) {
      if (socket?.readyState !== WebSocket.OPEN) return Promise.reject(new Error("The launcher isn't connected."));
      const call = nextCall++;
      socket.send(JSON.stringify({ call, method, params }));
      return new Promise((resolve, reject) => calls.set(call, { resolve, reject }));
    },
  };
}
