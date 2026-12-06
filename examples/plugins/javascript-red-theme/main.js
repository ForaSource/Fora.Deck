const palette = {
    background: "#ff0000",
    surface: "#ff4949",
    text: "#000000",
    accent: "#ffffff",
    accentText: "#000000"
};

foradeck.ui.themes.publish({
    palette,
    surfaces: {
        main: {},
        popups: {palette: Object.assign({}, palette, {background: "#ff3434", surface: "#ff5050"})},
        menus: {palette: Object.assign({}, palette, {surface: "#ff5858"})},
        tooltips: {palette: Object.assign({}, palette, {surface: "#ff2727"})}
    }
});
