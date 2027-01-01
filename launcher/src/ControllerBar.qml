import QtQuick

import GameShelfTheme
// The controllers, bottom left (2026-12-10): the connected ones only, as the players the games will see them as (controls.seats,
// the runtime's own seat rules), each drawn as the controller it is (ControllerTest, compact; 2026-12-11) with its player number,
// then "+ Add controller" (Bluetooth pairing, PairPanel). None connected: just Add controller. A controller on a cable just
// appears. Pointing at one names it; choosing it opens a small menu: Disconnect (Bluetooth), Controller tuning, Controller binds.
Rectangle {
    id: bar
    signal addClicked()
    signal playersClicked()
    signal tuneClicked(int seat)
    signal bindsClicked(int seat)
    property int menuSeat: -1     // the controller whose menu is open (-1: none)
    property real menuX: 0
    property string menuNote: ""   // why Disconnect did nothing
    property int hovered: -1
    property real hoveredX: 0
    property bool onTop: false    // in a look it stands at the top of the window: what opens, opens below it
    readonly property bool call: Theme.skin !== "" && connected === 0   // (a look, nobody connected) the button in the look's colour
    readonly property int connected: (controls.seats || []).filter(s => s && !s.empty).length

    readonly property real f: Theme.skin !== "" ? 0.8 : 1   // smaller in a look's corner than on the shelf
    width: row.implicitWidth + (f < 1 ? 10 : 16); height: Math.round(56 * f) - (f < 1 ? 1 : 0); radius: height / 2
    color: Theme.skin !== "" ? Theme.c("#1b1b1f") : Theme.c("#141416")
    opacity: Theme.skin !== "" ? 1 : menuSeat >= 0 ? 1 : area.containsMouse || addMouse.containsMouse || hovered >= 0 ? 0.97 : 0.85   // an open menu stays solid: the title showed through it (b33 test, 12-11)
    border.color: Theme.skin !== "" ? Theme.c("#4a4a52") : Theme.c("#2a2a2e"); border.width: 1

    Row {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        x: bar.f < 1 ? 5 : 8
        spacing: 4
        Repeater {
            model: 4
            Item {
                id: slot
                required property int index
                readonly property var seat: controls.seats[index] || ({empty: true})
                visible: !seat.empty
                width: 80 * bar.f; height: 44 * bar.f
                Rectangle {
                    anchors.fill: parent; radius: height / 2
                    color: slotMouse.containsMouse || bar.menuSeat === slot.index ? Theme.c("#232327") : "transparent"
                }
                ControllerTest {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 6 * bar.f
                    width: 50 * bar.f; height: 34 * bar.f
                    compact: true
                    kind: slot.seat.kind || "gamepad"
                }
                // the player number, a red dot when someone plays
                Rectangle {
                    x: 59 * bar.f; y: 4 * bar.f
                    width: bar.f < 1 ? 15 : 18; height: width; radius: width / 2
                    color: slot.seat.empty ? "transparent" : Theme.c("#dc1f26")
                    border.color: slot.seat.empty ? Theme.c("#44444a") : "transparent"; border.width: 1
                    Text { anchors.centerIn: parent; text: slot.index + 1
                           color: slot.seat.empty ? Theme.c("#6a6a72") : Theme.written
                           font.family: Theme.family; font.pixelSize: bar.f < 1 ? 10 : 11; font.weight: Font.Bold }
                }
                // its battery (a Bluetooth controller: the kernel's level; red when it is running out)
                BatteryIcon {
                    visible: !slot.seat.empty && slot.seat.level >= 0
                    x: 58 * bar.f; y: 28 * bar.f; width: bar.f < 1 ? 17 : 20; height: bar.f < 1 ? 8 : 10
                    level: slot.seat.level >= 0 ? slot.seat.level : 0
                    low: !!slot.seat.batteryLow
                    charging: !!slot.seat.charging
                }
                MouseArea { id: slotMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onContainsMouseChanged: {
                                if (containsMouse) { bar.hovered = slot.index; bar.hoveredX = slot.x }
                                else if (bar.hovered === slot.index) bar.hovered = -1
                            }
                            onClicked: {
                                bar.menuNote = ""
                                if (bar.menuSeat === slot.index) bar.menuSeat = -1
                                else { bar.menuSeat = slot.index; bar.menuX = slot.x }
                            } }
            }
        }
        Rectangle { visible: bar.connected > 0; width: 1; height: 30 * bar.f; color: Theme.c("#2a2a2e"); anchors.verticalCenter: parent.verticalCenter }
        Rectangle {
            id: add
            width: addRow.implicitWidth + 28 * bar.f; height: 44 * bar.f; radius: height / 2
            anchors.verticalCenter: parent.verticalCenter
            color: bar.call ? (addMouse.containsMouse ? Theme.c("#ff1f2d") : Theme.main) : addMouse.containsMouse ? Theme.c("#26262a") : "transparent"
            Behavior on color { ColorAnimation { duration: 120 } }
            Row {
                id: addRow
                anchors.centerIn: parent
                spacing: 8 * bar.f
                LookIcon { visible: Theme.skin !== ""; name: "pad"; size: 20; color: bar.call ? Theme.written : Theme.ink; anchors.verticalCenter: parent.verticalCenter }
                Rectangle {   // + in a ring
                    visible: Theme.skin === ""
                    width: 22; height: 22; radius: 11; color: "transparent"; border.color: Theme.c("#c8c8cc"); border.width: 1.5
                    anchors.verticalCenter: parent.verticalCenter
                    Text { anchors.centerIn: parent; text: "+"; color: Theme.c("#c8c8cc"); font.family: Theme.family; font.pixelSize: 16; font.weight: Font.Bold }
                }
                Text { text: Theme.skin !== "" && bar.connected > 2 ? qsTr("Add") : qsTr("Add controller"); color: bar.call ? Theme.written : Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: bar.f < 1 ? Theme.px(13) : 16
                       font.weight: Font.DemiBold; anchors.verticalCenter: parent.verticalCenter }
            }
            MouseArea { id: addMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: bar.addClicked() }
        }
    }
    MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton; z: -1 }

    onVisibleChanged: if (!visible) menuSeat = -1
    // a controller's menu, above the bar
    Rectangle {
        id: menu
        readonly property var seat: bar.menuSeat >= 0 ? (controls.seats[bar.menuSeat] || ({empty: true})) : ({empty: true})
        visible: bar.menuSeat >= 0 && !seat.empty
        onVisibleChanged: if (!visible && bar.menuSeat >= 0 && seat.empty) bar.menuSeat = -1   // it went away
        x: Math.max(0, bar.onTop ? Math.min(bar.menuX, bar.width - width) : 8 + bar.menuX - 8)
        y: bar.onTop ? bar.height + 10 : -height - 10
        width: 290; height: menuCol.implicitHeight + 24; radius: 14
        color: Theme.c("#1b1b1e"); border.color: Theme.c("#2e2e33"); border.width: 1
        Column {
            id: menuCol
            x: 12; y: 12
            width: parent.width - 24
            spacing: 4
            Text { width: parent.width; elide: Text.ElideRight; leftPadding: 10; bottomPadding: 6
                   text: qsTr("Player %1: %2").arg(bar.menuSeat + 1).arg(menu.seat.name || "")
                         + (menu.seat.percent >= 0 ? qsTr(" · %1%").arg(menu.seat.percent) : "")
                   color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: 13 }
            MenuItem {
                label: qsTr("Disconnect controller")
                enabledItem: !!menu.seat.address
                onPicked: {
                    if (bluetooth.disconnectAddress(menu.seat.address)) bar.menuSeat = -1
                    else bar.menuNote = qsTr("It is not connected over Bluetooth any more.")
                }
            }
            Text { visible: !menu.seat.address; width: parent.width; wrapMode: Text.WordWrap; leftPadding: 10; rightPadding: 6
                   text: String(menu.seat.kind || "").startsWith("joycon") ? qsTr("Turn the Joy-Cons off (hold their sync buttons) to disconnect them.")
                                                                         : qsTr("Connected by cable: unplug it to disconnect.")
                   color: Theme.c("#6a6a72"); font.family: Theme.family; font.pixelSize: 12 }
            // b33: a Joy-Con pair plays as one controller; separated, each Joy-Con is its own player held sideways (every Joy-Con, every game)
            MenuItem {
                visible: menu.seat.kind === "joycon-pair" || menu.seat.kind === "joycon2-pair"
                label: qsTr("Separate Joy-Cons")
                onPicked: { bar.menuSeat = -1; backend.setOption("joycons", "separate") }
            }
            MenuItem {
                visible: backend.options.joycons === "separate" && /^joycon2?-(left|right)$/.test(menu.seat.kind || "")   // (one alone with pairs on: nothing to join)
                label: qsTr("Combine Joy-Cons")
                onPicked: { bar.menuSeat = -1; backend.setOption("joycons", "pair") }
            }
            MenuItem { label: qsTr("Players"); onPicked: { bar.menuSeat = -1; bar.playersClicked() } }
            MenuItem { label: qsTr("Controller tuning"); onPicked: { const s = bar.menuSeat; bar.menuSeat = -1; bar.tuneClicked(s) } }
            MenuItem { label: qsTr("Controller binds"); onPicked: { const s = bar.menuSeat; bar.menuSeat = -1; bar.bindsClicked(s) } }
            Text { visible: bar.menuNote !== ""; width: parent.width; wrapMode: Text.WordWrap; leftPadding: 10
                   text: bar.menuNote; color: Theme.c("#ff6b74"); font.family: Theme.family; font.pixelSize: 12 }
        }
    }
    component MenuItem: Rectangle {
        id: mi
        property string label
        property bool enabledItem: true
        signal picked()
        width: menuCol.width; height: 40; radius: 10
        color: miMouse.containsMouse && enabledItem ? Theme.c("#2a2a2f") : "transparent"
        Text { anchors.verticalCenter: parent.verticalCenter; x: 10; text: mi.label
               color: mi.enabledItem ? Theme.c("#ececee") : Theme.c("#55555c"); font.family: Theme.family; font.pixelSize: 15; font.weight: Font.DemiBold }
        MouseArea { id: miMouse; anchors.fill: parent; hoverEnabled: true; enabled: mi.enabledItem
                    cursorShape: Qt.PointingHandCursor; onClicked: mi.picked() }
    }

    // which controller a player is, above the bar
    Rectangle {
        visible: bar.hovered >= 0 && bar.menuSeat < 0
        readonly property var seat: bar.hovered >= 0 ? (controls.seats[bar.hovered] || ({empty: true})) : ({empty: true})
        x: bar.onTop ? Math.min(8 + bar.hoveredX, bar.width - width) : 8 + bar.hoveredX
        y: bar.onTop ? bar.height + 10 : -height - 10
        width: tip.implicitWidth + 24; height: 34; radius: 10
        color: Theme.c("#1b1b1e"); border.color: Theme.c("#2e2e33"); border.width: 1
        Text {
            id: tip
            anchors.centerIn: parent
            text: parent.seat.empty ? qsTr("Player %1: nobody yet").arg(bar.hovered + 1)
                                    : qsTr("Player %1: %2").arg(bar.hovered + 1).arg(parent.seat.name)
                  + (parent.seat.empty ? ""
                     : parent.seat.percent >= 0 ? (parent.seat.charging ? qsTr(" (battery %1%, charging)").arg(parent.seat.percent)
                                                   : parent.seat.batteryLow ? qsTr(" (battery low, %1%)").arg(parent.seat.percent)
                                                   : qsTr(" (battery %1%)").arg(parent.seat.percent))
                     : parent.seat.battery === "wired" ? qsTr(" (cable)")
                     : parent.seat.batteryLow ? qsTr(" (battery low)") : "")
            color: Theme.c("#e4e4e7"); font.family: Theme.family; font.pixelSize: 14
        }
    }
}
