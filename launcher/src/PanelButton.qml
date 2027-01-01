import QtQuick

import GameShelfTheme
// A button in a PanelFrame. primary: solid red (the main action); otherwise a quiet outlined one. on: shown pressed
// (a toggle that is active). enabled_: greyed out and not clickable when false.
Rectangle {
    id: b
    property string label
    property bool primary: false
    property bool on: false
    property bool enabled_: true
    signal clicked()

    readonly property bool strong: primary || on
    width: t.implicitWidth + 32; height: 38; radius: 10
    opacity: enabled_ ? 1 : 0.4
    color: strong ? (m.pressed ? Theme.c("#c4000f") : m.containsMouse && enabled_ ? Theme.c("#ff1f2d") : Theme.c("#dc1f26"))
                  : (m.pressed ? Theme.c("#2c2c31") : m.containsMouse && enabled_ ? Theme.c("#232327") : Theme.c("#1b1b1e"))
    border.color: strong ? "transparent" : (m.containsMouse && enabled_ ? Theme.c("#3e3e45") : Theme.c("#2e2e33")); border.width: 1
    Behavior on color { ColorAnimation { duration: 110 } }
    Text { id: t; anchors.centerIn: parent; text: b.label; color: b.strong ? Theme.written : Theme.c("#e4e4e7")
           font.family: Theme.family; font.pixelSize: Theme.px(14); font.weight: Theme.wt(Font.DemiBold) }
    MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; enabled: b.enabled_; cursorShape: Qt.PointingHandCursor; onClicked: b.clicked() }
}
