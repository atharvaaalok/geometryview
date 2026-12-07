// The modules the launcher shares with the page, from the page's own files: Web/viewer in the
// repository, or its copy in Launcher/web once packed (scripts/web.mjs), as web.mjs serves them.

import { existsSync } from "node:fs";

const repository = new URL("../../Web/viewer/", import.meta.url);
const root = existsSync(new URL("index.html", repository)) ? repository : new URL("../web/", import.meta.url);

/// The URL of a shared module, by its path under the page's files.
export const shared = (path) => new URL(path, root);
