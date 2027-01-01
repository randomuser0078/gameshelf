import QtQuick

import GameShelfTheme
// A small drawn controller (Controls' kinds): a gamepad for pro / xbox / playstation / gamepad, one tall Joy-Con for
// joycon-left / joycon-right, two side by side for joycon-pair. Joy-Cons keep their colours (blue left, red right), the
// rest are drawn in `ink`. empty: a dashed outline, nobody there.
Canvas {
    id: g
    property string kind: "gamepad"
    property bool empty: false
    property color ink: Theme.c("#ececee")
    width: 40; height: 28
    onKindChanged: requestPaint()
    onEmptyChanged: requestPaint()
    onInkChanged: requestPaint()

    function rr(ctx, x, y, w, h, r) {
        ctx.beginPath()
        ctx.moveTo(x + r, y)
        ctx.arcTo(x + w, y, x + w, y + h, r)
        ctx.arcTo(x + w, y + h, x, y + h, r)
        ctx.arcTo(x, y + h, x, y, r)
        ctx.arcTo(x, y, x + w, y, r)
        ctx.closePath()
    }
    function pad(ctx, w, h) {
        // body with two grips
        ctx.beginPath()
        ctx.moveTo(w * 0.22, h * 0.12)
        ctx.lineTo(w * 0.78, h * 0.12)
        ctx.bezierCurveTo(w * 0.95, h * 0.12, w * 1.0, h * 0.55, w * 0.97, h * 0.8)
        ctx.bezierCurveTo(w * 0.94, h * 1.0, w * 0.8, h * 1.0, w * 0.72, h * 0.78)
        ctx.lineTo(w * 0.66, h * 0.64)
        ctx.lineTo(w * 0.34, h * 0.64)
        ctx.lineTo(w * 0.28, h * 0.78)
        ctx.bezierCurveTo(w * 0.2, h * 1.0, w * 0.06, h * 1.0, w * 0.03, h * 0.8)
        ctx.bezierCurveTo(w * 0.0, h * 0.55, w * 0.05, h * 0.12, w * 0.22, h * 0.12)
        ctx.closePath()
    }
    function joycon(ctx, x, w, h, fill) {
        rr(ctx, x, h * 0.04, w, h * 0.92, w * 0.48)
        if (g.empty) { ctx.stroke(); return }
        ctx.fillStyle = fill
        ctx.fill()
        ctx.fillStyle = Theme.c("#16161a")   // the stick
        ctx.beginPath()
        ctx.arc(x + w / 2, h * 0.34, w * 0.22, 0, Math.PI * 2)
        ctx.fill()
    }
    onPaint: {
        const ctx = getContext("2d")
        ctx.reset()
        const w = width, h = height
        ctx.lineWidth = 1.5
        ctx.strokeStyle = g.empty ? Theme.c("#55555c") : g.ink
        if (g.empty)
            ctx.setLineDash([3, 3])
        const two = kind.startsWith("joycon2-")   // the Switch 2's: a dark body, its colour on the rail (its straight side)
        const blue = two ? "#3c3c44" : "#1fb4ea", red = two ? "#3c3c44" : "#ff4b55"
        const rail = (x, col) => { if (!two || g.empty) return; ctx.fillStyle = col; ctx.fillRect(x, h * 0.16, 2, h * 0.68) }
        if (kind.endsWith("-left") || kind.endsWith("-right")) {
            const jw = h * 0.42, left = kind.endsWith("-left")
            joycon(ctx, (w - jw) / 2, jw, h, left ? blue : red)
            rail(left ? (w + jw) / 2 - 2 : (w - jw) / 2, left ? "#1fb4ea" : "#ff4b55")
        } else if (kind === "joycon-pair" || kind === "joycon2-pair") {
            const jw = h * 0.42
            joycon(ctx, w / 2 - jw - 1.5, jw, h, blue)
            joycon(ctx, w / 2 + 1.5, jw, h, red)
            rail(w / 2 - 3.5, "#1fb4ea"); rail(w / 2 + 1.5, "#ff4b55")
        } else {
            pad(ctx, w, h)
            if (g.empty) { ctx.stroke(); return }
            ctx.fillStyle = g.ink
            ctx.fill()
            ctx.fillStyle = Theme.c("#16161a")   // sticks and buttons cut out
            ctx.beginPath(); ctx.arc(w * 0.27, h * 0.36, h * 0.09, 0, Math.PI * 2); ctx.fill()
            ctx.beginPath(); ctx.arc(w * 0.73, h * 0.36, h * 0.07, 0, Math.PI * 2); ctx.fill()
            ctx.beginPath(); ctx.arc(w * 0.58, h * 0.48, h * 0.07, 0, Math.PI * 2); ctx.fill()
        }
    }
}
