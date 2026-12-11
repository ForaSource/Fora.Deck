const violet = "#9b59d0";
const palette = {
    background: "#15111d",
    surface: "#231a2e",
    text: "#f3ecfa",
    accent: "#bc94eb",
    accentText: "#251535",
    selectionMarker: "#532a76",
    favorite: "#f0c48b"
};

foradeck.ui.themes.publish({
    palette,
    icons: {color: "#b3a0c3", selectedColor: palette.accentText},
    branding: {mark: "fora-deck", color: violet, wordmarkDotColor: violet},
    surfaces: {
        main: {},
        popups: {palette: Object.assign({}, palette, {background: "#1c1526", surface: "#2d223a"})},
        menus: {palette: Object.assign({}, palette, {surface: "#30243e"})},
        tooltips: {palette: Object.assign({}, palette, {surface: "#3b2b4a"})}
    }
});
