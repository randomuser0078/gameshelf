import QtQuick

import GameShelfTheme
// Players (2026-12-28): which controller is Player 1 to 4, for every game: the same four seats the pause menu's Players page
// shows (controls.seats, the runtime's own seat rules). A controller moves up or down a seat (controls.swapSeats); the order
// is saved at once (Main keeps controls.seatIds in games.json "players", every game gets it at Play as players=).
PanelFrame {
    id: panel
    signal openPairing()
    title: qsTr("Players")
    subtitle: qsTr("Which controller is which player, for every game. Move a controller up or down to change its player number.")
    maxWidth: 900
    icon: "men"

    readonly property var seats: controls.seats || []
    readonly property int connected: seats.filter(s => s && !s.empty).length
    readonly property bool joycons: seats.some(s => s && !s.empty && String(s.kind || "").startsWith("joycon"))
    readonly property bool paired: seats.some(s => s && (s.kind === "joycon-pair" || s.kind === "joycon2-pair"))
    // a move that would leave Player 1 empty is not offered: a game moves a controller up to Player 1 by itself
    function canSwap(a, b) {
        if (a < 0 || b < 0 || a > 3 || b > 3) return false
        const e = seats.map(s => !s || s.empty), t = e[a]; e[a] = e[b]; e[b] = t
        return !(e[0] && e.some(x => !x))
    }

    PanelNote {
        visible: panel.connected === 0
        width: parent.width
        failed: true
        text: qsTr("No controller is connected. Turn one on or plug it in; Add controller pairs a new one. The keyboard always plays.")
    }

    Repeater {
        model: 4
        delegate: Rectangle {
            id: rowItem
            required property int index
            readonly property var seat: panel.seats[index] || ({ empty: true })
            width: parent ? parent.width : 0; height: 76; radius: 12
            color: seat.empty ? "transparent" : Theme.c("#19191c")
            border.color: seat.empty ? Theme.c("#222226") : Theme.c("#2e2e33"); border.width: 1

            // the player's number
            Rectangle {
                x: 18; anchors.verticalCenter: parent.verticalCenter
                width: 40; height: 40; radius: 20
                color: rowItem.seat.empty ? "transparent" : Theme.c("#dc1f26")
                border.color: rowItem.seat.empty ? Theme.c("#3a3a40") : "transparent"; border.width: 1
                Text { anchors.centerIn: parent; text: rowItem.index + 1
                       color: rowItem.seat.empty ? Theme.c("#6e6e76") : Theme.written; font.family: Theme.family; font.pixelSize: Theme.px(18); font.weight: Theme.wt(Font.Bold) }
            }
            ControllerTest {
                visible: !rowItem.seat.empty
                x: 76; anchors.verticalCenter: parent.verticalCenter
                width: 72; height: 48
                compact: true
                kind: rowItem.seat.kind || "gamepad"
            }
            Column {
                x: rowItem.seat.empty ? 76 : 164; anchors.verticalCenter: parent.verticalCenter
                width: parent.width - x - moves.width - 34
                spacing: 2
                Text {
                    width: parent.width; elide: Text.ElideRight
                    text: rowItem.seat.empty ? qsTr("Player %1: nobody yet").arg(rowItem.index + 1) : rowItem.seat.name || qsTr("Controller")
                    color: rowItem.seat.empty ? Theme.c("#6e6e76") : Theme.c("#f4f4f5"); font.family: Theme.family; font.pixelSize: Theme.px(17)
                    font.weight: rowItem.seat.empty ? Font.Normal : Font.DemiBold
                }
                Text {
                    visible: !rowItem.seat.empty
                    width: parent.width; elide: Text.ElideRight
                    text: qsTr("Player %1").arg(rowItem.index + 1)
                          + (rowItem.seat.percent >= 0 ? (rowItem.seat.charging ? qsTr(" · battery %1%, charging").arg(rowItem.seat.percent)
                                                          : rowItem.seat.batteryLow ? qsTr(" · battery low, %1%").arg(rowItem.seat.percent)
                                                          : qsTr(" · battery %1%").arg(rowItem.seat.percent))
                             : rowItem.seat.battery === "wired" ? qsTr(" · cable")
                             : rowItem.seat.batteryLow ? qsTr(" · battery low")
                             : rowItem.seat.battery ? qsTr(" · wireless") : "")
                    color: rowItem.seat.batteryLow ? Theme.c("#f0b429") : Theme.c("#8a8a92")
                    font.family: Theme.family; font.pixelSize: Theme.px(14)
                }
            }
            Row {
                id: moves
                visible: !rowItem.seat.empty
                anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                PanelButton { label: qsTr("Move up"); enabled_: panel.canSwap(rowItem.index, rowItem.index - 1)
                              onClicked: controls.swapSeats(rowItem.index, rowItem.index - 1) }
                PanelButton { label: qsTr("Move down"); enabled_: panel.canSwap(rowItem.index, rowItem.index + 1)
                              onClicked: controls.swapSeats(rowItem.index, rowItem.index + 1) }
            }
        }
    }

    Row {
        spacing: 10
        topPadding: 6
        PanelButton { label: qsTr("Add controller…"); onClicked: panel.openPairing() }
        // a Joy-Con pair plays as one controller; separated, each Joy-Con is its own player held sideways
        PanelButton { visible: panel.joycons && panel.paired; label: qsTr("Separate Joy-Cons"); onClicked: backend.setOption("joycons", "separate") }
        PanelButton { visible: panel.joycons && !panel.paired && backend.options.joycons === "separate"; label: qsTr("Combine Joy-Cons"); onClicked: backend.setOption("joycons", "pair") }
    }

    footer: [
        Item {
            width: parent ? parent.width : 0
            height: 40
            Row {
                anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
                spacing: 14
                PanelButton { label: qsTr("Back"); onClicked: panel.closed() }
                Row {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8
                    Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter; color: Theme.c("#2f9e5a") }
                    Text { anchors.verticalCenter: parent.verticalCenter
                           text: qsTr("Saved automatically. Games seat the controllers this way the next time they start.")
                           color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(14) }
                }
            }
        }
    ]
}
