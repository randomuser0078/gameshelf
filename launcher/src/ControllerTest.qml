import QtQuick
import GameShelfTheme
import "ControllerShapes.js" as Shapes

// The live controller test's drawing (b24, 2026-12-11): the controller as its kind (Controls' kinds: pro, xbox, playstation,
// joycon-pair, joycon-left, joycon-right, the Switch 2's joycon2-pair, joycon2-left, joycon2-right, gamepad = a generic one), as a line drawing seen from the front, every press
// filled red where that button sits, the sticks moving in their wells, the triggers (tabs above the bumpers) filling.
// The outlines are our own tracings of line drawings we picked (ControllerShapes.js); no logos. `d` is
// Controls::live(): buttons by the Switch's positions (A right, B bottom, X top, Y left), Up / Down / Left / Right,
// L R ZL ZR + - LS RS Home Capture Touchpad, the axes (sticks -32768..32767, SDL's y down; triggers 0..32767).
// Drawn in a 600 x 400 box (the controller in its lower 352, the triggers above), scaled to fit.
Canvas {
    id: c
    property string kind: "gamepad"
    property var d: ({})
    // compact: a small picture (the home screen's controller bar): no trigger tabs, no text, lines kept readable at the size
    property bool compact: false
    width: 600; height: 400
    antialiasing: true
    onDChanged: requestPaint()
    onKindChanged: requestPaint()

    readonly property color line: Theme.c("#b4b4bc")
    readonly property color body: Theme.c("#1c1c20")
    readonly property color lit: Theme.c("#ff2a37")
    property real lw: 2.2   // in the drawing's units (onPaint sets it)

    // pressed: any of the names ("a|b") is down
    function on(names) {
        const b = d.buttons || []
        return names.split("|").some(n => b.indexOf(n) >= 0)
    }

    // ---- drawing pieces (g: the context; every piece is a line drawing, a pressed one filled red) ----
    // a traced shape: a closed smooth curve through its points (Catmull-Rom, as cubic Béziers)
    function poly(g, a) {
        const n = a.length / 2
        const P = i => { i = (i + n) % n; return [a[2 * i], a[2 * i + 1]] }
        g.beginPath()
        g.moveTo(a[0], a[1])
        for (let i = 0; i < n; i++) {
            const p0 = P(i - 1), p1 = P(i), p2 = P(i + 1), p3 = P(i + 2)
            g.bezierCurveTo(p1[0] + (p2[0] - p0[0]) / 6, p1[1] + (p2[1] - p0[1]) / 6,
                            p2[0] - (p3[0] - p1[0]) / 6, p2[1] - (p3[1] - p1[1]) / 6, p2[0], p2[1])
        }
        g.closePath()
    }
    function ink(g, pressed, fill) {   // stroke the current path; fill it red when pressed (or with `fill`)
        if (pressed || fill) { g.fillStyle = pressed ? lit : fill; g.fill() }
        g.lineWidth = lw; g.strokeStyle = pressed ? lit : line; g.stroke()
    }
    function shape(g, a, pressed, fill) { poly(g, a); ink(g, pressed, fill) }
    function circle(g, x, y, r) { g.beginPath(); g.arc(x, y, r, 0, Math.PI * 2) }
    function ring(g, x, y, r, pressed) { circle(g, x, y, r); ink(g, pressed) }
    function rr(g, x, y, w, h, r) {
        g.beginPath()
        g.moveTo(x + r, y)
        g.arcTo(x + w, y, x + w, y + h, r)
        g.arcTo(x + w, y + h, x, y + h, r)
        g.arcTo(x, y + h, x, y, r)
        g.arcTo(x, y, x + w, y, r)
        g.closePath()
    }
    function text(g, t, x, y, size, pressed) {
        if (compact) return
        g.fillStyle = pressed ? Theme.c("#ffffff") : line
        g.font = "bold " + size + "px 'Noto Sans'"
        g.textAlign = "center"; g.textBaseline = "middle"
        g.fillText(t, x, y + 1)
    }
    function tri(g, x, y, dx, dy, s, pressed) {   // a small arrow pointing (dx, dy)
        g.beginPath()
        g.moveTo(x + dx * s, y + dy * s)
        g.lineTo(x - dx * s * 0.7 + dy * s * 0.9, y - dy * s * 0.7 + dx * s * 0.9)
        g.lineTo(x - dx * s * 0.7 - dy * s * 0.9, y - dy * s * 0.7 - dx * s * 0.9)
        g.closePath()
        g.fillStyle = pressed ? Theme.c("#ffffff") : line; g.fill()
    }
    // a stick: its fixed rings, then the cap pushed by the axes (red while clicked). rings: radii of the fixed rings
    function stick(g, x, y, rings, cap, inner, ax, ay, click, travel) {
        for (const r of rings) ring(g, x, y, r, false)
        const k = travel / 32767, cx = x + ax * k, cy = y + ay * k
        circle(g, cx, cy, cap); ink(g, click, body)
        if (inner) { circle(g, cx, cy, inner); g.lineWidth = lw; g.strokeStyle = click ? Theme.c("#ffffff") : line; g.stroke() }
    }
    function trigger(g, x, y, w, h, value, name) {   // a tab that fills from the bottom as the trigger is pulled
        if (compact) return
        const t = Math.max(0, Math.min(1, value / 32767))
        rr(g, x, y, w, h, 9); g.fillStyle = body; g.fill()
        if (t > 0) {
            g.save(); rr(g, x, y, w, h, 9); g.clip()
            g.fillStyle = on(name) ? lit : Theme.c("#6c6c75")
            g.fillRect(x, y + h * (1 - t), w, h * t); g.restore()
        }
        rr(g, x, y, w, h, 9); g.lineWidth = lw; g.strokeStyle = on(name) ? lit : line; g.stroke()
        text(g, name, x + w / 2, y + h / 2, 13, t > 0.5)
    }
    function triggers(g, lx, rx) { trigger(g, lx - 40, -46, 80, 36, d.lt || 0, "ZL"); trigger(g, rx - 40, -46, 80, 36, d.rt || 0, "ZR") }
    function plusMinus(g, x, y, r, plus, name) {
        ring(g, x, y, r, on(name))
        if (r > 12) ring(g, x, y, r * 0.78, false)
        g.lineWidth = 2.4; g.strokeStyle = on(name) ? Theme.c("#ffffff") : line
        g.beginPath(); g.moveTo(x - r * 0.45, y); g.lineTo(x + r * 0.45, y)
        if (plus) { g.moveTo(x, y - r * 0.45); g.lineTo(x, y + r * 0.45) }
        g.stroke()
    }

    // ---- each kind (positions measured from the line drawings, in the 600 x 400 box) ----
    function drawPro(g) {
        const S = Shapes.shapes.pro
        triggers(g, 154, 446)
        shape(g, S.outline[0], false, body)
        for (const s of S.seams) shape(g, s, false)
        shape(g, S.L, on("L")); shape(g, S.R, on("R"))
        stick(g, 138, 122, [45.7, 33], 24.5, 0, d.lx || 0, d.ly || 0, on("LS"), 11)
        stick(g, 369.3, 200, [45.7, 33], 24.5, 0, d.rx || 0, d.ry || 0, on("RS"), 11)
        // the d-pad: a cross, each arm its own
        const x = 205.9, y = 201.7, a = 14, L = 41.5
        g.beginPath()
        g.moveTo(x - a, y - L); g.lineTo(x + a, y - L); g.lineTo(x + a, y - a); g.lineTo(x + L, y - a); g.lineTo(x + L, y + a)
        g.lineTo(x + a, y + a); g.lineTo(x + a, y + L); g.lineTo(x - a, y + L); g.lineTo(x - a, y + a); g.lineTo(x - L, y + a)
        g.lineTo(x - L, y - a); g.lineTo(x - a, y - a); g.closePath()
        ink(g, false)
        for (const v of [["Up", 0, -1], ["Right", 1, 0], ["Down", 0, 1], ["Left", -1, 0]]) {
            const cx = x + v[1] * (a + (L - a) / 2), cy = y + v[2] * (a + (L - a) / 2)
            if (on(v[0])) { g.fillStyle = lit; g.fillRect(cx - (v[1] ? (L - a) / 2 : a) + 1, cy - (v[2] ? (L - a) / 2 : a) + 1, (v[1] ? L - a : 2 * a) - 2, (v[2] ? L - a : 2 * a) - 2) }
            tri(g, cx, cy, v[1], v[2], 4.5, on(v[0]))
        }
        plusMinus(g, 224.4, 83, 15.2, false, "-")
        plusMinus(g, 364.2, 83, 15.2, true, "+")
        rr(g, 240, 113.5, 27, 27, 6); ink(g, on("Capture"))
        rr(g, 243.5, 117, 20, 20, 4); ink(g, false)
        ring(g, 253.6, 127, 6.4, false)
        ring(g, 335.5, 127, 14.5, on("Home")); ring(g, 335.5, 127, 11.5, false)
        g.beginPath(); g.moveTo(335.5, 121); g.lineTo(341, 126.5); g.lineTo(339, 126.5); g.lineTo(339, 132); g.lineTo(332, 132); g.lineTo(332, 126.5); g.lineTo(330, 126.5); g.closePath()
        g.lineWidth = 1.6; g.strokeStyle = on("Home") ? Theme.c("#ffffff") : line; g.stroke()
        for (const f of [["X", 444.2, 87], ["Y", 399.5, 124.4], ["A", 488.9, 124.4], ["B", 444.2, 164.7]]) {
            ring(g, f[1], f[2], 19.8, on(f[0])); text(g, f[0], f[1], f[2], 19, on(f[0]))
        }
    }
    // Xbox and the generic pad: the same family of shape; the d-pad a disc cut in a 3 x 3 grid
    function drawXboxLike(g, S, p) {
        triggers(g, p.bl, p.br)
        shape(g, S.outline[0], false, body)
        for (const s of S.seams) shape(g, s, false)
        shape(g, S.L, on("L")); shape(g, S.R, on("R"))
        stick(g, p.ls[0], p.ls[1], [p.well], p.cap, p.inner, d.lx || 0, d.ly || 0, on("LS"), p.travel)
        stick(g, p.rs[0], p.rs[1], [p.well], p.cap, p.inner, d.rx || 0, d.ry || 0, on("RS"), p.travel)
        // the d-pad: a disc cut by a 3 x 3 grid; the middle row and column's outer cells are the directions
        const x = p.dp[0], y = p.dp[1], R = p.dr, h = p.cell / 2
        g.save(); circle(g, x, y, R); g.clip()
        g.fillStyle = lit
        if (on("Up")) g.fillRect(x - h, y - R, 2 * h, R - h)
        if (on("Down")) g.fillRect(x - h, y + h, 2 * h, R - h)
        if (on("Left")) g.fillRect(x - R, y - h, R - h, 2 * h)
        if (on("Right")) g.fillRect(x + h, y - h, R - h, 2 * h)
        g.beginPath()
        for (const o of [-h, h]) { g.moveTo(x + o, y - R); g.lineTo(x + o, y + R); g.moveTo(x - R, y + o); g.lineTo(x + R, y + o) }
        g.lineWidth = lw; g.strokeStyle = line; g.stroke()
        g.restore()
        ring(g, x, y, R, false)
        ring(g, p.home[0], p.home[1], p.home[2], on("Home"))
        ring(g, p.view[0], p.view[1], p.view[2], on("-"))
        ring(g, p.menu[0], p.menu[1], p.menu[2], on("+"))
        rr(g, p.share[0] - p.share[2] / 2, p.share[1] - p.share[3] / 2, p.share[2], p.share[3], p.share[3] / 2); ink(g, on("Capture"))
        for (const f of p.face) {
            ring(g, f[1], f[2], p.fr, on(f[0]))
            if (f[3]) text(g, f[3], f[1], f[2], 15, on(f[0]))
        }
    }
    function drawXbox(g) {
        drawXboxLike(g, Shapes.shapes.xbox, {
            bl: 164, br: 436, ls: [151.8, 110], rs: [376, 195.3], well: 35.2, cap: 26, inner: 0, travel: 8,
            dp: [224, 204], dr: 44, cell: 25, home: [300, 52.9, 17.6], view: [258.1, 108.6, 9.7], menu: [341.3, 108.6, 9.4],
            share: [300.6, 140, 27.5, 13.2], fr: 17,
            face: [["X", 446, 73.9, "Y"], ["Y", 408, 109.7, "X"], ["A", 484.5, 109.7, "B"], ["B", 446, 146.6, "A"]] })
    }
    function drawGeneric(g) {
        drawXboxLike(g, Shapes.shapes.gamepad, {
            bl: 160, br: 440, ls: [157.7, 111.8], rs: [374, 197.2], well: 30.5, cap: 21, inner: 0, travel: 8,
            dp: [226, 204.3], dr: 45, cell: 26, home: [300, 56.2, 18.5], view: [260.1, 111.8, 10.5], menu: [341.3, 111.8, 11.4],
            share: [300, 141.6, 25.6, 14.2], fr: 18,
            face: [["X", 443.8, 76.2, ""], ["Y", 405.3, 113.2, ""], ["A", 480.8, 116, ""], ["B", 443.8, 150.2, ""]] })
    }
    function drawPlayStation(g) {
        const S = Shapes.shapes.playstation
        triggers(g, 119.5, 480.5)
        shape(g, S.outline[0], false, body)
        for (const s of S.seams) shape(g, s, false)
        shape(g, S.L, on("L")); shape(g, S.R, on("R"))
        shape(g, S.Touchpad, on("Touchpad"))
        for (const v of [["Up", 119.5, 89.4, 0, -1], ["Down", 119.5, 145.3, 0, 1], ["Left", 91.8, 117.1, -1, 0], ["Right", 147.1, 117.1, 1, 0]]) {
            shape(g, S[v[0]], on(v[0]))
            tri(g, v[1] + v[3] * 4, v[2] + v[4] * 4, v[3], v[4], 4.5, on(v[0]))
        }
        rr(g, 157.3, 42, 14.7, 24.8, 7.3); ink(g, on("-"))
        rr(g, 429.3, 42, 13.5, 24.8, 6.7); ink(g, on("+"))
        // the face buttons: north triangle, east circle, south cross, west square
        const fc = on("X"), fe = on("A"), fs = on("B"), fw = on("Y")
        ring(g, 481.1, 74.7, 18, fc); ring(g, 522.9, 117.6, 18, fe); ring(g, 481.1, 160.5, 18, fs); ring(g, 438.2, 117.6, 18, fw)
        g.lineWidth = 2; g.strokeStyle = fc ? Theme.c("#fff") : line
        g.beginPath(); g.moveTo(481.1, 66.5); g.lineTo(489.5, 80.5); g.lineTo(472.7, 80.5); g.closePath(); g.stroke()
        g.strokeStyle = fe ? Theme.c("#fff") : line; circle(g, 522.9, 117.6, 8.5); g.stroke()
        g.strokeStyle = fs ? Theme.c("#fff") : line
        g.beginPath(); g.moveTo(474.5, 153.9); g.lineTo(487.7, 167.1); g.moveTo(487.7, 153.9); g.lineTo(474.5, 167.1); g.stroke()
        g.strokeStyle = fw ? Theme.c("#fff") : line; g.beginPath(); g.rect(431.5, 110.9, 13.4, 13.4); g.stroke()
        stick(g, 207.5, 197.5, [42.9, 36.6], 27, 20, d.lx || 0, d.ly || 0, on("LS"), 8)
        stick(g, 392.5, 197.5, [42.9, 36.6], 27, 20, d.rx || 0, d.ry || 0, on("RS"), 8)
        g.fillStyle = line   // the speaker grille, the mute button, the microphone
        for (let i = 0; i < 6; i++) { circle(g, 275.2 + i * 9.5, 152, 2.6); g.lineWidth = 1.4; g.strokeStyle = line; g.stroke() }
        for (let i = 0; i < 5; i++) { circle(g, 280.8 + i * 9, 164.5, 2.6); g.stroke() }
        rr(g, 286, 226, 28, 4.5, 2.2); ink(g, false)
        circle(g, 300, 240, 1.6); g.fill()
        ring(g, 300, 197.5, 10, on("Home"))
    }

    // the Joy-Cons, as in the drawing of the pair (drawn from geometry); `which`: 1 left, 2 right, 3 both
    // one Joy-Con's body from exact geometry: rounded on the outer side (radius R), the inner side straight (small corners)
    function joyconBody(g, x, y, w, h, left) {
        const R = 58, r = 7
        g.beginPath()
        if (left) {
            g.moveTo(x + R, y); g.lineTo(x + w - r, y); g.arcTo(x + w, y, x + w, y + r, r); g.lineTo(x + w, y + h - r)
            g.arcTo(x + w, y + h, x + w - r, y + h, r); g.lineTo(x + R, y + h); g.arcTo(x, y + h, x, y + h - R, R)
            g.lineTo(x, y + R); g.arcTo(x, y, x + R, y, R)
        } else {
            g.moveTo(x + r, y); g.lineTo(x + w - R, y); g.arcTo(x + w, y, x + w, y + R, R); g.lineTo(x + w, y + h - R)
            g.arcTo(x + w, y + h, x + w - R, y + h, R); g.lineTo(x + r, y + h); g.arcTo(x, y + h, x, y + h - r, r)
            g.lineTo(x, y + r); g.arcTo(x, y, x + r, y, r)
        }
        g.closePath()
        ink(g, false, body)
    }
    // the shoulder (L / R): a band of even width inside the rounded top corner, running on a little along the top
    function joyconShoulder(g, cx, cy, left, pressed) {
        const R = 56, t = 12, run = 16
        g.beginPath()
        if (left) {
            g.arc(cx, cy, R, Math.PI * 1.03, Math.PI * 1.5); g.lineTo(cx + run, cy - R); g.lineTo(cx + run, cy - R + t)
            g.lineTo(cx, cy - R + t); g.arc(cx, cy, R - t, Math.PI * 1.5, Math.PI * 1.03, true)
        } else {
            g.moveTo(cx - run, cy - R); g.lineTo(cx, cy - R); g.arc(cx, cy, R, Math.PI * 1.5, Math.PI * 1.97)
            g.arc(cx, cy, R - t, Math.PI * 1.97, Math.PI * 1.5, true); g.lineTo(cx - run, cy - R + t)
        }
        g.closePath()
        ink(g, pressed)
    }
    // SL / SR of a Joy-Con used alone: rounded rectangles. The Switch 2's (two) are set into its solid rail, a little of each
    // standing out of it; the first Joy-Con's sit on its straight edge
    function edgeButtons(g, left, two) {
        const x = two ? (left ? 269.8 : 316.7) : left ? 267.2 : 319.3
        rr(g, x, 83, 12, 54, 2.4); ink(g, on(left ? "L" : "R"), body); rr(g, x, 237, 12, 54, 2.4); ink(g, on(left ? "R" : "L"), body)
    }
    function joycons(g, which, single) {
        const sideName = n => single ? single[n] || n : n   // on its side the buttons are named by where they are now
        if (which & 1) {
            joyconBody(g, 148.6, 13.8, 117.4, 376.2, true)
            if (!single) { joyconShoulder(g, 206.6, 71.8, true, on("L")); text(g, qsTr("Left"), 207.3, 345, 15, false) }
            rr(g, 241, 45, 18, 7, 3.5); ink(g, on(single ? "+|-" : "-"))
            stick(g, 211.2, 108.1, [26], 19.3, 0, single ? single.ax : d.lx || 0, single ? single.ay : d.ly || 0, on(single ? "LS|RS" : "LS"), 6)
            for (const v of [["Up", 211.6, 185.3, 0, -1], ["Left", 182.6, 213.5, -1, 0], ["Right", 240.9, 213.5, 1, 0], ["Down", 211.6, 241.7, 0, 1]]) {
                const n = sideName(v[0])
                ring(g, v[1], v[2], 11.5, on(n)); tri(g, v[1], v[2], v[3], v[4], 4, on(n))
            }
            rr(g, 223.5, 276.8, 17, 17, 2.5); ink(g, on(single ? "Home|Capture" : "Capture"))
            if (single) edgeButtons(g, true, false)   // SL, SR on the straight edge
        }
        if (which & 2) {
            joyconBody(g, 332.5, 13.8, 118.9, 376.2, false)
            if (!single) { joyconShoulder(g, 393.4, 71.8, false, on("R")); text(g, qsTr("Right"), 391.9, 345, 15, false) }
            plusMinus(g, 349.8, 49, 9.5, true, single ? "+|-" : "+")
            for (const f of [["X", 388, 78.8], ["Y", 357.9, 107.3], ["A", 417.8, 107.3], ["B", 388, 135.1]]) {
                const n = sideName(f[0])
                ring(g, f[1], f[2], 11.6, on(n))
                if (!single) text(g, f[0], f[1], f[2], 11, on(n))
            }
            stick(g, 388, 212.4, [26], 19.3, 0, single ? single.ax : d.rx || 0, single ? single.ay : d.ry || 0, on(single ? "LS|RS" : "RS"), 6)
            ring(g, 367.2, 285, 12.4, on(single ? "Home|Capture" : "Home"))
            if (single) edgeButtons(g, false, false)   // SR, SL on the straight edge
        }
    }
    // ---- the Switch 2's Joy-Cons (2026-12-30), measured from a front view of the pair: a rounder, taller-looking body with its rail
    // (and the rail's four contacts) on the straight side, a larger stick with a second ring, larger buttons, Capture a square with a
    // ring in it, and on the right one a bare plus, Home with a house and the square C button below it. Same box as the first Joy-Cons
    function joycon2Body(g, x, y, w, h, left) {
        const R = 62, r = 9
        g.beginPath()
        if (left) {
            g.moveTo(x + R, y); g.lineTo(x + w - r, y); g.arcTo(x + w, y, x + w, y + r, r); g.lineTo(x + w, y + h - r)
            g.arcTo(x + w, y + h, x + w - r, y + h, r); g.lineTo(x + R, y + h); g.arcTo(x, y + h, x, y + h - R, R)
            g.lineTo(x, y + R); g.arcTo(x, y, x + R, y, R)
        } else {
            g.moveTo(x + r, y); g.lineTo(x + w - R, y); g.arcTo(x + w, y, x + w, y + R, R); g.lineTo(x + w, y + h - R)
            g.arcTo(x + w, y + h, x + w - R, y + h, R); g.lineTo(x + r, y + h); g.arcTo(x, y + h, x, y + h - r, r)
            g.lineTo(x, y + r); g.arcTo(x, y, x + r, y, r)
        }
        g.closePath()
        ink(g, false, body)
    }
    readonly property color blue2: Theme.c("#2fb5ee")     // the left one's colour (the ring round its stick)
    readonly property color red2: Theme.c("#f2603f")      // the right one's
    function ring2(g, x, y, col) { circle(g, x, y, 31); g.lineWidth = lw * 1.25; g.strokeStyle = col; g.stroke() }
    // the rail on the straight side: an outline with its four contacts; solid on a Joy-Con used alone (SL and SR are set into it)
    function joycon2Rail(g, x, single) {
        rr(g, x, 40, 11.5, 324, 2.4); ink(g, false, single ? line : null)
        if (single || compact) return
        g.fillStyle = line
        for (let i = 0; i < 4; i++) g.fillRect(x + 3.6, 181 + i * 9.4, 4.3, 4.6)
    }
    function joycon2Shoulder(g, cx, cy, left, pressed) {
        const R = 60, t = 12, run = 14
        g.beginPath()
        if (left) {
            g.arc(cx, cy, R, Math.PI * 1.03, Math.PI * 1.5); g.lineTo(cx + run, cy - R); g.lineTo(cx + run, cy - R + t)
            g.lineTo(cx, cy - R + t); g.arc(cx, cy, R - t, Math.PI * 1.5, Math.PI * 1.03, true)
        } else {
            g.moveTo(cx - run, cy - R); g.lineTo(cx, cy - R); g.arc(cx, cy, R, Math.PI * 1.5, Math.PI * 1.97)
            g.arc(cx, cy, R - t, Math.PI * 1.97, Math.PI * 1.5, true); g.lineTo(cx - run, cy - R + t)
        }
        g.closePath()
        ink(g, pressed)
    }
    function joycons2(g, which, single) {
        const sideName = n => single ? single[n] || n : n
        if (which & 1) {
            joycon2Body(g, 148.6, 13.8, 117.4, 376.2, true)
            joycon2Rail(g, 267.6, single)
            if (!single) { joycon2Shoulder(g, 210.6, 75.8, true, on("L")); text(g, qsTr("Left"), 207.3, 345, 15, false) }
            rr(g, 231, 56, 22, 6.4, 3.2); ink(g, on(single ? "+|-" : "-"))
            stick(g, 208.8, 113.2, [31, 25.6], 19.6, 12, single ? single.ax : d.lx || 0, single ? single.ay : d.ly || 0, on(single ? "LS|RS" : "LS"), 6)
            for (const v of [["Up", 208.8, 180.6, 0, -1], ["Left", 180.5, 208.4, -1, 0], ["Right", 237.1, 208.4, 1, 0], ["Down", 208.8, 236.2, 0, 1]]) {
                const n = sideName(v[0])
                ring(g, v[1], v[2], 13.2, on(n)); tri(g, v[1], v[2], v[3], v[4], 4.6, on(n))
            }
            const cap = on(single ? "Home|Capture" : "Capture")
            rr(g, 212.6, 264.6, 19, 19, 3.2); ink(g, cap)
            circle(g, 222.1, 274.1, 5.4); g.lineWidth = lw; g.strokeStyle = cap ? Theme.c("#ffffff") : line; g.stroke()
            ring2(g, 208.8, 113.2, blue2)
            if (single) edgeButtons(g, true, true)
        }
        if (which & 2) {
            joycon2Body(g, 332.5, 13.8, 118.9, 376.2, false)
            joycon2Rail(g, 319.4, single)
            if (!single) { joycon2Shoulder(g, 389.4, 75.8, false, on("R")); text(g, qsTr("Right"), 391.9, 345, 15, false) }
            const pl = on(single ? "+|-" : "+"), px = 352.5, py = 59.4, a = 8.2, b = 2.5   // a bare plus
            g.beginPath()
            g.moveTo(px - b, py - a); g.lineTo(px + b, py - a); g.lineTo(px + b, py - b); g.lineTo(px + a, py - b); g.lineTo(px + a, py + b)
            g.lineTo(px + b, py + b); g.lineTo(px + b, py + a); g.lineTo(px - b, py + a); g.lineTo(px - b, py + b); g.lineTo(px - a, py + b)
            g.lineTo(px - a, py - b); g.lineTo(px - b, py - b); g.closePath(); ink(g, pl)
            for (const f of [["X", 388.3, 86.8], ["Y", 360, 113.9], ["A", 416.6, 113.9], ["B", 388.3, 141]]) {
                const n = sideName(f[0])
                ring(g, f[1], f[2], 13.2, on(n))
                if (!single) text(g, f[0], f[1], f[2], 12, on(n))
            }
            stick(g, 388.3, 207.7, [31, 25.6], 19.6, 12, single ? single.ax : d.rx || 0, single ? single.ay : d.ry || 0, on(single ? "LS|RS" : "RS"), 6)
            const hm = on(single ? "Home|Capture" : "Home")
            ring(g, 363, 273, 11, hm)
            g.beginPath(); g.moveTo(363, 267.4); g.lineTo(369, 272.6); g.lineTo(367.2, 272.6); g.lineTo(367.2, 278); g.lineTo(358.8, 278)
            g.lineTo(358.8, 272.6); g.lineTo(357, 272.6); g.closePath()
            g.fillStyle = hm ? Theme.c("#ffffff") : line; if (!compact) g.fill()
            rr(g, 353.5, 301.8, 19, 19, 3.2); ink(g, on("C"))
            text(g, "C", 363, 311.3, 11, on("C"))
            ring2(g, 388.3, 207.7, red2)
            if (single) edgeButtons(g, false, true)
        }
    }
    // one Joy-Con on its side: the pair's drawing turned so the rail is on top (the left one a quarter turn back, the right
    // one a quarter turn on), larger; its four buttons named by where they now sit, the stick's push turned back with it
    function joyconSide(g, left, two) {
        const draw = two ? joycons2 : joycons
        const ax = d.lx || d.rx || 0, ay = d.ly || d.ry || 0
        text(g, two ? (left ? qsTr("Left Joy-Con 2") : qsTr("Right Joy-Con 2")) : left ? qsTr("Left Joy-Con") : qsTr("Right Joy-Con"), 300, 345, 16, false)
        text(g, "SL", left ? 175 : 213, 82, 12, false); text(g, "SR", left ? 387 : 425, 82, 12, false)   // over the edge buttons
        g.translate(300, 200); g.scale(1.38, 1.38)
        if (left) {
            g.rotate(-Math.PI / 2); g.translate(-207.3, -201.9)
            draw(g, 1, {Up: "Y", Right: "X", Down: "A", Left: "B", ax: -ay, ay: ax})
        } else {
            g.rotate(Math.PI / 2); g.translate(-391.9, -201.9)
            draw(g, 2, {X: "A", A: "B", B: "Y", Y: "X", ax: ay, ay: -ax})
        }
    }

    onPaint: {
        const g = getContext("2d")
        g.reset()
        const sc = Math.min(width / 600, height / 400)
        g.translate((width - 600 * sc) / 2, (height - 400 * sc) / 2)
        g.scale(sc, sc)
        g.lineJoin = "round"
        lw = compact ? 1.5 / sc : 2.2   // compact: 1.5 pixels whatever the size
        const two = kind.startsWith("joycon2-")   // the Switch 2's
        if (kind.endsWith("-left") || kind.endsWith("-right")) { if (compact) lw /= 1.38; joyconSide(g, kind.endsWith("-left"), two); return }
        if (!compact) { g.translate(36, 48); g.scale(0.88, 0.88) }   // the controller below, the trigger tabs above it
        if (kind === "joycon-pair" || kind === "joycon2-pair") {
            trigger(g, 150, -46, 80, 36, d.lt || 0, "ZL"); trigger(g, 370, -46, 80, 36, d.rt || 0, "ZR")
            if (two) joycons2(g, 3, null); else joycons(g, 3, null)
        }
        else if (kind === "pro") drawPro(g)
        else if (kind === "xbox") drawXbox(g)
        else if (kind === "playstation") drawPlayStation(g)
        else drawGeneric(g)
    }
}
