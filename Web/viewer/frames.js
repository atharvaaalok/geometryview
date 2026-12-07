// How the page loads the sandboxed frames extensions run in (extension-frame.html) and show their
// HTML panels in (extension-panel.html).
//
// Served with the isolation headers, as the launcher, the Mac app and the iPhone shell serve it, a
// frame loads from its file, with the same headers. Served without them, as GitHub Pages serves
// it, the page is isolated by a service worker of its own (isolation-worker.js), which adds them to
// what it fetches; but no service worker sees a sandboxed frame's navigation, so the frame would
// come without COEP, and the browser blocks it inside a page that has it. There the frame is made
// from its file's text (srcdoc) instead: a srcdoc frame takes the page's COEP, as it takes all of
// the page's policies, and the page has no CSP, so the frame's policy is its own. Sandboxed with
// scripts alone, it has an opaque origin of its own all the same.

const texts = new Map(); // URL to the file's text, or null where it couldn't be read
const asked = new Map(); // URL to the promise of it

// Whether the page's own service worker isolates it: the only time frames are made from text.
const isolatedByWorker = () => self.crossOriginIsolated === true && !!navigator.serviceWorker?.controller;

/// Reads the page at `url` ahead, where frames are made from text, so `frameSource` has it at hand;
/// at once elsewhere.
export function frameReady(url) {
  if (!isolatedByWorker()) return Promise.resolve();
  if (!asked.has(url)) {
    asked.set(url, fetch(url)
      .then((response) => (response.ok ? response.text() : null))
      .catch(() => null)
      .then((text) => { texts.set(url, text); }));
  }
  return asked.get(url);
}

/// Points `frame` at the page at `url`: its text where the page's service worker isolates it and it
/// has been read (`frameReady`), else its URL, as before.
export function frameSource(frame, url) {
  const text = texts.get(url);
  if (typeof text === "string") frame.srcdoc = text;
  else frame.src = url;
}
