import QtQuick

import GameShelfTheme
// A one-line result in a PanelFrame ("Picture changed.", or why something failed): a tinted bar with a dot.
Rectangle {
    id: n
    property string text
    property bool failed: false
    readonly property color tone: failed ? Theme.warn("#ff4d58") : Theme.c("#3ccf7a")
    visible: text !== ""
    width: parent ? parent.width : 0
    height: noteText.implicitHeight + 22
    radius: 10
    color: Qt.rgba(tone.r, tone.g, tone.b, 0.10)
    border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.35); border.width: 1
    Rectangle { x: 16; y: 16; width: 8; height: 8; radius: 4; color: n.tone }
    Text {
        id: noteText
        x: 36; y: 11; width: parent.width - 52
        wrapMode: Text.WordWrap
        text: n.text
        color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(14)
    }
}
