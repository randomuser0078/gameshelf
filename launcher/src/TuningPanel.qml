import QtQuick

import GameShelfTheme
// Controller tuning (recomp b24, 2026-12-10): for each connected controller, each stick's dead zone and sensitivity, inverted sticks,
// rumble strength, and motion sensitivity / inversion when it has motion sensors; a live test beside it (the sticks before and after
// the tuning, the triggers, the buttons). Saved at once, per controller (by the same id as the players): the shelf's for every game, or,
// opened from a game's Controls (gameIndex >= 0), that game's own. Games take it at their next start (pad_tuning= in their ini); the
// pause menu's Controller tuning page changes it while playing. The text and its rules: Controls::tuningFor / tuningPut (runtime pad_tune.h)
PanelFrame {
    id: panel
    property int gameIndex: -1
    readonly property bool forGame: gameIndex >= 0 && gameIndex < backend.games.length
    readonly property string gameTitle: forGame ? backend.games[gameIndex].title : ""
    title: forGame ? qsTr("Controller tuning for %1").arg(gameTitle) : qsTr("Controller tuning")
    menuName: qsTr("Controller tuning"); menuHead: forGame ? shortTitle(gameTitle) : "Game Shelf"
    subtitle: forGame ? qsTr("Changes here are for %1 only. Each controller keeps its own settings.").arg(gameTitle)
                      : qsTr("Each controller keeps its own settings, in every game. They apply the next time a game starts; the pause menu changes them while you play.")
    maxWidth: 1060
    icon: "stick"

    // the seats with a controller: [{seat, name, id, motion, kind}]
    readonly property var connected: {
        const out = []
        for (let s = 0; s < controls.seats.length; s++) {
            const m = controls.seats[s]
            if (!m.empty && m.id) out.push({seat: s, name: m.name, id: m.id, motion: m.motion === true, kind: m.kind || "gamepad"})
        }
        return out
    }
    property int seat: -1
    readonly property var pad: {
        for (const c of connected) if (c.seat === seat) return c
        return null
    }
    onConnectedChanged: if (!pad) seat = connected.length ? connected[0].seat : -1
    onVisibleChanged: {
        testing = false
        if (visible) seat = connected.length ? connected[0].seat : -1
    }
    // the live controller test: started with its button; while it runs every button and stick of the pad only shows in it
    // (Controls::sticksFree locks the shelf's pad navigation out), and holding South 1 s ends it (Controls::navHoldBack).
    // Esc, the button again or closing the panel end it too
    property bool testing: false
    onTestingChanged: controls.sticksFree = visible && testing
    onPadChanged: if (!pad) testing = false
    Connections { target: controls; function onNavHoldBack() { panel.testing = false } }

    // the saved text this panel edits, and this controller's values in it
    readonly property var gameTune: forGame ? (backend.options, backend.gameTuning(gameIndex)) : null
    readonly property string table: forGame ? gameTune.value : (backend.options.padTuning || "")
    readonly property var v: pad ? controls.tuningFor(table, pad.id) : ({})
    property string note
    property bool noteBad: false

    function change(key, value) {
        if (!pad) return
        const t = controls.tuningPut(table, pad.id, {[key]: value})
        const ok = forGame ? backend.setGamePadTuning(gameIndex, t) : backend.setPadTuning(t)
        note = ok ? "" : qsTr("Your changes could not be saved. Check that the Game Shelf folder can be written to and has free space, then try again.")
        noteBad = !ok
    }
    function reset() {
        if (!pad) return
        const t = controls.tuningPut(table, pad.id, {dzl: 21, dzr: 21, sensl: 100, sensr: 100, invl: 0, invr: 0, rumble: 100, gyro: 100, ginv: 0})
        if (forGame ? backend.setGamePadTuning(gameIndex, t) : backend.setPadTuning(t)) { note = qsTr("%1 is back to how it came.").arg(pad.name); noteBad = false }
    }
    function useShelf() {
        if (backend.clearGamePadTuning(gameIndex)) { note = qsTr("%1 uses the shelf's tuning again.").arg(gameTitle); noteBad = false }
    }
    readonly property var invNames: [qsTr("Off"), qsTr("Left and right"), qsTr("Up and down"), qsTr("Both")]
    function pct(x, def) { return x + "%" + (x === def ? qsTr(" (default)") : "") }

    PanelNote { visible: panel.note !== ""; width: parent.width; text: panel.note; failed: panel.noteBad }

    Rectangle {
        visible: panel.connected.length === 0
        width: parent.width; height: 72; radius: 12
        color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        Text { anchors.centerIn: parent; width: parent.width - 40; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
               text: qsTr("No controller connected. Turn one on or plug it in, and it shows up here.")
               color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(15) }
    }

    // which controller
    Flow {
        visible: panel.connected.length > 0
        width: parent.width
        spacing: 10
        Repeater {
            model: panel.connected
            PanelButton {
                required property var modelData
                label: qsTr("Player %1: %2").arg(modelData.seat + 1).arg(modelData.name)
                on: modelData.seat === panel.seat
                onClicked: panel.seat = modelData.seat
            }
        }
    }

    Row {
        visible: panel.pad !== null
        width: parent.width
        Column {
            id: settings
            width: parent.width
            spacing: 6
            Step { label: qsTr("Left stick dead zone"); detail: qsTr("Raise it if the game moves on its own")
                   value: panel.pct(panel.v.dzl, 21); onStep: (d) => panel.change("dzl", deadStep(panel.v.dzl, d)) }
            Step { label: qsTr("Left stick sensitivity"); detail: qsTr("Above 100%: full tilt before the edge")
                   value: panel.pct(panel.v.sensl, 100); onStep: (d) => panel.change("sensl", panel.v.sensl + d * 10) }
            Step { label: qsTr("Invert left stick"); value: panel.invNames[panel.v.invl || 0]
                   onStep: (d) => panel.change("invl", ((panel.v.invl || 0) + d + 4) % 4) }
            Step { label: qsTr("Right stick dead zone"); value: panel.pct(panel.v.dzr, 21); onStep: (d) => panel.change("dzr", deadStep(panel.v.dzr, d)) }
            Step { label: qsTr("Right stick sensitivity"); value: panel.pct(panel.v.sensr, 100); onStep: (d) => panel.change("sensr", panel.v.sensr + d * 10) }
            Step { label: qsTr("Invert right stick"); value: panel.invNames[panel.v.invr || 0]
                   onStep: (d) => panel.change("invr", ((panel.v.invr || 0) + d + 4) % 4) }
            Step { label: qsTr("Rumble"); detail: qsTr("Each change gives a short rumble at the new strength")
                   value: panel.v.rumble === 0 ? qsTr("Off") : panel.pct(panel.v.rumble, 100)
                   onStep: (d) => { panel.change("rumble", panel.v.rumble + d * 10); controls.rumbleTest(panel.seat, Math.max(0, Math.min(100, panel.v.rumble))) } }
            Step { visible: panel.pad !== null && panel.pad.motion; label: qsTr("Motion sensitivity"); detail: qsTr("How far aiming turns when you tilt the controller")
                   value: panel.pct(panel.v.gyro, 100); onStep: (d) => panel.change("gyro", panel.v.gyro + d * 25) }
            Step { visible: panel.pad !== null && panel.pad.motion; label: qsTr("Invert motion"); value: [qsTr("Off"), qsTr("Turning"), qsTr("Tilting"), qsTr("Both")][panel.v.ginv || 0]
                   onStep: (d) => panel.change("ginv", ((panel.v.ginv || 0) + d + 4) % 4) }
            Item { width: 1; height: 8 }
            Row {
                spacing: 12
                PanelButton { label: qsTr("Run live test"); primary: true; onClicked: panel.testing = true }
                PanelButton { label: qsTr("Reset this controller"); onClicked: panel.reset() }
                PanelButton { visible: panel.forGame && panel.gameTune && panel.gameTune.own === true; label: qsTr("Use the shelf's tuning"); onClicked: panel.useShelf() }
            }
        }
    }

    // the live test: over the whole window, the controller drawn as its kind with every press lit (ControllerTest.qml), the
    // sticks with this tuning, a box for each of its buttons, and hold South to end it
    Item {
        parent: panel.Window.window ? panel.Window.window.contentItem : panel
        anchors.fill: parent
        z: 1001   // over the focus ring and the stick pointer (Main.qml, z 1000)
        visible: panel.visible && panel.testing
        Rectangle { anchors.fill: parent; color: Theme.c("#d9000000") }
        MouseArea { anchors.fill: parent; hoverEnabled: true; preventStealing: true }   // nothing under it takes the pointer
        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 60, 1180); height: Math.min(parent.height - 60, liveCol.implicitHeight + 64)
            radius: 18; color: Theme.c("#141416"); border.color: Theme.c("#2a2a2e"); border.width: 1
            Rectangle { width: parent.width; height: 3; radius: 2; color: Theme.c("#dc1f26") }
            LiveTest { id: liveCol; x: 32; y: 32; width: parent.width - 64 }
        }
    }

    // the dead zone steps by 2, stopping on the default (21) on the way past
    function deadStep(x, d) {
        const n = x + d * 2
        return (x - 21) * (n - 21) < 0 ? 21 : n
    }

    // one setting: name (and a line about it), the value between ‹ and ›
    component Step: Rectangle {
        id: st
        property string label
        property string detail
        property string value
        signal step(int d)
        width: settings.width; height: detail !== "" ? 62 : 48; radius: 10
        color: hov.hovered ? Theme.c("#1e1e22") : Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        HoverHandler { id: hov }
        Column {
            x: 16; anchors.verticalCenter: parent.verticalCenter; width: parent.width - valueRow.width - 40
            spacing: 2
            Text { text: st.label; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
            Text { visible: st.detail !== ""; width: parent.width; text: st.detail; elide: Text.ElideRight; color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13) }
        }
        Row {
            id: valueRow
            anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            Arrow { glyph: "‹"; onClicked: st.step(-1) }
            Text { width: 150; horizontalAlignment: Text.AlignHCenter; anchors.verticalCenter: parent.verticalCenter
                   text: st.value; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(15) }
            Arrow { glyph: "›"; onClicked: st.step(1) }
        }
    }
    component Arrow: Rectangle {
        id: ar
        property string glyph
        signal clicked()
        width: 34; height: 34; radius: 8
        color: am.pressed ? Theme.c("#2c2c31") : am.containsMouse ? Theme.c("#2a2a30") : Theme.c("#202024")
        border.color: am.containsMouse ? Theme.c("#dc1f26") : Theme.c("#2e2e33"); border.width: 1
        Text { anchors.centerIn: parent; text: ar.glyph; color: Theme.c("#ff5a63"); font.family: Theme.family; font.pixelSize: Theme.px(20); font.weight: Theme.wt(Font.Bold) }
        MouseArea { id: am; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: ar.clicked() }
    }

    // the live test: the grey dot is where the stick is, the red one what the game gets after the tuning; the shaded part is the dead
    // zone (a cross untuned, as the runtime's old per-axis dead zone; round once tuned)
    component LiveTest: Column {
        id: lt
        property var d: ({on: false})
        spacing: 16
        Timer { interval: 33; repeat: true; running: panel.visible && panel.testing && panel.pad !== null; onTriggered: lt.d = controls.live(panel.seat) }
        Item {
            width: lt.width; height: titleCol.height
            Column {
                id: titleCol
                width: parent.width - endBtn.width - 20
                spacing: 4
                Text { text: qsTr("Live test: %1").arg(panel.pad ? panel.pad.name : ""); color: Theme.c("#ececee"); elide: Text.ElideRight; width: parent.width
                       font.family: Theme.family; font.pixelSize: Theme.px(26); font.weight: Theme.wt(Font.Bold) }
                Text { text: qsTr("Press buttons and move the sticks: they light up on the controller and in the boxes below. Nothing else happens while the test runs.")
                       width: parent.width; wrapMode: Text.WordWrap; color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(14) }
            }
            PanelButton { id: endBtn; anchors.right: parent.right; label: qsTr("End live test"); onClicked: panel.testing = false }
        }
        Row {
            spacing: 24
            ControllerTest {
                width: lt.width - tuned.width - 24
                height: Math.max(220, Math.min(width * 400 / 600, (panel.Window.height || 900) - 400))
                kind: panel.pad ? panel.pad.kind || "gamepad" : "gamepad"
                d: lt.d
            }
            Column {
                id: tuned
                width: 170
                spacing: 10
                anchors.verticalCenter: parent.verticalCenter
                Text { text: qsTr("With this tuning"); color: Theme.c("#b4b4bb"); font.family: Theme.family; font.pixelSize: Theme.px(14); font.weight: Theme.wt(Font.DemiBold) }
                Stick { k: 0; sx: lt.d.lx || 0; sy: lt.d.ly || 0; name: qsTr("Left stick") }
                Stick { k: 1; sx: lt.d.rx || 0; sy: lt.d.ry || 0; name: qsTr("Right stick") }
            }
        }
        // a box for each button this kind of controller has, lit with the drawing
        Flow {
            width: lt.width
            spacing: 8
            Repeater {
                readonly property string kind: panel.pad ? panel.pad.kind || "gamepad" : "gamepad"
                readonly property bool nintendo: kind === "pro" || kind === "joycon-pair" || kind === "joycon2-pair"
                // [shown, live()'s names (any of them lights it)]
                model: kind.endsWith("-left") || kind.endsWith("-right")
                       // one Joy-Con on its side: a stick, four buttons, SL / SR on the rail, its + or - and its Home or Capture
                       ? [["North", "X"], ["East", "A"], ["South", "B"], ["West", "Y"], ["SL", "L"], ["SR", "R"], ["Stick", "LS|RS"],
                          [kind.endsWith("-left") ? "-" : "+", "+|-"], [kind.endsWith("-left") ? "Capture" : "Home", "Home|Capture"]]
                       : [["North", "X"], ["East", "A"], ["South", "B"], ["West", "Y"], ["Up", "Up"], ["Down", "Down"], ["Left", "Left"], ["Right", "Right"],
                          ["L", "L"], ["R", "R"], ["ZL", "ZL"], ["ZR", "ZR"], ["LS", "LS"], ["RS", "RS"], ["+", "+"], ["-", "-"], ["Home", "Home"]]
                         .concat(nintendo ? [["Capture", "Capture"]] : [])
                         .concat(kind === "playstation" ? [["Touchpad", "Touchpad"]] : [])
                         .concat(kind === "xbox" || kind === "gamepad" ? [["Paddles", "Paddles"]] : [])
                Rectangle {
                    required property var modelData
                    readonly property bool lit: modelData[1].split("|").some(n => (lt.d.buttons || []).indexOf(n) >= 0)
                    width: Math.max(44, bt.implicitWidth + 22); height: 32; radius: 8
                    color: lit ? Theme.c("#dc1f26") : Theme.c("#17171a"); border.color: lit ? "transparent" : Theme.c("#2e2e33"); border.width: 1
                    Text { id: bt; anchors.centerIn: parent; text: qsTr(parent.modelData[0]); color: parent.lit ? Theme.written : Theme.c("#8a8a92")
                           font.family: Theme.family; font.pixelSize: Theme.px(14); font.weight: Theme.wt(Font.Bold) }
                }
            }
        }
        // hold South to end the test: the four face buttons with South lit, and a ring round South that fills while it is held
        Row {
            spacing: 14
            Item {
                id: hold
                width: 60; height: 60
                readonly property real p: controls.backHold
                onPChanged: ring.requestPaint()
                Repeater {
                    model: [[0, -1], [1, 0], [0, 1], [-1, 0]]   // north, east, south, west
                    Rectangle {
                        required property var modelData
                        required property int index
                        width: 14; height: 14; radius: 7
                        x: hold.width / 2 + modelData[0] * 18 - 7; y: hold.height / 2 - 6 + modelData[1] * 18 - 7
                        color: index === 2 ? (hold.p > 0 ? Theme.c("#ff2a37") : Theme.c("#ececee")) : Theme.c("#3a3a40")
                    }
                }
                Canvas {
                    id: ring
                    readonly property real cx: hold.width / 2
                    readonly property real cy: hold.height / 2 - 6 + 18
                    anchors.fill: parent
                    onPaint: {
                        const g = getContext("2d"); g.reset()
                        g.lineWidth = 3; g.lineCap = "round"
                        g.strokeStyle = Theme.c("#2e2e33"); g.beginPath(); g.arc(cx, cy, 11, 0, 2 * Math.PI); g.stroke()
                        if (hold.p > 0) {
                            g.strokeStyle = Theme.c("#ff2a37"); g.beginPath()
                            g.arc(cx, cy, 11, -Math.PI / 2, -Math.PI / 2 + hold.p * 2 * Math.PI); g.stroke()
                        }
                    }
                }
            }
            Text { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Hold South to end live test"); color: Theme.c("#b4b4bb")
                   font.family: Theme.family; font.pixelSize: Theme.px(15) }
        }
    }
    component Stick: Item {
        id: sk
        property int k
        property real sx
        property real sy
        property string name
        readonly property real rad: 70
        width: rad * 2; height: rad * 2 + 26
        // (panel.v is {} only with no controller; 0 is a real dead zone, so no `|| default` here)
        readonly property int dz: panel.pad ? (k ? panel.v.dzr : panel.v.dzl) : 21
        readonly property int sens: panel.pad ? (k ? panel.v.sensr : panel.v.sensl) : 100
        readonly property int inv: panel.pad ? (k ? panel.v.invr : panel.v.invl) : 0
        readonly property bool legacy: dz === 21 && sens === 100
        // pad_tune.h pt_stick, in the Switch's orientation (y up)
        readonly property var out: {
            let a = sx, b = sy <= -32767 ? 32767 : -sy
            if (legacy) {
                if (Math.abs(a) < 7000) a = 0
                if (Math.abs(b) < 7000) b = 0
            } else {
                const r = Math.hypot(a, b), d = dz * 32767 / 100
                if (r <= d || r <= 0) { a = 0; b = 0 }
                else {
                    const m = Math.min(1, (r - d) / (32767 - d) * sens / 100)
                    a = a / r * m * 32767; b = b / r * m * 32767
                }
            }
            if (inv & 1) a = -a
            if (inv & 2) b = -b
            return [a, b]
        }
        Rectangle { width: sk.rad * 2; height: width; radius: sk.rad; color: Theme.c("#17171a"); border.color: Theme.c("#2a2a2e"); border.width: 1 }
        Rectangle { visible: sk.legacy; x: 0; y: sk.rad - sk.rad * 7000 / 32767; width: sk.rad * 2; height: sk.rad * 2 * 7000 / 32767; color: Theme.c("#33dc1f26") }
        Rectangle { visible: sk.legacy; y: 0; x: sk.rad - sk.rad * 7000 / 32767; height: sk.rad * 2; width: sk.rad * 2 * 7000 / 32767; color: Theme.c("#33dc1f26") }
        Rectangle { visible: !sk.legacy && sk.dz > 0; readonly property real r: sk.rad * sk.dz / 100
                    x: sk.rad - r; y: sk.rad - r; width: r * 2; height: r * 2; radius: r; color: Theme.c("#33dc1f26") }
        Rectangle { x: 0; y: sk.rad; width: sk.rad * 2; height: 1; color: Theme.c("#2a2a2e") }
        Rectangle { x: sk.rad; y: 0; width: 1; height: sk.rad * 2; color: Theme.c("#2a2a2e") }
        Rectangle { width: 12; height: 12; radius: 6; color: Theme.c("#6a6a72")
                    x: sk.rad + sk.rad * sk.sx / 32767 - 6; y: sk.rad + sk.rad * sk.sy / 32767 - 6 }
        Rectangle { width: 14; height: 14; radius: 7; color: Theme.c("#ff2a37"); border.color: Theme.c("#0b0b0c"); border.width: 2
                    x: sk.rad + sk.rad * sk.out[0] / 32767 - 7; y: sk.rad - sk.rad * sk.out[1] / 32767 - 7 }
        Text { anchors.horizontalCenter: parent.horizontalCenter; y: sk.rad * 2 + 6; text: sk.name; color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13) }
    }
}
