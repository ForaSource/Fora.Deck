// Older API v1 engines may lack Unicode property escapes. Strip format and line
// controls from the label, keeping the original workspace name intact.
function workspaceLabel(name) {
    const controls = /[\u0000-\u001f\u007f-\u009f\u00ad\u0600-\u0605\u061c\u06dd\u070f\u0890\u0891\u08e2\u180e\u200b-\u200f\u2028-\u202e\u2060-\u2064\u2066-\u206f\ufeff\ufff9-\ufffb]/g;
    const supplementary = /\ud804[\udcbd\udccd]|\ud80d[\udc30-\udc3f]|\ud82f[\udca0-\udca3]|\ud834[\udd73-\udd7a]|\udb40[\udc01\udc20-\udc7f]/g;
    const label = name.replace(controls, "").replace(supplementary, "");
    return label.trim() ? label : "Workspace";
}

function showWorkspaces() {
    foradeck.workspaces.list({limit: 20}).then(page => showPanel(page.items.map(item => workspaceLabel(item.name))),
        () => showPanel(["Allow reading workspace data, then refresh."]))
        .catch(() => showPanel(["Could not display the workspace list. Try refreshing."]));
}

function showPanel(names) {
    return foradeck.ui.panels.publish({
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
