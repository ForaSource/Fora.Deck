const api = globalThis.browser ?? chrome;
const form = document.querySelector("#import-form");
const status = document.querySelector("#status");
const code = document.querySelector("#code");
const filter = document.querySelector("#filter");
const buttons = [...form.querySelectorAll("button")];
const message = (id) => api.i18n.getMessage(id);
const encoder = new TextEncoder();
const shareCapture = document.querySelector("#share-capture-tabs");
const captureStatus = document.querySelector("#capture-status");
const tabPermission = { permissions: ["tabs"] };
const bookmarkButton = form.querySelector('button[value="bookmarks"]');
let bookmarkPermission;
let importing = false;

document.documentElement.lang = api.i18n.getUILanguage();
for (const element of document.querySelectorAll("[data-message]")) {
  element.textContent = message(element.dataset.message);
}

async function loadCaptureSetting() {
  try {
    const { shareCaptureTabs } = await api.storage.local.get("shareCaptureTabs");
    shareCapture.checked = Boolean(shareCaptureTabs && await api.permissions.contains(tabPermission));
  } catch {
    shareCapture.checked = false;
  }
}

shareCapture.disabled = true;
loadCaptureSetting().finally(() => { shareCapture.disabled = false; });
function updateImportButtons() {
  for (const button of buttons) button.disabled = importing || (button === bookmarkButton && !bookmarkPermission);
}

async function prepareBookmarkPermission() {
  try {
    const permissions = await api.permissions.getAll();
    bookmarkPermission = { permissions: ["bookmarks"] };
    if (permissions.data_collection) bookmarkPermission.data_collection = ["bookmarksInfo"];
  } catch {
    status.textContent = message("connectionFailed");
  }
  updateImportButtons();
}

updateImportButtons();
void prepareBookmarkPermission();
shareCapture.addEventListener("change", async () => {
  shareCapture.disabled = true;
  captureStatus.hidden = true;
  try {
    await api.storage.local.set({ shareCaptureTabs: shareCapture.checked });
  } catch {
    await loadCaptureSetting();
    captureStatus.textContent = message("captureSettingFailed");
    captureStatus.hidden = false;
  } finally {
    shareCapture.disabled = false;
  }
});

async function* bookmarkLinks() {
  const nodes = (await api.bookmarks.getTree()).reverse();
  while (nodes.length) {
    const node = nodes.pop();
    if (node.url) yield node;
    for (let index = (node.children?.length ?? 0) - 1; index >= 0; --index) {
      nodes.push(node.children[index]);
    }
  }
}

async function* openTabs(currentWindow) {
  const tabs = await api.tabs.query(currentWindow ? { windowType: "normal", currentWindow: true }
                                                 : { windowType: "normal" });
  tabs.sort((left, right) => left.windowId - right.windowId || left.index - right.index);
  for (const tab of tabs) {
    if (!tab.incognito) yield tab;
  }
}

form.addEventListener("submit", async (event) => {
  event.preventDefault();
  const source = event.submitter?.value ?? "window_tabs";
  const bookmarks = source === "bookmarks";
  if (importing || (bookmarks && !bookmarkPermission)) return;
  const requestCode = code.value.trim().toLowerCase();
  if (!/^[0-9a-f]{16}$/.test(requestCode)) return;
  const query = filter.value.trim().toLowerCase();
  importing = true;
  updateImportButtons();
  status.textContent = message("reading");
  try {
    if (api.extension?.inIncognitoContext) {
      status.textContent = message("unsupported");
      return;
    }
    // Request optional bookmark access within the submit gesture.
    if (bookmarks && !await api.permissions.request(bookmarkPermission)) {
      status.textContent = message("permissionDenied");
      return;
    }
    const browser = await browserFamily(api);
    if (!browser) {
      status.textContent = message("unsupported");
      return;
    }
    const links = [];
    let bytes = 0;
    let truncated = false;
    for await (const entry of bookmarks ? bookmarkLinks() : openTabs(source === "window_tabs")) {
      const url = webAddress(entry.url);
      const title = (entry.title ?? "").slice(0, 256);
      if (!url || (bookmarks && query && !`${title} ${url}`.toLowerCase().includes(query))) continue;
      const link = { url, title };
      bytes += encoder.encode(JSON.stringify(link)).byteLength + 1;
      if (links.length === 256 || bytes > 450 * 1024) {
        truncated = true;
        break;
      }
      links.push(link);
    }
    if (!links.length) {
      status.textContent = message("empty");
      return;
    }
    const reply = await api.runtime.sendNativeMessage("io.github.forasource.foradeck",
      { version: 1, code: requestCode, browser, source, links, truncated });
    const replies = { ok: "sent", empty: "empty", no_request: "requestMissing", profile: "wrongBrowser" };
    status.textContent = message(replies[reply?.status] ?? "connectionFailed");
  } catch {
    status.textContent = message("connectionFailed");
  } finally {
    importing = false;
    updateImportButtons();
  }
});
