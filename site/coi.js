// GitHub Pages cannot set COOP/COEP headers. Wait until the service worker
// controls this document before loading code that reads the TV invitation.
const key = "woscap-coi-reload";
if ("serviceWorker" in navigator && location.protocol === "https:") {
  try {
  await navigator.serviceWorker.register("./coi-sw.js");
  await navigator.serviceWorker.ready;
  if (!navigator.serviceWorker.controller) {
    navigator.serviceWorker.addEventListener("controllerchange", () => location.reload(), { once: true });
    await new Promise(() => {});
  }
  if (!crossOriginIsolated && !sessionStorage.getItem(key)) {
    sessionStorage.setItem(key, "1");
    location.reload();
    await new Promise(() => {});
  }
  if (crossOriginIsolated) sessionStorage.removeItem(key);
  } catch (error) {
    console.error("Could not enable cross-origin isolation:", error);
  }
}
await import("./main.js");
