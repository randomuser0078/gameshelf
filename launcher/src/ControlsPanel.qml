import QtQuick

import GameShelfTheme
// Controls: which controller button and which keys do each Switch action, for every game on the shelf (games.json
// "buttonMap" / "keyMap", written into each game's ini at Play as button_map= / key_map=). Click an action, then press
// the button or key for it (controls.waitPad / waitKey); Esc cancels. A controller button swaps with the action it had,
// a new key is added to the action (one it already has is taken off). Changes stay in this panel (padMap / keyMap, shown through backend.controlTable)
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
    menuHead: forGame ? shortTitle(gameTitle) : title
    subtitle: forGame
        ? (saved.own ? qsTr("This game has its own controls; other games keep the shelf's.")
                     : qsTr("This game uses the shelf's controls now. Change any and press Apply to give it its own."))
        : Theme.skin !== "" ? qsTr("For every game that doesn't have its own (set those among the game's own options).")
        : qsTr("For every game that doesn't have its own (set those from the game's case).")
    maxWidth: 1180
    tabIcons: ["key", "pad"]
    // 2026-12-28: the same page as the pause menu inside a game (runtime overlay.c draw_controls): one list in the order of the
    // controller's parts with a heading over each, the controller drawn beside it with the chosen action lit, and one bar
    // under both: Back at the left; Reset, Cancel and Apply at the right. Key bindings or Button bindings, picked by the tabs
    tabs: [qsTr("Key bindings"), qsTr("Button bindings")]
    readonly property bool padTab: tab === 1
    bodyHeight: 600
    property Item navTarget: null     // Main: the item the controller's focus ring is on
    property string cur: "a"          // the action the picture and the words beside the list are about
    onTabChanged: { controls.cancel(); note = "" }

    signal done()
    signal openTuning()   // b24: Controller tuning, for this game when the panel is
    property string padMap: ""        // the panel's copy of button_map
    property string keyMap: ""        // and of key_map
    readonly property var saved: forGame ? (backend.gameOwnControls, backend.controlMap, backend.gameControlMap(gameIndex)) : backend.controlMap
    readonly property var cm: backend.controlTable(padMap, keyMap)
    readonly property bool pending: JSON.stringify([cm.pad, cm.keys]) !== JSON.stringify([saved.pad, saved.keys])
    readonly property bool wide: bodyWidth >= (full ? 740 : 860)
    readonly property real listW: wide ? Math.round(bodyWidth * 0.56) : bodyWidth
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
    function reset() { if (padTab) resetPad(); else resetKeys() }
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
    // a controller button by the pause menu's names: the face buttons by the letter printed there under the layout
    readonly property var buttonNames: ({
        east: cm.layout === "xbox" ? qsTr("B (right)") : qsTr("A (right)"), south: cm.layout === "xbox" ? qsTr("A (bottom)") : qsTr("B (bottom)"),
        north: cm.layout === "xbox" ? qsTr("Y (top)") : qsTr("X (top)"), west: cm.layout === "xbox" ? qsTr("X (left)") : qsTr("Y (left)"),
        l: "L", r: "R", zl: "ZL", zr: "ZR", plus: "+", minus: "−",
        lstick: qsTr("Left stick press"), rstick: qsTr("Right stick press"),
        up: qsTr("D-pad up"), down: qsTr("D-pad down"), left: qsTr("D-pad left"), right: qsTr("D-pad right"),
        paddle1: qsTr("Back paddle 1"), paddle2: qsTr("Back paddle 2"), paddle3: qsTr("Back paddle 3"), paddle4: qsTr("Back paddle 4"),
        touchpad: qsTr("Touchpad click")
    })
    // the list: a row's short name under its part's heading, and its full name beside the list
    readonly property var rowNames: ({
        a: "A", b: "B", x: "X", y: "Y", l: "L", r: "R", zl: "ZL", zr: "ZR", plus: qsTr("Plus (+)"), minus: qsTr("Minus (−)"),
        up: qsTr("Up"), down: qsTr("Down"), left: qsTr("Left"), right: qsTr("Right"),
        ls_up: qsTr("Up"), ls_down: qsTr("Down"), ls_left: qsTr("Left"), ls_right: qsTr("Right"),
        rs_up: qsTr("Up"), rs_down: qsTr("Down"), rs_left: qsTr("Left"), rs_right: qsTr("Right")
    })
    readonly property var fullNames: ({
        a: qsTr("A button"), b: qsTr("B button"), x: qsTr("X button"), y: qsTr("Y button"), l: qsTr("L button"), r: qsTr("R button"),
        zl: qsTr("ZL button"), zr: qsTr("ZR button"), plus: qsTr("Plus (+) button"), minus: qsTr("Minus (−) button"),
        up: qsTr("D-pad up"), down: qsTr("D-pad down"), left: qsTr("D-pad left"), right: qsTr("D-pad right"),
        lstick: qsTr("Left stick press"), rstick: qsTr("Right stick press"),
        ls_up: qsTr("Left stick up"), ls_down: qsTr("Left stick down"), ls_left: qsTr("Left stick left"), ls_right: qsTr("Left stick right"),
        rs_up: qsTr("Right stick up"), rs_down: qsTr("Right stick down"), rs_left: qsTr("Right stick left"), rs_right: qsTr("Right stick right")
    })
    readonly property var groups: padTab
        ? [{ name: qsTr("FACE BUTTONS"), acts: ["a", "b", "x", "y"] }, { name: qsTr("SHOULDER BUTTONS"), acts: ["l", "r", "zl", "zr"] },
           { name: qsTr("PLUS AND MINUS"), acts: ["plus", "minus"] }, { name: qsTr("D-PAD"), acts: ["up", "down", "left", "right"] },
           { name: qsTr("STICKS"), acts: ["lstick", "rstick"] }]
        : [{ name: qsTr("FACE BUTTONS"), acts: ["a", "b", "x", "y"] }, { name: qsTr("SHOULDER BUTTONS"), acts: ["l", "r", "zl", "zr"] },
           { name: qsTr("PLUS AND MINUS"), acts: ["plus", "minus"] }, { name: qsTr("D-PAD"), acts: ["up", "down", "left", "right"] },
           { name: qsTr("LEFT STICK"), acts: ["ls_up", "ls_down", "ls_left", "ls_right", "lstick"] },
           { name: qsTr("RIGHT STICK"), acts: ["rs_up", "rs_down", "rs_left", "rs_right", "rstick"] }]
    function rowName(a) { return padTab && (a === "lstick" || a === "rstick") ? fullNames[a] : a === "lstick" || a === "rstick" ? qsTr("Stick press") : rowNames[a] || a }
    function padRow(a) { return cm.pad.find(p => p.action === a) }
    function keyRow(a) { return cm.keys.find(p => p.action === a) }
    function chipsOf(a) {
        if (padTab) { const r = padRow(a); return r ? (r.physical ? [buttonName(r.physical)] : []).concat(r.extras.map(buttonName)) : [] }
        const k = keyRow(a); return k ? k.keys.map(x => x.label) : []
    }
    // the picture (ControllerTest's `d`): the chosen action where it sits on the controller; on Button bindings, the button that does it now
    readonly property var lit: {
        let n = cur
        if (padTab) { const r = padRow(cur); n = r ? ({ east: "a", south: "b", north: "x", west: "y" })[r.physical] || r.physical : "" }
        const names = { a: "A", b: "B", x: "X", y: "Y", l: "L", r: "R", plus: "+", minus: "-", up: "Up", down: "Down", left: "Left", right: "Right",
                        lstick: "LS", rstick: "RS" }
        const d = { buttons: names[n] ? [names[n]] : [] }
        if (n === "zl") d.lt = 32767
        if (n === "zr") d.rt = 32767
        const push = { ls_up: ["ly", -1], ls_down: ["ly", 1], ls_left: ["lx", -1], ls_right: ["lx", 1],
                       rs_up: ["ry", -1], rs_down: ["ry", 1], rs_left: ["rx", -1], rs_right: ["rx", 1] }[n]
        if (push) d[push[0]] = push[1] * 32767
        return d
    }
    readonly property string padKind: { const s = (controls.seats || []).find(x => !x.empty && x.kind); return s ? s.kind : "pro" }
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
        waitingFor = action; waitingKind = kind; cur = action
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
                panel.say(had ? qsTr("%1 no longer does %2.").arg(panel.buttonName(physical)).arg(panel.actionName(action))
                              : qsTr("%1 now does %2 too.").arg(panel.buttonName(physical)).arg(panel.actionName(action)), false)
                return
            }
            const before = panel.actionOfButton(physical), was = panel.padOf(action)
            if (before === action) { panel.say(qsTr("%1 is already on %2.").arg(panel.actionName(action)).arg(panel.buttonName(physical)), false); return }
            panel.padMap = backend.padRebind(panel.padMap, action, physical)
            panel.say(before ? qsTr("%1 is now on %2. %3 moved to %4.").arg(panel.actionName(action)).arg(panel.buttonName(physical))
                                   .arg(panel.actionName(before)).arg(panel.buttonName(was))
                             : qsTr("%1 is now on %2.").arg(panel.actionName(action)).arg(panel.buttonName(physical)), false)
        }
        function onKeyPressed(key) {
            const action = panel.waitingFor; panel.waitingFor = ""
            const label = backend.keyLabel(key)
            if (backend.keyReserved(key)) { panel.say(qsTr("%1 can't be used: Esc and F1–F12 stay with the game window (quit, fullscreen, screenshots, report).").arg(label), true); return }
            // several keys per action (2026-12-28): a new key is added to the action, a key it already has is taken off
            const has = panel.actionsOfKey(key), others = has.filter(a => a !== action)
            const row = panel.cm.keys.find(p => p.action === action), count = row ? row.keys.length : 0
            if (has.indexOf(action) >= 0) {
                panel.keyMap = backend.keyRebind(panel.keyMap, action, key)
                panel.say(count > 1 ? qsTr("%1 no longer does %2.").arg(label).arg(panel.actionName(action))
                                    : qsTr("%1 no longer does %2. %2 has no key now.").arg(label).arg(panel.actionName(action)), false)
                return
            }
            if (count >= backend.keyMaxPerAction()) {
                panel.say(qsTr("%1 already has %2 keys. Press one of them to take it off first.").arg(panel.actionName(action)).arg(count), true)
                return
            }
            panel.keyMap = backend.keyRebind(panel.keyMap, action, key)
            const now = count ? qsTr("%1 now does %2 too.").arg(label).arg(panel.actionName(action))
                              : qsTr("%1 is now %2.").arg(panel.actionName(action)).arg(label)
            panel.say(others.length ? qsTr("%1 It no longer does %2.").arg(now).arg(others.map(panel.actionName).join(", ")) : now, false)
        }
        function onCancelled() { panel.waitingFor = "" }
    }

    // The list at the left (it scrolls with the panel), the controller and the words beside it (they stay in view)
    Item {
        id: pane
        width: parent.width
        height: Math.max(list.implicitHeight, panel.viewHeight)

        Column {
            id: list
            width: panel.listW - (panel.wide ? 16 : 0)
            spacing: 0
            Repeater {
                model: panel.groups
                delegate: Column {
                    id: group
                    required property var modelData
                    required property int index
                    width: list.width
                    spacing: 4
                    // the part's name in small capitals, a rule after it
                    Item {
                        width: parent.width; height: group.index === 0 ? 30 : 44
                        Text {
                            id: head
                            x: 18; anchors.bottom: parent.bottom; anchors.bottomMargin: 8
                            text: group.modelData.name
                            color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(12); font.weight: Theme.wt(Font.Bold); font.letterSpacing: 1.2
                        }
                        Rectangle { anchors.left: head.right; anchors.leftMargin: 12; anchors.right: parent.right; anchors.rightMargin: 6
                                    anchors.verticalCenter: head.verticalCenter; height: 1; color: Theme.c("#232326") }
                    }
                    Repeater {
                        model: group.modelData.acts
                        delegate: BindRow {
                            required property string modelData
                            width: list.width
                            action: modelData
                            label: panel.rowName(modelData)
                            waiting: panel.waitingFor === modelData
                            prompt: panel.padTab ? qsTr("Press a button…") : qsTr("Press a key…")
                            chips: panel.chipsOf(modelData)
                            empty: panel.padTab ? qsTr("No button") : qsTr("No key")
                            onPicked: panel.start(panel.padTab ? "pad" : "key", modelData)
                        }
                    }
                }
            }
            Item { width: 1; height: 8 }
        }

        // beside it: what is chosen, on the controller and in words
        Item {
            id: side
            visible: panel.wide
            x: panel.listW + 20
            y: panel.scrollY
            width: parent.width - x
            height: panel.viewHeight
            Rectangle { x: -18; y: 8; width: 1; height: parent.height - 16; color: Theme.c("#232326") }

            // which controller is connected (Button bindings)
            Row {
                visible: panel.padTab
                anchors.top: parent.top; anchors.topMargin: 4; anchors.horizontalCenter: parent.horizontalCenter
                spacing: 8
                Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter
                            color: controls.pads.length ? Theme.c("#2f9e5a") : Theme.c("#6e6e76") }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, side.width - 40); elide: Text.ElideRight
                    text: controls.pads.length ? controls.pads.join(", ") : qsTr("No controller connected")
                    color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13)
                }
            }

            Column {
                id: sideCol
                anchors.centerIn: parent
                anchors.verticalCenterOffset: extra.visible ? -20 : 0
                width: parent.width - 20
                spacing: 6
                ControllerTest {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(parent.width, 460, Math.max(120, (side.height - 190) * 600 / 400))
                    height: width * 400 / 600
                    kind: panel.padKind
                    d: panel.lit
                }
                Item { width: 1; height: 8 }
                Text {
                    width: parent.width; horizontalAlignment: Text.AlignHCenter
                    text: panel.fullNames[panel.cur] || ""
                    color: Theme.c("#f4f4f5"); font.family: Theme.family; font.pixelSize: Theme.px(20); font.weight: Theme.wt(Font.Bold)
                }
                Text {
                    width: parent.width; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    readonly property bool waiting: panel.waitingFor !== ""
                    text: waiting ? (panel.padTab ? qsTr("Press the button on your controller now.\nEsc cancels.") : qsTr("Press a key or a mouse button now.\nEsc cancels."))
                        : panel.note !== "" ? panel.note
                        : panel.padTab ? qsTr("Choose it, then press the button that should do this.\nThe picture shows the button that does it now.")
                                       : qsTr("Choose it to add a key: an action can have up to %1.\nChoosing a key it already has takes that key off.").arg(backend.keyMaxPerAction())
                    color: waiting ? Theme.c("#ffb3b8") : panel.note !== "" && panel.noteBad ? Theme.c("#ff8a8f") : panel.note !== "" ? Theme.c("#c8c8cc") : Theme.c("#8a8a92")
                    font.family: Theme.family; font.pixelSize: Theme.px(14); lineHeight: 1.25
                }
            }

            // what belongs to this page but is not a binding: the controller's tuning; a game's way back to the shelf's set
            Grid {
                id: extra
                columns: (tuneButton.visible ? tuneButton.width : 0) + (shelfButton.visible ? shelfButton.width : 0) + 10 > parent.width ? 1 : 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.padTab || (panel.forGame && panel.saved.own === true)
                anchors.bottom: parent.bottom; anchors.bottomMargin: 6; anchors.horizontalCenter: parent.horizontalCenter
                spacing: 10
                PanelButton { id: tuneButton; visible: panel.padTab; label: panel.forGame ? qsTr("Controller tuning for this game…") : qsTr("Controller tuning…"); onClicked: panel.openTuning() }
                PanelButton { id: shelfButton; visible: panel.forGame && panel.saved.own === true; label: qsTr("Use the shelf's controls"); onClicked: panel.useShelf() }
            }
        }
    }

    // a narrow window has no room beside the list: what happened is said under it
    PanelNote {
        visible: !panel.wide && panel.note !== ""
        width: parent.width
        text: panel.note
        failed: panel.noteBad
    }

    // The bar under both, as in the pause menu: Back at the left; Reset, Cancel and Apply at the right. Closing with changes
    // left turns it into a question: Discard, Keep editing, Apply and close.
    footer: [
        Item {
            width: parent ? parent.width : 0
            height: 40
            Row {
                anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
                spacing: 14
                PanelButton { visible: !panel.askClose; label: qsTr("Back"); onClicked: panel.requestClose() }
                Row {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8
                    Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter
                                color: panel.askClose || panel.pending ? Theme.c("#f0b429") : Theme.c("#2f9e5a") }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: panel.askClose ? qsTr("Apply your changes before closing?")
                            : panel.pending ? qsTr("Changes not applied yet")
                            : panel.forGame ? (panel.saved.own ? qsTr("Its own controls are saved.") : qsTr("Uses the shelf's controls."))
                            : qsTr("All changes applied.")
                        color: panel.askClose ? Theme.c("#ececee") : panel.pending ? Theme.c("#f0b429") : Theme.c("#8a8a92")
                        font.family: Theme.family; font.pixelSize: Theme.px(14)
                        font.weight: panel.askClose ? Font.DemiBold : Font.Normal
                    }
                }
            }
            Row {
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                PanelButton { visible: !panel.askClose; label: qsTr("Reset to defaults"); enabled_: panel.padTab ? panel.cm.padCustom : panel.cm.keysCustom; onClicked: panel.reset() }
                PanelButton { visible: !panel.askClose; label: qsTr("Cancel changes"); enabled_: panel.pending; onClicked: panel.discard() }
                PanelButton { visible: !panel.askClose; label: qsTr("Apply"); primary: panel.pending; enabled_: panel.pending; onClicked: panel.apply() }
                PanelButton { visible: panel.askClose; label: qsTr("Discard changes"); onClicked: { panel.discard(); panel.done() } }
                PanelButton { visible: panel.askClose; label: qsTr("Keep editing"); onClicked: panel.askClose = false }
                PanelButton { visible: panel.askClose; label: qsTr("Apply and close"); primary: true; onClicked: if (panel.apply()) panel.done() }
            }
        }
    ]

    // One action: its name at the left, what does it after it (a button's name, or key caps). Click to change. The one the
    // pointer or the controller's ring is on is the chosen one: a red mark at its left, and the picture shows it.
    component BindRow: Rectangle {
        id: row
        property string action
        property string label
        property bool waiting: false
        property string prompt
        property var chips: []
        property string empty
        readonly property bool chosen: panel.cur === action
        readonly property bool ringed: panel.navTarget === m
        onRingedChanged: if (ringed) panel.cur = action
        signal picked()

        height: 42; radius: 10
        color: waiting ? Theme.c("#2a1214") : chosen ? Theme.c("#202024") : "transparent"
        Behavior on color { ColorAnimation { duration: 90 } }
        Rectangle { visible: row.chosen; x: 0; y: 9; width: 4; height: parent.height - 18; radius: 2; color: Theme.c("#dc1f26") }

        Text {
            x: 18; anchors.verticalCenter: parent.verticalCenter
            width: parent.width * 0.40 - 26
            elide: Text.ElideRight
            text: row.label
            color: row.chosen ? Theme.c("#ffffff") : Theme.c("#d4d4d8"); font.family: Theme.family; font.pixelSize: Theme.px(17); font.weight: Theme.wt(Font.Medium)
        }

        Row {
            x: Math.round(parent.width * 0.40); anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            // waiting: one pulsing cap that asks for the press
            Rectangle {
                visible: row.waiting
                anchors.verticalCenter: parent.verticalCenter
                height: 30; radius: 7; width: askText.implicitWidth + 24
                color: Theme.c("#3a1216"); border.color: Theme.c("#dc1f26"); border.width: 1.5
                Text { id: askText; anchors.centerIn: parent; text: row.prompt
                       color: Theme.c("#ffb3b8"); font.family: Theme.family; font.pixelSize: Theme.px(14); font.weight: Theme.wt(Font.DemiBold) }
                SequentialAnimation on opacity {
                    running: row.waiting; loops: Animation.Infinite
                    NumberAnimation { to: 0.6; duration: 520; easing.type: Easing.InOutSine }
                    NumberAnimation { to: 1.0; duration: 520; easing.type: Easing.InOutSine }
                }
            }
            Text {
                visible: !row.waiting && row.chips.length === 0
                anchors.verticalCenter: parent.verticalCenter
                text: row.empty
                color: Theme.c("#ff8a8f"); font.family: Theme.family; font.pixelSize: Theme.px(14); font.italic: true
            }
            Repeater {
                model: row.waiting ? [] : row.chips
                delegate: Rectangle {
                    required property string modelData
                    anchors.verticalCenter: parent.verticalCenter
                    height: 30; radius: 7
                    width: Math.max(32, chipText.implicitWidth + 22)
                    color: Theme.c("#1b1b1e")
                    border.color: row.chosen ? Theme.c("#5a5a62") : Theme.c("#3a3a40"); border.width: 1
                    Text { id: chipText; anchors.centerIn: parent
                           text: modelData; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(14); font.weight: Theme.wt(Font.DemiBold) }
                }
            }
        }

        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onContainsMouseChanged: if (containsMouse && panel.waitingFor === "") panel.cur = row.action
                    onClicked: row.picked() }
    }
}
