const palette = {
    background: "#101b22",
    surface: "#182b32",
    text: "#dbe9e8",
    accent: "#73dfc6",
    accentText: "#10302a",
    selectionMarker: "#15483f",
    favorite: "#f3cb86"
};

foradeck.ui.themes.publish({
    palette,
    icons: {color: "#829797", selectedColor: "#782d1d"},
    branding: {mark: "fora-deck", color: "#ff966f", wordmarkDotColor: "#ff966f"},
    surfaces: {
        main: {},
        popups: {palette: Object.assign({}, palette, {background: "#15252d", surface: "#203740"})},
        menus: {palette: Object.assign({}, palette, {surface: "#20343d"})},
        tooltips: {palette: Object.assign({}, palette, {surface: "#293e47"})}
    }
});
