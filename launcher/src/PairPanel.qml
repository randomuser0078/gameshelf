import QtQuick

import GameShelfTheme
// Add controller (2026-12-10): Bluetooth pairing (the bluetooth object, BlueZ). Searches while open; nearby controllers can be
// paired (pair + trust + connect in one go), known ones connected again or forgotten. How to put each kind into pairing mode
// is said first. A controller on a cable needs nothing here: it plays as soon as it is plugged in.
PanelFrame {
    id: panel
    title: qsTr("Add controller")
    subtitle: qsTr("Put the controller into pairing mode, then choose it below. A controller with a cable works as soon as you plug it in.")
    maxWidth: 820
    icon: "joy"

    onVisibleChanged: visible ? bluetooth.start() : bluetooth.stop()

    readonly property var nearby: bluetooth.devices.filter(d => !d.paired)
    // first the Switch 2's Joy-Cons: BlueZ holds no device of theirs, Game Shelf keeps its own list (backend.joy2Pads)
    readonly property var known: backend.joy2Pads.concat(bluetooth.devices.filter(d => d.paired))

    PanelNote { text: bluetooth.message; failed: bluetooth.messageBad }

    // how to get each one into pairing mode
    Rectangle {
        width: parent.width; height: hints.implicitHeight + 32; radius: 12
        color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        Column {
            id: hints
            x: 18; y: 16; width: parent.width - 36
            spacing: 8
            Repeater {
                model: [
                    [qsTr("Joy-Con"), qsTr("hold the small round sync button on the rail until the green lights run"), "joycon-pair"],
                    [qsTr("Switch 2 Joy-Con"), qsTr("press a button on it; the first time, hold its small round sync button until the lights run"), "joycon2-pair"],
                    [qsTr("Pro Controller"), qsTr("hold the sync button on the top, next to the USB port"), "pro"],
                    [qsTr("8BitDo"), qsTr("turn it on in Switch mode, then hold its pair button for 3 seconds"), "gamepad"],
                    [qsTr("Xbox"), qsTr("hold the pair button on the top until the Xbox button flashes fast"), "xbox"],
                    [qsTr("DualSense / DualShock"), qsTr("hold Create (Share) and the PS button until the light flashes"), "playstation"]
                ]
                Row {
                    required property var modelData
                    width: hints.width
                    spacing: 12
                    // each kind as the bindings page draws it (ControllerTest, compact)
                    ControllerTest { width: 42; height: 28; compact: true; kind: modelData[2]; anchors.verticalCenter: parent.verticalCenter }
                    Text { width: 190; text: modelData[0]; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(15); font.weight: Theme.wt(Font.DemiBold)
                           anchors.verticalCenter: parent.verticalCenter }
                    Text { width: parent.width - 256; text: modelData[1]; color: Theme.c("#a8a8b0"); wrapMode: Text.WordWrap
                           font.family: Theme.family; font.pixelSize: Theme.px(15); anchors.verticalCenter: parent.verticalCenter }
                }
            }
        }
    }

    PanelHeading {
        text: qsTr("Nearby")
        detail: bluetooth.searching ? qsTr("Looking…") : (bluetooth.available && !bluetooth.powered ? qsTr("Bluetooth is off") : "")
    }
    Rectangle {
        visible: panel.nearby.length === 0
        width: parent.width; height: 72; radius: 12
        color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        Text { anchors.centerIn: parent; width: parent.width - 40; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
               text: !bluetooth.available ? qsTr("No Bluetooth on this PC.")
                     : qsTr("No controller in pairing mode yet. It shows up here a few seconds after you hold its sync button.")
               color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(15) }
    }
    Repeater {
        model: panel.nearby
        DeviceRow { required property var modelData; dev: modelData }
    }

    PanelHeading {
        visible: panel.known.length > 0
        text: qsTr("Paired")
        detail: backend.joy2Pads.length > 0
                ? qsTr("They connect by themselves when you turn them on. If one has been used on a Switch since, hold its sync button, then press Pair (a Switch 2 Joy-Con: hold its sync button, nothing to press).")
                : qsTr("They connect by themselves when you turn them on. If one has been used on a Switch since, hold its sync button, then press Pair.")
    }
    Repeater {
        model: panel.known
        DeviceRow { required property var modelData; dev: modelData }
    }

    component DeviceRow: Rectangle {
        id: rowItem
        property var dev
        width: parent ? parent.width : 0; height: 64; radius: 12
        color: Theme.c("#19191c"); border.color: dev.busy ? Theme.c("#dc1f26") : Theme.c("#26262a"); border.width: 1
        // the controller as the bindings page draws it (ControllerTest, compact), by its kind
        ControllerTest {
            x: 14; anchors.verticalCenter: parent.verticalCenter
            width: 66; height: 44
            compact: true
            kind: rowItem.dev.kind
        }
        Column {
            x: 94; anchors.verticalCenter: parent.verticalCenter
            width: parent.width - 94 - buttons.width - 30
            spacing: 2
            Text { width: parent.width; elide: Text.ElideRight; text: rowItem.dev.name; color: Theme.c("#ececee")
                   font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
            Row {
                width: parent.width
                spacing: 8
                Text { id: stateText
                       text: rowItem.dev.busy ? qsTr("Working on it…")
                             : rowItem.dev.wantsPair ? qsTr("In pairing mode: press Pair to pair it again")
                             : rowItem.dev.connected && !!rowItem.dev.noDriver ? qsTr("Connected, but Linux has no driver for it: games can't see it")
                             : rowItem.dev.connected ? qsTr("Connected")
                             : rowItem.dev.joy2 ? qsTr("Paired, not connected: press a button on it")
                             : rowItem.dev.paired ? qsTr("Paired, not connected: turn it on, or Connect")
                             : qsTr("Ready to pair")
                       width: Math.min(implicitWidth, parent.width - (batt.visible ? 80 : 0)); elide: Text.ElideRight
                       color: rowItem.dev.connected ? (!!rowItem.dev.noDriver ? Theme.c("#f0b429") : Theme.c("#3ccf7a")) : Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13) }
                // a connected controller's battery (the kernel's percentage; Joy-Cons report it in steps)
                BatteryIcon { id: batt
                              visible: !rowItem.dev.busy && rowItem.dev.connected && !rowItem.dev.joy2 && rowItem.dev.battery >= 0
                              anchors.verticalCenter: stateText.verticalCenter
                              level: Math.max(0, rowItem.dev.battery); low: !!rowItem.dev.batteryLow; charging: !!rowItem.dev.charging }
                Text { visible: batt.visible; text: qsTr("%1%").arg(rowItem.dev.battery)
                       color: Theme.c("#a8a8b0"); font.family: Theme.family; font.pixelSize: Theme.px(13) }
            }
        }
        Row {
            id: buttons
            anchors.right: parent.right; anchors.rightMargin: 14; anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            PanelButton {
                visible: !rowItem.dev.paired || !!rowItem.dev.wantsPair
                label: qsTr("Pair"); primary: true; enabled_: !rowItem.dev.busy
                onClicked: rowItem.dev.paired ? bluetooth.repair(rowItem.dev.path) : bluetooth.pair(rowItem.dev.path)
            }
            PanelButton {
                visible: rowItem.dev.paired && !rowItem.dev.connected && !rowItem.dev.wantsPair && !rowItem.dev.joy2
                label: qsTr("Connect"); enabled_: !rowItem.dev.busy
                onClicked: bluetooth.connectDevice(rowItem.dev.path)
            }
            PanelButton {
                // a Switch 2 Joy-Con's pairing is in the Joy-Con: Forget takes it off this list, and only while it is not connected
                visible: rowItem.dev.paired && !(rowItem.dev.joy2 && rowItem.dev.connected)
                label: qsTr("Forget"); enabled_: !rowItem.dev.busy
                onClicked: rowItem.dev.joy2 ? backend.forgetJoy2(rowItem.dev.address) : bluetooth.forget(rowItem.dev.path)
            }
        }
    }
}
