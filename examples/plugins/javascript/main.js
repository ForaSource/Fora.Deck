function showWorkspaces() {
    foradeck.workspaces.list({limit: 20}).then(page => showPanel(page.items.map(item => item.name)),
        () => showPanel(["Allow reading workspace data, then refresh."]));
}

function showPanel(names) {
    foradeck.ui.panels.publish({
        title: "Workspaces",
        elements: names.map(text => ({type: "label", text})).concat([
            {type: "button", id: "refresh", text: "Refresh"}
        ])
    });
}

foradeck.workspaces.onChanged(showWorkspaces);
foradeck.ui.panels.onInteraction(event => {
    if (event.id === "refresh")
        showWorkspaces();
});
showWorkspaces();
