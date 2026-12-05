// The page's side of the launcher's bridge: when the launcher opened this page, it passes a token,
// and the page takes requests from the AI app's tools and from programs that drive the viewer over
// a WebSocket to the launcher, and answers them; and sends the events those programs asked for.
// See Launcher/src/bridge.mjs.
//
//   launcher to page:  { id, method, params }
//   page to launcher:  { id, result }, { id, error, code }, or { event, params }

export function connectBridge(token, handlers) {
  let socket = null;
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
    // for: a launcher that starts has none.
    socket.onclose = () => {
      handlers.clients?.({ sessions: [] });
      handlers.subscribe?.({ events: [] });
      handlers.programs?.({ programs: [] });
      setTimeout(connect, 2000);
    };
  };
  connect();
  return {
    /** Sends an event a program asked for; dropped while the launcher is away. */
    emit(event, params) {
      if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ event, params }));
    },
  };
}
