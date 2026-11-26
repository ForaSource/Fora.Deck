const api = globalThis.browser ?? chrome;

api.action.onClicked.addListener(async () => {
  await api.tabs.create({ url: api.runtime.getURL("import.html") });
});
