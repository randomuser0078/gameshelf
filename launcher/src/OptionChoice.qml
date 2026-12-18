import QtQuick

import GameShelfTheme
// One choice in an Options group: a card with a radio mark, a name and a line of explanation. The chosen one is
// outlined in red; one that can't be used here is greyed out (with why, in `detail`).
Rectangle {
    id: c
    property string label
    property string detail
    property string badge          // a short tag after the name, e.g. "Recommended"
    property bool chosen: false
    property bool available: true
    signal picked()

    width: parent ? parent.width : 0
    height: col.implicitHeight + 30
    radius: 12
    opacity: available ? 1 : 0.4
    color: chosen ? Theme.c("#1f1416") : (m.containsMouse && available ? Theme.c("#1e1e22") : Theme.c("#19191c"))
    border.color: chosen ? Theme.c("#dc1f26") : (m.containsMouse && available ? Theme.c("#34343a") : Theme.c("#26262a"))
    border.width: chosen ? 1.5 : 1
    Behavior on color { ColorAnimation { duration: 120 } }
    Behavior on border.color { ColorAnimation { duration: 120 } }

    Rectangle {   // the radio mark
        id: dot
        x: 18; y: 17
        width: 20; height: 20; radius: 10
        color: "transparent"
        border.color: c.chosen ? Theme.c("#dc1f26") : Theme.c("#55555c"); border.width: 2
        Rectangle { anchors.centerIn: parent; width: 10; height: 10; radius: 5; color: Theme.c("#dc1f26"); visible: c.chosen }
    }
    Column {
        id: col
        anchors.left: dot.right; anchors.leftMargin: 14; anchors.right: parent.right; anchors.rightMargin: 18
        y: 15
        spacing: 4
        Row {
            spacing: 10
            Text { text: c.label; color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 17; font.weight: Font.DemiBold }
            Rectangle {
                visible: c.badge !== ""
                anchors.verticalCenter: parent.verticalCenter
                width: badgeText.implicitWidth + 14; height: 20; radius: 10
                color: Theme.c("#26262a")
                Text { id: badgeText; anchors.centerIn: parent; text: c.badge; color: Theme.c("#a8a8b0")
                       font.family: "Noto Sans"; font.pixelSize: 12; font.weight: Font.Bold }
            }
        }
        Text { width: parent.width; text: c.detail; wrapMode: Text.WordWrap; color: Theme.c("#9a9aa2")
               font.family: "Noto Sans"; font.pixelSize: 14; lineHeight: 1.2 }
    }
    MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; enabled: c.available
                cursorShape: c.available ? Qt.PointingHandCursor : Qt.ArrowCursor; onClicked: c.picked() }
}
