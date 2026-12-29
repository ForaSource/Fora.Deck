const api = globalThis.browser ?? chrome;
if (typeof importScripts === "function") importScripts("workspace_links.js");

const host = "io.github.forasource.foradeck";
const captureAlarm = "workspaceCapture";
const snapshotBudget = 380 * 1024;
const faviconBudget = 120 * 1024;
const tabPermission = { permissions: ["tabs"] };
const encoder = new TextEncoder();
let capturePort;
let captureRevision = 0;

async function rasterFavicon(source) {
  if (!source.startsWith("data:image/svg+xml") || typeof Image === "undefined") return source;
  try {
    const image = new Image(32, 32);
    image.src = source;
    await image.decode();
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = 32;
    canvas.getContext("2d").drawImage(image, 0, 0, 32, 32);
    return canvas.toDataURL();
  } catch {
    return "";
  }
}

async function snapshotWindows() {
  const windows = [];
  const tabIcons = [];
  let bytes = 0;
  let count = 0;
  let truncated = false;
  const candidates = await api.windows.getAll({ populate: true, windowTypes: ["normal"] });
  // The byte or tab budget can run out before the window limit.
  candidates.sort((a, b) => Number(!!b.focused) - Number(!!a.focused));
  for (const window of candidates) {
    if (window.incognito || window.type !== "normal") continue;
    if (windows.length === 64) {
      truncated = true;
      break;
    }
    const tabs = (window.tabs ?? []).filter((tab) => !tab.incognito).sort((a, b) => a.index - b.index);
    const active = tabs.find((tab) => tab.active);
    const shareTitle = active && webAddress(active.url);
    const snapshot = {
      title: shareTitle ? (window.title ?? "").slice(0, 512) : "",
      active_title: shareTitle ? (active.title ?? "").slice(0, 512) : "",
      tabs: [], truncated: false,
    };
    if (Number.isSafeInteger(window.id) && window.id >= 0) snapshot.window_id = window.id;
    const headerLength = encoder.encode(JSON.stringify(snapshot)).byteLength + 1;
    if (bytes + headerLength > snapshotBudget) {
      truncated = true;
      break;
    }
    bytes += headerLength;
    for (const tab of tabs) {
      const url = webAddress(tab.url);
      if (!url) continue;
      const link = { title: (tab.title ?? "").slice(0, 256), url };
      const length = encoder.encode(JSON.stringify(link)).byteLength + 1;
      if (count === 256 || bytes + length > snapshotBudget) {
        snapshot.truncated = true;
        break;
      }
      ++count;
      bytes += length;
      snapshot.tabs.push(link);
      const icon = tab.favIconUrl;
      if (typeof icon === "string" && icon.length <= 32 * 1024 &&
          (icon.startsWith("data:image/") || (webAddress(icon) && new URL(icon).origin === new URL(url).origin))) {
        tabIcons.push([link, icon]);
      }
    }
    windows.push(snapshot);
  }
  // Keep optional images within a separate budget so they cannot displace tabs.
  const sources = [...new Set(tabIcons.map(([, icon]) => icon))];
  const rasterized = new Map(await Promise.all(sources.map(async (source) => [source, await rasterFavicon(source)])));
  const favicons = [];
  const iconIndexes = new Map();
  let iconBytes = 0;
  for (const [link, source] of tabIcons) {
    const icon = rasterized.get(source);
    if (!icon) continue;
    let index = iconIndexes.get(icon);
    if (index === undefined) {
      const length = encoder.encode(JSON.stringify(icon)).byteLength + 1;
      if (iconBytes + length > faviconBudget) continue;
      iconBytes += length;
      index = favicons.length;
      favicons.push(icon);
      iconIndexes.set(icon, index);
    }
    link.favicon = index;
  }
  return { windows, truncated, favicons };
}

