import QtQuick

// A look's button hints: each is a button too. plain (Clean): the button's name bold in the line, no plates.
Row {
    id: row
    property var base
    property bool plain: false
    property color ink: "white"
    property color muted: ink
    property color plate: "white"
    property color plateInk: "#111214"
    property real size: 23
    spacing: plain ? 30 : 26
    Repeater {
        model: row.base ? row.base.hints : []
        Item {
            id: hint
            required property var modelData
            readonly property bool arrows: modelData.cap === "<>" || modelData.cap === ">"
            width: line.implicitWidth; height: 44
            opacity: mouse.containsMouse ? 1 : 0.94
            Row {
                id: line
                spacing: 10
                anchors.verticalCenter: parent.verticalCenter
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: row.plain ? (hint.arrows ? tri.width : cap.implicitWidth) : Math.max(36, (hint.arrows ? tri.width : cap.implicitWidth) + 20)
                    height: 36; radius: 18
                    color: row.plain ? "transparent" : row.plate
                    Text {
                        id: cap
                        visible: !hint.arrows
                        anchors.centerIn: parent
                        text: hint.modelData.cap; color: row.plain ? row.ink : row.plateInk
                        font.family: row.base.family; font.pixelSize: row.plain ? row.size : 19; font.weight: row.plain ? Font.Medium : Font.DemiBold
                    }
                    Row {
                        id: tri
                        visible: hint.arrows
                        anchors.centerIn: parent
                        spacing: 7
                        Repeater {
                            model: hint.modelData.cap === "<>" ? [180, 0] : hint.arrows ? [0] : []
                            Canvas {
                                required property real modelData
                                width: 12; height: 14; rotation: modelData
                                property color c: row.plain ? row.ink : row.plateInk
                                onCChanged: requestPaint()
                                onPaint: { const x = getContext("2d"); x.reset(); x.fillStyle = c; x.beginPath(); x.moveTo(1, 0); x.lineTo(12, 7); x.lineTo(1, 14); x.closePath(); x.fill() }
                            }
                        }
                    }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: hint.modelData.text
                    color: mouse.containsMouse ? row.ink : row.muted
                    font.family: row.base.family; font.pixelSize: row.size
                }
            }
            MouseArea { id: mouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: hint.modelData.run() }
        }
    }
}
