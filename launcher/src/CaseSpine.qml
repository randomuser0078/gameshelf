import QtQuick

// The spine of a red Switch 2 case, drawn at full size (144x820); the shelf
// scales it down. The name reads top to bottom, like a real spine. The
// plastic itself is rendered in Blender (tools/case-skin.py), lit like the room.
Item {
    id: spine
    property var game
    property bool adder: false
    width: 144
    height: 820

    Image {
        anchors.fill: parent
        source: "generated/case-spine.png"
        smooth: true
        mipmap: true
    }


    // The name, turned to read down the spine.
    Item {
        id: titleArea
        x: 0; y: 48
        width: spine.width
        height: spine.height - 48 - 40   // from under the top edge (the console mark that sat there is gone, 2026-12-18) down to the foot

        Item {
            anchors.centerIn: parent
            width: titleArea.height - 24
            height: titleArea.width - 22
            rotation: 90

            Column {
                anchors.centerIn: parent
                width: parent.width
                spacing: 0
                Text {
                    visible: text !== ""
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    text: game ? game.spineTop : ""
                    color: "white"
                    opacity: 0.92
                    font.family: "Noto Sans"
                    font.pixelSize: 30
                    font.weight: Font.ExtraBold
                    font.letterSpacing: 2
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 18
                }
                Text {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    text: game ? game.spineTitle : ""
                    color: "white"
                    font.family: "Noto Sans"
                    font.pixelSize: game && game.spineTop !== "" ? 72 : 86
                    font.weight: Font.Black
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 36
                    style: Text.Raised
                    styleColor: "#55000000"
                }
            }
        }
    }
}
