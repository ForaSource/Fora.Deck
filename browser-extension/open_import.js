const api = globalThis.browser ?? chrome;

api.action.onClicked.addListener(async (tab) => {
  await api.tabs.create({ windowId: tab.windowId, url: api.runtime.getURL("import.html") });
});
