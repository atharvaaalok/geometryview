// The hosted viewer moved to https://geometryview.github.io/ (index.html says so): the service
// worker the old viewer registered here is replaced by this one, which takes itself away.
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (event) => event.waitUntil(self.registration.unregister()));
