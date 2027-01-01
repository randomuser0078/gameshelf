pragma Singleton
import QtQuick

// Appearance (2026-12-16): Dark Mode = the black and red look Game Shelf always had (every colour as written);
// Light Mode = the blacks become white and the reds become blue. One rule turns every interface colour into its light
// twin, so the files keep their dark colours as written and nothing needs a second palette:
//   c(x)  an interface colour: its lightness turned over (black <-> white, dark grey <-> light grey), a red or pink
//         turned blue; a see-through colour keeps its alpha (a white tint on black becomes a black tint on white)
//   a(x)  an accent on a drawn object (the glow of the line a case stands on, the PLAY band): only red -> blue
// Drawn objects (the cases, the cartridges, gloss and shadows) use neither: they look the same in both modes.
// The runtime's pause menu applies the same rule (overlay.c th_light), from SWR_APPEARANCE that the shelf sets.
QtObject {
    readonly property bool light: backend.options.appearance === "light"
    readonly property real blueHue: 214 / 360

    property var _cache: ({})

    // ---- the looks (2026-12-31): the panels wear the look of the home screen, as the pause menu does (overlay_looks.h). Set by Main.qml;
    // skin "" = Classic, where everything below hands back what it was given
    property string skin: ""
    property color accent: "#dc1f26"     // the chosen game's colour
    property color deep: "#17181c"       // and its deep one
    property string shot: ""             // its picture
    readonly property string family: skin === "layers" ? "Barlow Condensed" : skin === "dial" ? "Lexend" : skin === "clean" || skin === "glass" ? "Geist" : skin === "cinema" ? "Lexend" : "Noto Sans"
    readonly property bool plain: skin === "clean" || skin === "cinema" || skin === "glass"   // no colour of the game: what is chosen is the ink
    readonly property color paper: skin === "clean" ? (light ? "#f7f7f8" : "#111113") : skin === "cinema" ? (light ? "#fafafb" : "#0a0a0c") : skin === "glass" ? (light ? "#f4f5f8" : "#15161c") : light ? "#f1f2f4" : _mix(deep, "#07080a", 0.8)
    readonly property color ink: light ? "#121214" : "#f5f5f6"
    // the colour of what is chosen: the game's; a plain look has none, there it is the ink
    readonly property color main: {
        if (plain) return ink
        const l = accent.hslLightness, m = light ? Math.min(l, 0.5) : Math.max(l, 0.38)
        return Qt.hsla(Math.max(0, accent.hslHue), accent.hslSaturation, m, 1)
    }
    readonly property color written: skin === "" ? c("white") : over(main)   // written on it
    readonly property string _key: skin + main + deep + light
    // what is written on a colour: white, or black where white would have a contrast under 3 (as the pause menu's lk_over())
    function over(x) {
        const c = Qt.color(x), v = (n) => n <= 0.04045 ? n / 12.92 : Math.pow((n + 0.055) / 1.055, 2.4)
        return 0.2126 * v(c.r) + 0.7152 * v(c.g) + 0.0722 * v(c.b) > 0.30 ? "#101114" : "#ffffff"
    }
    function px(n) { return skin === "layers" ? Math.round(n * 1.17) : n }          // (Barlow Condensed is narrow and small)
    function wt(w) { return skin === "clean" || skin === "glass" ? Math.min(w, Font.Medium) : skin === "dial" || skin === "cinema" ? Math.min(w, Font.DemiBold) : skin === "layers" ? Math.max(w, Font.Medium) : w }   // the weights that are in the binary
    function _mix(a, b, t) { const p = Qt.color(a), q = Qt.color(b); return Qt.rgba(p.r + (q.r - p.r) * t, p.g + (q.g - p.g) * t, p.b + (q.b - p.b) * t, 1) }
    function _worn(x) {
        const col = _parse(x), h = col.hslHue, s = col.hslSaturation, l = col.hslLightness
        if (h >= 0 && s >= 0.2 && (h <= 22 / 360 || h >= 330 / 360)) {   // red: the look's own colour
            const m = l < 0.25 ? _mix(paper, main, !plain ? 0.17 : light ? 0.07 : 0.11)
                    : l > 0.6 ? (light ? _mix(main, "#000000", 0.15) : _mix(main, "#ffffff", plain ? 0 : 0.35))   // written, on the ground
                    : l > 0.53 ? _mix(main, light ? "#000000" : "#ffffff", 0.12) : l < 0.42 ? _mix(main, light ? "#ffffff" : "#000000", 0.18) : main
            return Qt.rgba(m.r, m.g, m.b, col.a)
        }
        let t = light ? _turn(x, true) : col
        if (light && t.hslSaturation < 0.2 && t.hslLightness > 0.84) t = Qt.hsla(Math.max(0, t.hslHue), t.hslSaturation, 1 - (1 - t.hslLightness) * 0.55, t.a)   // paler cards than Classic's
        if (plain || t.hslSaturation >= 0.2 || deep.hslHue < 0) return t
        const far = Math.abs(t.hslLightness - 0.5) * 2   // the greys take a little of the game's colour, black and white none
        return Qt.hsla(deep.hslHue, t.hslLightness < 0.03 || t.hslLightness > 0.985 ? 0 : 0.16 * far, t.hslLightness, col.a)
    }
    // what is wrong stays red (blue in Light Mode, as before), whatever the look's colour is
    function warn(x) { return light ? _turn(x, true) : x }

    function _parse(x) {
        if (typeof x !== "string") return x === undefined || x === null ? Qt.rgba(0, 0, 0, 0) : x   // a color already
        return Qt.color(x)
    }
    function _turn(x, invert) {
        const col = _parse(x)
        let h = col.hslHue, s = col.hslSaturation, l = col.hslLightness
        if (h >= 0 && s >= 0.2 && (h <= 22 / 360 || h >= 330 / 360)) h = blueHue   // red and pink -> blue
        if (invert) l = 1 - l
        return Qt.hsla(h < 0 ? 0 : h, s, l, col.a)
    }
    function c(x) {
        if (skin !== "") {
            if (typeof x !== "string") return _worn(x)
            const w = _key + x
            if (_cache[w] === undefined) _cache[w] = _worn(x)
            return _cache[w]
        }
        if (!light) return x
        const k = "c" + x
        if (typeof x === "string" && _cache[k] !== undefined) return _cache[k]
        const r = _turn(x, true)
        if (typeof x === "string") _cache[k] = r
        return r
    }
    function a(x) {
        if (!light) return x
        return _turn(x, false)
    }
    // for rich text (<font color="...">): the colour as #rrggbb
    function hex(x) {
        if (!light && skin === "") return x
        const col = Qt.color(c(x))
        const p = v => ("0" + Math.round(v * 255).toString(16)).slice(-2)
        return "#" + p(col.r) + p(col.g) + p(col.b)
    }
}
