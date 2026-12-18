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
        if (!light) return x
        const col = _turn(x, true)
        const p = v => ("0" + Math.round(v * 255).toString(16)).slice(-2)
        return "#" + p(col.r) + p(col.g) + p(col.b)
    }
}
