import QtQuick

// A look's corner: the time. The controllers and Add controller stand beside it (Main.qml's ControllerBar).
Row {
    id: row
    property var base
    property color ink: "white"
    property color muted: ink
    property real size: 25
    readonly property bool twelve: Qt.locale().timeFormat(Locale.ShortFormat).toLowerCase().indexOf("a") >= 0
    property date now: new Date()
    Timer { interval: 5000; running: row.visible; repeat: true; triggeredOnStart: true; onTriggered: row.now = new Date() }
    Text {
        height: 44; verticalAlignment: Text.AlignVCenter
        text: Qt.formatTime(row.now, row.twelve ? "h:mm AP" : "HH:mm")
        color: row.ink
        font.family: row.base.family; font.pixelSize: row.size; font.weight: Font.Medium
    }
}
