import QtQuick

// The picture on the rendered TV's screen: the screenshot and name of the game
// under the pointer (or the one off the shelf). With nothing picked the screen
// shows through as it was rendered: off, dark and reflecting the room.
Item {
    id: tv
    property var games: []
    property int shownIndex: -1
    property bool caseOut: false
    property string status: ""

    clip: true

    Repeater {
        model: tv.games
        Item {
            id: layer
            anchors.fill: parent
            readonly property bool active: index === tv.shownIndex
            opacity: active ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 380; easing.type: Easing.InOutQuad } }

            Rectangle { anchors.fill: parent; color: "black" }

            // The shown one drifts in slowly so the screen feels alive.
            Image {
                anchors.fill: parent
                source: modelData.screenshot
                fillMode: Image.PreserveAspectCrop
                sourceSize.width: 1920
                asynchronous: true
                smooth: true
                transformOrigin: Item.Center
                SequentialAnimation on scale {
                    running: layer.active
                    loops: Animation.Infinite
                    NumberAnimation { from: 1.0; to: 1.07; duration: 14000; easing.type: Easing.InOutSine }
                    NumberAnimation { from: 1.07; to: 1.0; duration: 14000; easing.type: Easing.InOutSine }
                }
            }

            // Name across the bottom.
            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: parent.height * 0.42
                gradient: Gradient {
                    GradientStop { position: 0.0; color: "#00000000" }
                    GradientStop { position: 1.0; color: "#c8000000" }
                }
            }
            Column {
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.leftMargin: tv.width * 0.045
                anchors.bottomMargin: tv.height * 0.075
                spacing: 4
                Text {
                    text: modelData.title
                    color: "white"
                    font.family: "Noto Sans"
                    font.pixelSize: Math.round(tv.height * 0.1)
                    font.weight: Font.Black
                }
                Text {
                    text: tv.status !== "" && tv.caseOut ? tv.status
                          : tv.caseOut ? qsTr("Ready to play")
                          : qsTr("Click or press Enter to take it off the shelf")
                    color: "#e6e6e6"
                    font.family: "Noto Sans"
                    font.pixelSize: Math.round(tv.height * 0.046)
                    font.weight: Font.Medium
                }
            }
        }
    }

    // The glass: a faint reflection of the room's daylight over the picture,
    // fading in with it so the screen still reads as glass.
    Rectangle {
        anchors.fill: parent
        opacity: tv.shownIndex >= 0 ? 0.10 : 0
        Behavior on opacity { NumberAnimation { duration: 380 } }
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.0; color: "#ffffff" }
            GradientStop { position: 0.35; color: "#00ffffff" }
        }
    }
}
