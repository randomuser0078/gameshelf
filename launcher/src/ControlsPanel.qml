import QtQuick

import GameShelfTheme
// Controls: which controller button and which keys do each Switch action, for every game on the shelf (games.json
// "buttonMap" / "keyMap", written into each game's ini at Play as button_map= / key_map=). Click an action, then press
// the button or key for it (controls.waitPad / waitKey); Esc cancels. A controller button swaps with the action it had,
// a key moves to the new action alone. Changes stay in this panel (padMap / keyMap, shown through backend.controlTable)
// until Apply saves them (backend.saveControls); Cancel drops them, and closing with changes left asks first.
// Main hides the panel on done(), not on the frame's closed().
// gameIndex >= 0 (b8, 2026-12-06): one game's own controls instead (games.json "controls" on that game): it starts from
// what the game uses now (its own set, else the shelf's), Apply gives the game its own set, and "Use the shelf's
// controls" puts it back on the shelf's.
PanelFrame {
    id: panel
    property int gameIndex: -1
    readonly property bool forGame: gameIndex >= 0 && gameIndex < backend.games.length
    readonly property string gameTitle: forGame ? backend.games[gameIndex].title : ""
    title: forGame ? qsTr("Controls for %1").arg(gameTitle) : qsTr("Controls")
    subtitle: forGame
        ? (saved.own ? qsTr("This game has its own controls; other games keep the shelf's. Click an action, then press the button or key you want for it. Nothing is saved until you press Apply.")
                     : qsTr("This game uses the shelf's controls now. Change any of them and press Apply to give it its own; other games keep the shelf's."))
        : qsTr("For every game that doesn't have its own (set those from the game's case). Click an action, then press the button or key you want for it. Nothing is saved until you press Apply.")
    maxWidth: 1180
    // 2026-12-14: one kind at a time (the two lists side by side were a lot to take in): Controller or Keyboard, picked by the tabs
    tabs: [qsTr("Controller"), qsTr("Keyboard")]

    signal done()
    signal openTuning()   // b24: Controller tuning, for this game when the panel is
    property string padMap: ""        // the panel's copy of button_map
    property string keyMap: ""        // and of key_map
    readonly property var saved: forGame ? (backend.gameOwnControls, backend.controlMap, backend.gameControlMap(gameIndex)) : backend.controlMap
    readonly property var cm: backend.controlTable(padMap, keyMap)
    readonly property bool pending: JSON.stringify([cm.pad, cm.keys]) !== JSON.stringify([saved.pad, saved.keys])
    readonly property bool wide: bodyWidth >= 900
    readonly property real colW: wide ? (bodyWidth - 6) / 2 : bodyWidth
    property string waitingFor: ""    // the action being bound
    property string waitingKind: ""   // "pad" or "key"
    property string note: ""
    property bool noteBad: false
    property bool askClose: false     // closing with unapplied changes: Apply / Discard / Keep editing

    function load() { padMap = saved.buttonMap; keyMap = saved.keyMap }
    onVisibleChanged: {
        controls.watchPads(visible)
        if (visible) { load(); note = "" }
        else { controls.cancel(); waitingFor = ""; note = ""; askClose = false }
    }
    // the close button, a click outside and Esc all come here
    onClosed: requestClose()
    function requestClose() {
        if (waitingFor !== "") { controls.cancel(); return }
        if (pending) { askClose = true; return }
        done()
    }
    function apply() {
        controls.cancel()
        const ok = forGame ? backend.saveGameControls(gameIndex, padMap, keyMap) : backend.saveControls(padMap, keyMap)
        if (!ok) { say(qsTr("Your changes could not be saved. Check that the Game Shelf folder can be written to and has free space, then try again."), true); return false }
        load(); askClose = false
        say(forGame ? qsTr("Applied. %1 uses its own controls the next time it starts.").arg(gameTitle)
                    : qsTr("Applied. Games use these controls the next time they start."), false)
        return true
    }
    function useShelf() {
        controls.cancel()
        if (!backend.clearGameControls(gameIndex)) { say(qsTr("Your changes could not be saved. Check that the Game Shelf folder can be written to and has free space, then try again."), true); return }
        load(); askClose = false
        say(qsTr("%1 uses the shelf's controls again.").arg(gameTitle), false)
    }
    function discard() { controls.cancel(); load(); askClose = false; note = "" }
    // each column resets on its own (2026-12-03); still nothing saved until Apply
    function resetPad() {
        controls.cancel(); padMap = ""; askClose = false
        say(qsTr("The controller buttons are back to the defaults. Press Apply to keep them."), false)
    }
    function resetKeys() {
        controls.cancel(); keyMap = ""; askClose = false
        say(qsTr("The keyboard keys are back to the defaults. Press Apply to keep them."), false)
    }

    readonly property var actionNames: ({
        a: "A", b: "B", x: "X", y: "Y", l: "L", r: "R", zl: "ZL", zr: "ZR", plus: "+", minus: "−",
        up: qsTr("D-pad ↑"), down: qsTr("D-pad ↓"), left: qsTr("D-pad ←"), right: qsTr("D-pad →"),
        lstick: qsTr("Left stick click"), rstick: qsTr("Right stick click"),
        ls_up: qsTr("Left stick ↑"), ls_down: qsTr("Left stick ↓"), ls_left: qsTr("Left stick ←"), ls_right: qsTr("Left stick →"),
        rs_up: qsTr("Right stick ↑"), rs_down: qsTr("Right stick ↓"), rs_left: qsTr("Right stick ←"), rs_right: qsTr("Right stick →")
    })
    readonly property var buttonNames: ({
        east: qsTr("Right face button"), south: qsTr("Bottom face button"), north: qsTr("Top face button"), west: qsTr("Left face button"),
        l: qsTr("L / LB"), r: qsTr("R / RB"), zl: qsTr("ZL / LT"), zr: qsTr("ZR / RT"), plus: qsTr("+ / Start"), minus: qsTr("− / Back"),
        lstick: qsTr("Left stick click"), rstick: qsTr("Right stick click"),
        up: qsTr("D-pad ↑"), down: qsTr("D-pad ↓"), left: qsTr("D-pad ←"), right: qsTr("D-pad →"),
        paddle1: qsTr("Back paddle 1"), paddle2: qsTr("Back paddle 2"), paddle3: qsTr("Back paddle 3"), paddle4: qsTr("Back paddle 4"),
        touchpad: qsTr("Touchpad click")
    })
    readonly property var extraButtons: ["paddle1", "paddle2", "paddle3", "paddle4", "touchpad"]
    function actionName(a) { return actionNames[a] || a }
    function buttonName(b) { return b ? (buttonNames[b] || b) : qsTr("No button") }
    function padOf(action) { const r = cm.pad.find(p => p.action === action); return r ? r.physical : "" }
    function actionOfButton(physical) { const r = cm.pad.find(p => p.physical === physical); return r ? r.action : "" }
    function actionsOfKey(key) { return cm.keys.filter(p => p.keys.some(k => k.name === key)).map(p => p.action) }

    function start(kind, action) {
        note = ""; askClose = false
        if (kind === "pad" && controls.pads.length === 0) {
            say(qsTr("No controller found. Plug one in or turn it on, then try again."), true)
            return
        }
        waitingFor = action; waitingKind = kind
        if (kind === "pad") controls.waitPad(); else controls.waitKey()
    }
    function say(text, bad) { note = text; noteBad = bad }

    Connections {
        target: controls
        function onPadPressed(physical) {
            const action = panel.waitingFor; panel.waitingFor = ""
            if (panel.extraButtons.indexOf(physical) >= 0) {   // an extra button does the action as well; again = no longer
                const row = panel.cm.pad.find(p => p.action === action), had = row && row.extras.indexOf(physical) >= 0
                panel.padMap = backend.padRebind(panel.padMap, action, physical)
                panel.say(had ? qsTr("The %1 no longer does %2.").arg(panel.buttonName(physical)).arg(panel.actionName(action))
                              : qsTr("The %1 now does %2 too.").arg(panel.buttonName(physical)).arg(panel.actionName(action)), false)
                return
            }
            const before = panel.actionOfButton(physical), was = panel.padOf(action)
            if (before === action) { panel.say(qsTr("%1 is already the %2.").arg(panel.actionName(action)).arg(panel.buttonName(physical)), false); return }
            panel.padMap = backend.padRebind(panel.padMap, action, physical)
            panel.say(before ? qsTr("%1 is now the %2. %3 moved to the %4.").arg(panel.actionName(action)).arg(panel.buttonName(physical))
                                   .arg(panel.actionName(before)).arg(panel.buttonName(was))
                             : qsTr("%1 is now the %2.").arg(panel.actionName(action)).arg(panel.buttonName(physical)), false)
        }
        function onKeyPressed(key) {
            const action = panel.waitingFor; panel.waitingFor = ""
            const label = backend.keyLabel(key)
            if (backend.keyReserved(key)) { panel.say(qsTr("%1 can't be used: Esc and F1–F12 stay with the game window (quit, fullscreen, screenshots, report).").arg(label), true); return }
            const others = panel.actionsOfKey(key).filter(a => a !== action)
            panel.keyMap = backend.keyRebind(panel.keyMap, action, key)
            panel.say(others.length ? qsTr("%1 is now %2. %2 no longer does %3.").arg(panel.actionName(action)).arg(label).arg(others.map(panel.actionName).join(", "))
                                    : qsTr("%1 is now %2.").arg(panel.actionName(action)).arg(label), false)
        }
        function onCancelled() { panel.waitingFor = "" }
    }

    // Which controller is connected
    Row {
        visible: panel.tab === 0
        width: parent.width
        spacing: 10
        Rectangle { width: 10; height: 10; radius: 5; anchors.verticalCenter: parent.verticalCenter
                    color: controls.pads.length ? Theme.c("#2f9e5a") : Theme.c("#6e6e76") }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: controls.pads.length ? qsTr("Controller: %1").arg(controls.pads.join(", "))
                                       : qsTr("No controller connected: plug one in to change its buttons. The keyboard can be changed any time.")
            color: Theme.c("#c8c8cc"); font.family: "Noto Sans"; font.pixelSize: 15
        }
    }

    // b24: dead zones, sensitivity, rumble, motion (TuningPanel), for this game when the panel is
    Row {
        visible: panel.tab === 0
        spacing: 12
        PanelButton { label: panel.forGame ? qsTr("Controller tuning for this game…") : qsTr("Controller tuning…"); onClicked: panel.openTuning() }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Dead zones, stick sensitivity, rumble and motion, with a live test.")
            color: Theme.c("#8a8a92"); font.family: "Noto Sans"; font.pixelSize: 14
        }
    }

    // a game's own set: back to the shelf's in one click (saved at once: it is its own choice, not an edit)
    Row {
        visible: panel.forGame && panel.saved.own === true
        spacing: 12
        PanelButton { label: qsTr("Use the shelf's controls"); onClicked: panel.useShelf() }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Drops this game's own set.")
            color: Theme.c("#8a8a92"); font.family: "Noto Sans"; font.pixelSize: 14
        }
    }

    PanelNote {
        visible: panel.note !== ""
        width: parent.width
        text: panel.note
        failed: panel.noteBad
    }

        // ---- Controller
        Column {
            visible: panel.tab === 0
            width: parent.width
            spacing: 6
            PanelHeading {
                text: qsTr("CONTROLLER")
                detail: qsTr("Starting from the %1 layout (Options). Pressing a button that already does something swaps the two. "
                             + "Back paddles and the touchpad click add to a button (press one again to take it off).")
                        .arg(panel.cm.layout === "xbox" ? qsTr("Xbox") : qsTr("Nintendo"))
            }
            PanelButton { label: qsTr("Reset controller to defaults"); enabled_: panel.cm.padCustom; onClicked: panel.resetPad() }
            Item { width: 1; height: 4 }
            Flow { width: parent.width; spacing: 6; Repeater {
                model: panel.cm.pad
                delegate: BindRow {
                    required property var modelData
                    width: panel.colW
                    action: modelData.action
                    label: panel.actionName(modelData.action)
                    waiting: panel.waitingFor === modelData.action && panel.waitingKind === "pad"
                    prompt: qsTr("Press a controller button…  (Esc cancels)")
                    chips: (modelData.physical ? [panel.buttonName(modelData.physical)] : []).concat(modelData.extras.map(panel.buttonName))
                    face: ["east", "south", "north", "west"].indexOf(modelData.physical)
                    empty: qsTr("No button")
                    onPicked: panel.start("pad", modelData.action)
                }
            } }
        }

        // ---- Keyboard
        Column {
            visible: panel.tab === 1
            width: parent.width
            spacing: 6
            PanelHeading {
                text: qsTr("KEYBOARD")
                detail: qsTr("A key does one action: choosing it for another moves it there. Esc and F1–F12 can't be used.")
            }
            PanelButton { label: qsTr("Reset keyboard to defaults"); enabled_: panel.cm.keysCustom; onClicked: panel.resetKeys() }
            Item { width: 1; height: 4 }
            Flow { width: parent.width; spacing: 6; Repeater {
                model: panel.cm.keys
                delegate: BindRow {
                    required property var modelData
                    width: panel.colW
                    action: modelData.action
                    label: panel.actionName(modelData.action)
                    waiting: panel.waitingFor === modelData.action && panel.waitingKind === "key"
                    prompt: qsTr("Press a key…  (Esc cancels)")
                    chips: modelData.keys.map(k => k.label)
                    keycaps: true
                    empty: qsTr("No key")
                    onPicked: panel.start("key", modelData.action)
                }
            } }
        }

    // Status on the left; Cancel and Apply on the right (each column has its own reset). Closing with changes left turns it into
    // a question: Discard, Keep editing, Apply and close.
    footer: [
        Item {
            width: parent ? parent.width : 0
            height: 40
            Row {
                anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter
                            color: panel.askClose || panel.pending ? Theme.c("#f0b429") : Theme.c("#2f9e5a") }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: panel.askClose ? qsTr("Apply your changes before closing?")
                        : panel.pending ? qsTr("Changes not applied yet")
                        : panel.forGame ? (panel.saved.own ? qsTr("Its own controls are saved. It uses them the next time it starts.")
                                                           : qsTr("Uses the shelf's controls."))
                        : qsTr("All changes applied. Games use them the next time they start.")
                    color: panel.askClose ? Theme.c("#ececee") : Theme.c("#8a8a92"); font.family: "Noto Sans"; font.pixelSize: 14
                    font.weight: panel.askClose ? Font.DemiBold : Font.Normal
                }
            }
            Row {
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                PanelButton { visible: !panel.askClose; label: qsTr("Cancel"); enabled_: panel.pending; onClicked: panel.discard() }
                PanelButton { visible: !panel.askClose; label: qsTr("Apply"); primary: true; enabled_: panel.pending; onClicked: panel.apply() }
                PanelButton { visible: panel.askClose; label: qsTr("Discard changes"); onClicked: { panel.discard(); panel.done() } }
                PanelButton { visible: panel.askClose; label: qsTr("Keep editing"); onClicked: panel.askClose = false }
                PanelButton { visible: panel.askClose; label: qsTr("Apply and close"); primary: true; onClicked: if (panel.apply()) panel.done() }
            }
        }
    ]

    // One action: its name on the left, what does it on the right (a button's name, or key caps). Click to change.
    component BindRow: Rectangle {
        id: row
        property string action
        property string label
        property bool waiting: false
        property string prompt
        property var chips: []
        property bool keycaps: false
        property int face: -1   // 0 right, 1 bottom, 2 top, 3 left: a face button, drawn as a diamond of four dots
        property string empty
        signal picked()

        height: 44; radius: 10
        color: waiting ? Theme.c("#2a1214") : m.containsMouse ? Theme.c("#202024") : Theme.c("#19191c")
        border.color: waiting ? pulse.c : m.containsMouse ? Theme.c("#3a3a40") : Theme.c("#26262a")
        border.width: waiting ? 2 : 1
        Behavior on color { ColorAnimation { duration: 110 } }

        QtObject {
            id: pulse
            property real t: 0
            readonly property color c: Theme.c(Qt.rgba(0.9, 0.0 + 0.15 * t, 0.07 + 0.1 * t, 1))
        }
        SequentialAnimation on opacity {
            running: row.waiting; loops: Animation.Infinite
            NumberAnimation { to: 0.82; duration: 520; easing.type: Easing.InOutSine }
            NumberAnimation { to: 1.0; duration: 520; easing.type: Easing.InOutSine }
            onStopped: row.opacity = 1
        }

        Text {
            anchors.left: parent.left; anchors.leftMargin: 16; anchors.verticalCenter: parent.verticalCenter
            width: parent.width * 0.42
            elide: Text.ElideRight
            text: row.label
            color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold
        }

        Text {
            visible: row.waiting
            anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter
            text: row.prompt
            color: Theme.c("#ff5a63"); font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.DemiBold
        }

        Row {
            visible: !row.waiting
            anchors.right: parent.right; anchors.rightMargin: 12; anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            layoutDirection: Qt.RightToLeft

            Text {
                visible: row.chips.length === 0
                anchors.verticalCenter: parent.verticalCenter
                text: row.empty
                color: Theme.c("#ff8a8f"); font.family: "Noto Sans"; font.pixelSize: 14; font.italic: true
            }
            Repeater {
                model: row.chips.slice().reverse()   // the row runs right to left: the first key ends up leftmost
                delegate: Rectangle {
                    required property string modelData
                    anchors.verticalCenter: parent.verticalCenter
                    height: 28; radius: row.keycaps ? 6 : 14
                    width: Math.max(row.keycaps ? 32 : 0, chipText.implicitWidth + (row.keycaps ? 18 : 22))
                    color: row.keycaps ? Theme.c("#2a2a2f") : Theme.c("#232327")
                    border.color: row.keycaps ? Theme.c("#45454c") : Theme.c("#34343a"); border.width: 1
                    // key caps get a darker bottom edge, like a key
                    Rectangle { visible: row.keycaps; anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                                anchors.margins: 1; height: 3; radius: 2; color: Theme.c("#1a1a1e") }
                    Text { id: chipText; anchors.centerIn: parent; anchors.verticalCenterOffset: row.keycaps ? -1 : 0
                           text: modelData; color: Theme.c("#e4e4e7"); font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.DemiBold }
                }
            }
            // face button position: the filled dot is the one that does this action
            Item {
                visible: row.face >= 0
                width: 24; height: 24
                anchors.verticalCenter: parent.verticalCenter
                Repeater {
                    model: 4
                    delegate: Rectangle {
                        required property int index
                        readonly property var at: [[16, 8], [8, 16], [8, 0], [0, 8]][index]   // right, bottom, top, left
                        x: at[0]; y: at[1]; width: 8; height: 8; radius: 4
                        color: index === row.face ? Theme.c("#dc1f26") : "transparent"
                        border.color: index === row.face ? Theme.c("#dc1f26") : Theme.c("#5a5a62"); border.width: 1.5
                    }
                }
            }
        }

        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: row.picked() }
    }
}
