// A picture's view, as MCP's render_view and the protocol's picture take it: the page's own
// (Web/viewer/api/view.js), shared with its hub.

import { shared } from "./shared.mjs";

export const { COLOURS, STYLES, VIEWS, viewOf } = await import(shared("api/view.js"));
