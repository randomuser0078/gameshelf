import QtQuick

// Clean: one edge. The names stand on one side of it, the game itself on the other. White paper in Light Mode, black in Dark Mode.
LookBase {
    id: look
    family: "Geist"
    readonly property color paper: light ? "#f7f7f8" : "#111113"
    readonly property color ink: light ? "#121214" : "#f5f5f6"
    readonly property color muted: light ? "#6d6d75" : "#96969f"
    property real ins: inside ? 1 : 0
    Behavior on ins { NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }
    property real actPos: act
    Behavior on actPos { NumberAnimation { duration: 340; easing.type: Easing.OutCubic } }
    function place(o) { const a = Math.abs(o), f = o > 0 ? 172 : 122, y = a < 1 ? a * f : f + (a - 1) * 75; return o < 0 ? -y : y }

    Rectangle { x: look.eL; y: look.eT; width: look.vw; height: look.vh; color: look.paper }
    Item {   // the game's window, which grows to the whole screen when it starts
        id: frame
        readonly property real g: look.launch
        x: 960 + (look.eL - 960) * g; y: look.eT + 48 * (1 - g)
        width: look.vw / 2 - 48 + (look.vw / 2 + 48) * g; height: look.vh - 96 * (1 - g)
        clip: true
        Rectangle { anchors.fill: parent; color: "#1c1d21" }
        Repeater {
            model: look.count
            Item {
                id: pic
                required property int index
                readonly property real o: look.off(index)
                x: (frame.width - width) / 2; y: (frame.height - height) / 2 + Math.max(-1.6, Math.min(1.6, o)) * (frame.height + 20)
                width: look.vw; height: look.vh
                visible: Math.abs(o) < 1
                Rectangle { anchors.fill: parent; gradient: Gradient { GradientStop { position: 0; color: "#3a3e48" } GradientStop { position: 1; color: "#15161a" } } }
                Image { anchors.fill: parent; source: look.shot(pic.index); sourceSize.width: 1920; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
            }
        }
        Rectangle {   // a shade for what is written on the picture
            anchors.fill: parent; opacity: 1 - frame.g
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: "#bd000000" }
                GradientStop { position: 0.36; color: "#7a000000" }
                GradientStop { position: 0.66; color: "#00000000" }
            }
        }
        Rectangle {   // its round corners, cut out of the paper
            readonly property real r: 28 * (1 - frame.g)
            anchors.fill: parent; anchors.margins: -60
            radius: r + 60; color: "transparent"; border.color: look.paper; border.width: 60
            visible: frame.g < 1
        }
    }
    Repeater {
        model: look.inside ? look.actions.length : look.count
        Item {
            id: row
            required property int index
            readonly property real o: look.inside ? index - look.actPos : look.off(index)
            readonly property bool chosen: look.inside ? look.act === index : look.sel === index
            readonly property real w: Math.max(0, 1 - Math.abs(o))
            readonly property real yy: 540 + look.place(o)
            y: yy
            opacity: Math.max(0, 1 - Math.abs(o) * 0.07) * Math.max(0, Math.min(1, Math.min(yy - look.eT - 118, look.eB - 112 - yy) / 24)) * Math.max(0, 1 - look.launch * 5)
            visible: opacity > 0.01 && Math.abs(o) < 4.6 + (look.vh - 1080) / 150
            Text {
                id: label
                x: 908 - width; y: -height / 2
                width: 908 - look.eL - 56
                horizontalAlignment: Text.AlignRight
                transformOrigin: Item.Right
                scale: 0.44 + 0.56 * row.w
                text: look.inside ? look.actions[row.index].label : look.name(row.index)
                color: look.mix(look.muted, look.ink, row.w)
                font.family: look.family; font.pixelSize: 80; font.weight: Font.Medium; font.letterSpacing: -2.4
                fontSizeMode: Text.HorizontalFit; minimumPixelSize: 40; elide: Text.ElideRight
            }
            Text {
                x: 906 - width; y: 62; width: 850; horizontalAlignment: Text.AlignRight
                visible: row.chosen; opacity: Math.max(0, row.w * 2 - 1)
                text: look.inside ? look.actions[row.index].note : look.meta(row.index); elide: Text.ElideRight
                color: look.muted; font.family: look.family; font.pixelSize: 28
            }
            Row {
                x: 1012; anchors.verticalCenter: parent.top
                spacing: 24
                visible: row.chosen; opacity: Math.max(0, row.w * 2 - 1)
                LookIcon { anchors.verticalCenter: parent.verticalCenter; size: 54; name: look.inside ? look.actions[row.index].icon : row.index >= look.games ? "add" : "play" }
                Text { anchors.verticalCenter: parent.verticalCenter; visible: !look.inside; text: row.index >= look.games ? qsTr("Add") : qsTr("Play"); color: "white"
                       font.family: look.family; font.pixelSize: 62; font.weight: Font.Medium; font.letterSpacing: -1.2 }
            }
            MouseArea { x: look.eL; width: look.vw; y: row.chosen ? -60 : -37; height: row.chosen ? 160 : 74; cursorShape: Qt.PointingHandCursor
                        onClicked: { if (look.inside) { look.act = row.index; look.enter() } else if (row.chosen) look.enter(); else look.choose(row.index) } }
        }
    }
    LookStat { base: look; ink: look.ink; muted: look.muted; size: 27; x: look.eL + 64 + look.padW; y: look.eT + 48; opacity: (1 - look.launch) * (1 - look.ins); visible: opacity > 0 }
    Text { x: look.eL + 64 + look.padW; y: look.eT + 48; height: 44; verticalAlignment: Text.AlignVCenter; width: Math.max(0, 908 - x); elide: Text.ElideRight
           text: look.name(look.sel); opacity: look.ins * (1 - look.launch); color: look.ink; font.family: look.family; font.pixelSize: 27; font.weight: Font.Medium }
    LookHints { base: look; plain: true; ink: look.ink; muted: look.muted; size: 27; x: look.eL + 64; y: look.eB - 92; opacity: 1 - look.launch }
}
