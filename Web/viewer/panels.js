// An extension's HTML panel (ADR 0023, decision 5), as the page and the Mac app show it: a frame
// sandboxed with scripts alone, loaded from the viewer's own extension-panel.html, which runs the
// panel's page in a frame of its own, under a policy that lets nothing reach the network. The
// page in it talks to its extension over a MessageChannel: what it posts comes to `onmessage`,
// and `post` sends it what the extension posts.
//
// The page shows these in its side column or a sheet (viewer.js); the Mac app shows each in a
// web view of its own (App/Resources/extension-panel-host.html), so the frames are the same.

import { frameSource } from "./frames.js";

/// The viewer's look, as CSS variables a panel's page may use (Docs/api/protocol-2.md, "HTML
/// panels"): the chrome's colours, its type and its sizes, the same on every surface.
export const kPanelTheme = Object.freeze({
  scheme: "light",
  variables: Object.freeze({
    "--gv-paper": "#f2efe7",
    "--gv-sheet": "#f7f5ee",
    "--gv-sheet-sunk": "#ece8dd",
    "--gv-ink": "#231e16",
    "--gv-ink-soft": "#3a342a",
    "--gv-muted": "#6f685c",
    "--gv-faint": "#9a9284",
    "--gv-rule": "#ddd6c8",
    "--gv-highlight": "#fff4d6",
    "--gv-accent": "#5a82c6",
    "--gv-accent-wash": "#dde6f4",
    "--gv-caution": "#f4b829",
    "--gv-critical-wash": "#f8ddd3",
    "--gv-font": "\"Plex Mono\", Menlo, ui-monospace, monospace",
    "--gv-text-xs": "10.5px",
    "--gv-text-s": "11.5px",
    "--gv-text-m": "12.5px",
    "--gv-text-l": "13.5px",
    "--gv-line": "1.5px",
    "--gv-radius": "8px",
  }),
});

// The viewer's type, as a panel loads it: from its bytes, which the viewer reads once.
const kFonts = [["Regular", 400], ["Medium", 500], ["SemiBold", 600]];
let fonts = null;

/// The viewer's fonts, for panels: `{family, weight, data}`, read from `base`'s fonts folder.
/// None, where they can't be read: a panel then uses the variable's fallbacks.
export function panelFonts(base = new URL("./", import.meta.url)) {
  fonts ??= Promise.all(kFonts.map(async ([name, weight]) => {
    const answer = await fetch(new URL(`fonts/IBMPlexMono-${name}.ttf`, base));
    if (!answer.ok) throw new Error(`fonts: ${answer.status}`);
    return { family: "Plex Mono", weight, data: await answer.arrayBuffer() };
  })).catch(() => []);
  return fonts;
}

export class HtmlPanel {
  #port;
  #frame;

  /// `html`: the panel's page; `title`, for the frame's name; `onmessage(message)`: what it posts;
  /// `onfailed(why)`: a script of its threw. `wrapper`: where extension-panel.html is.
  constructor({ html, title = "", theme = kPanelTheme, fonts: given = [], onmessage, onfailed,
                wrapper = new URL("extension-panel.html", import.meta.url).href }) {
    const frame = document.createElement("iframe");
    frame.setAttribute("sandbox", "allow-scripts");
    frame.setAttribute("allow", "");
    frame.title = title;
    frame.className = "html-panel-frame";
    const channel = new MessageChannel();
    channel.port1.onmessage = ({ data }) => {
      if (data && "message" in data) onmessage?.(data.message);
      else if (data?.failed !== undefined) onfailed?.(String(data.failed));
    };
    frame.addEventListener("load", () => {
      frame.contentWindow.postMessage({ start: { html: String(html), title, theme, fonts: given, port: channel.port2 } },
                                      "*", [channel.port2]);
    }, { once: true });
    frameSource(frame, wrapper);
    this.element = frame;
    this.#frame = frame;
    this.#port = channel.port1;
  }

  /// Sends the page a message: it comes to `geometryView.onmessage`.
  post(message) {
    this.#port.postMessage({ message });
  }

  setTheme(theme) {
    this.#port.postMessage({ theme });
  }

  remove() {
    this.#port.close();
    this.#frame.remove();
  }
}