function disconnectCapture(port) {
  if (!port) return;
  if (capturePort === port) capturePort = undefined;
  try {
    port.disconnect();
  } catch {
    // The native host may have already closed its end.
  }
}

async function syncCapture(allowRetry = true) {
  const revision = ++captureRevision;
  try {
    const { shareCaptureTabs } = await api.storage.local.get("shareCaptureTabs");
    const enabled = shareCaptureTabs && await api.permissions.contains(tabPermission);
    if (revision !== captureRevision) return;
    if (!enabled) {
      disconnectCapture(capturePort);
      await api.alarms.clear(captureAlarm);
      return;
    }
    if (!await api.alarms.get(captureAlarm)) await api.alarms.create(captureAlarm, { periodInMinutes: 1 });
    const browser = await browserFamily(api);
    if (revision !== captureRevision || !browser || capturePort) return;
    const port = api.runtime.connectNative(host);
    capturePort = port;
    const release = () => {
      if (capturePort !== port) return;
      capturePort = undefined;
      if (!allowRetry) return;
      // Retry once. A later alarm, user action or permission change supersedes this attempt.
      const current = captureRevision;
      setTimeout(() => {
        if (current === captureRevision && !capturePort) return syncCapture(false);
      }, 1000);
    };
    const send = (message) => {
      if (capturePort !== port) return;
      try {
        port.postMessage(message);
      } catch {
        release();
        disconnectCapture(port);
      }
    };
    port.onDisconnect.addListener(() => {
      void api.runtime.lastError;
      release();
    });
    port.onMessage.addListener(async (request) => {
      if (capturePort !== port || request?.op !== "capture" || !/^[0-9a-f]{16}$/.test(request.code)) return;
      const envelope = { version: 1, browser, code: request.code };
      let response = { op: "capture_error", ...envelope };
      try {
        const { shareCaptureTabs } = await api.storage.local.get("shareCaptureTabs");
        if (capturePort !== port || !shareCaptureTabs || !await api.permissions.contains(tabPermission)) return;
        const snapshot = await snapshotWindows();
        const current = await api.storage.local.get("shareCaptureTabs");
        if (current.shareCaptureTabs && await api.permissions.contains(tabPermission)) {
          response = { op: "capture_snapshot", ...envelope, ...snapshot };
        }
      } catch {
        // Keep the error response free of tab data and API exception details.
      } finally {
        send(response);
      }
    });
    send({ op: "subscribe_capture", version: 1, browser });
  } catch {
    // A later alarm or a toolbar click can reconnect the native host after setup.
  }
}

api.runtime.onStartup.addListener(syncCapture);
api.runtime.onInstalled.addListener(async ({ reason }) => {
  if (reason === "install") {
    try {
      const { shareCaptureTabs } = await api.storage.local.get("shareCaptureTabs");
      // Older Firefox versions need the user to opt in through the extension page.
      const browserConsent = !api.runtime.getBrowserInfo || (await api.permissions.getAll()).data_collection;
      if (browserConsent && shareCaptureTabs === undefined) await api.storage.local.set({ shareCaptureTabs: true });
    } catch {
      // The user can retry from the toolbar if browser storage is unavailable.
    }
  }
  await syncCapture();
});
api.permissions.onRemoved.addListener((removed) => {
  if (removed?.permissions?.includes("tabs")) disconnectCapture(capturePort);
  return syncCapture();
});
api.storage.onChanged.addListener((changes, area) => {
  if (area !== "local" || !changes.shareCaptureTabs) return;
  if (!changes.shareCaptureTabs.newValue) disconnectCapture(capturePort);
  return syncCapture();
});
api.alarms.onAlarm.addListener((alarm) => {
  if (alarm.name === captureAlarm) syncCapture();
});

api.action.onClicked.addListener(async (tab) => {
  await Promise.all([syncCapture(), api.tabs.create({ windowId: tab.windowId, url: api.runtime.getURL("import.html") })]);
});
