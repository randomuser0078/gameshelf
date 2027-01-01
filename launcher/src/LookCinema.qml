import QtQuick

// Cinema (2026-12-31): the game is the screen. Its name stands in the corner; the other games' small pictures and the button hints come
// while you choose and leave again when you stop. A game's options are one line of words under its name.
LookBase {
    id: look
    family: "Lexend"
    actionsAcross: true
    fades: true
    readonly property color ink: light ? "#121214" : "#ffffff"
    readonly property color muted: light ? "#3f3f46" : "#d9d9de"
    readonly property color ground: light ? "#fafafb" : "#08080a"
    property real ins: inside ? 1 : 0
    Behavior on ins { NumberAnimation { duration: 280; easing.type: Easing.OutCubic } }
    readonly property real gone: Math.min(1, launch * 1.6)     // a game starts: the words leave, its picture is the screen already
    readonly property real x0: eL + 104

    Rectangle { x: look.eL; y: look.eT; width: look.vw; height: look.vh; color: "#101114" }
    Repeater {   // the pictures pass by: the next one comes up over the last, which follows at half the speed
        model: look.count
        Item {
            id: pic
            required property int index
            readonly property real o: look.off(index)
            z: o
            x: look.eL; y: look.eT + (o > 0 ? o : o * 0.45) * look.vh; width: look.vw; height: look.vh
            visible: Math.abs(o) < 1
            Rectangle { anchors.fill: parent; gradient: Gradient { GradientStop { position: 0; color: look.light ? "#eceef2" : "#3a3e48" } GradientStop { position: 1; color: look.light ? "#c6cad3" : "#15161a" } } }
            Image { anchors.fill: parent; source: look.shot(pic.index); sourceSize.width: 1920; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
        }
    }
    Item {   // shades for what is written on the picture
        z: 100
        x: look.eL; y: look.eT; width: look.vw; height: look.vh
        opacity: 1 - look.gone
        Rectangle {
            anchors.bottom: parent.bottom; width: parent.width; height: 600
            gradient: Gradient {
                GradientStop { position: 0; color: look.fade(look.ground, 0) }
                GradientStop { position: 0.45; color: look.fade(look.ground, look.light ? 0.55 : 0.42) }
                GradientStop { position: 0.8; color: look.fade(look.ground, look.light ? 0.88 : 0.78) }
                GradientStop { position: 1; color: look.fade(look.ground, look.light ? 0.97 : 0.92) }
            }
        }
        Rectangle {
            width: parent.width; height: 200
            gradient: Gradient { GradientStop { position: 0; color: look.fade(look.ground, look.light ? 0.78 : 0.58) } GradientStop { position: 1; color: look.fade(look.ground, 0) } }
        }
    }
    Item {   // the name; it gives way while the pictures pass
        id: words
        z: 101
        readonly property real by: look.eB - 150 - 62 * look.ins
        readonly property real mv: look.pos - Math.round(look.pos)
        readonly property int at: look.entries.length === look.count ? look.entries[look.mod(Math.round(look.pos))] : look.sel
        opacity: (1 - look.gone) * Math.max(0, 1 - Math.abs(mv) * 3.2)
        Text {
            id: title
            x: look.x0 - 4; y: words.by - baselineOffset - words.mv * 90; width: look.vw - 260
            text: look.name(words.at); color: look.ink
            font.family: look.family; font.pixelSize: 88; font.weight: Font.DemiBold; font.letterSpacing: -2.2
            fontSizeMode: Text.HorizontalFit; minimumPixelSize: 48; elide: Text.ElideRight
        }
        Text {
            x: look.x0; y: words.by + 56 - baselineOffset - words.mv * 60; width: Math.min(implicitWidth, look.vw - 700)
            text: look.meta(words.at); color: look.muted; elide: Text.ElideRight; opacity: 1 - look.ins
            font.family: look.family; font.pixelSize: 27; font.weight: look.light ? Font.Medium : Font.Light
        }
        MouseArea { x: look.x0 - 20; y: words.by - 100; width: title.contentWidth + 60; height: 180; enabled: !look.inside; cursorShape: Qt.PointingHandCursor; onClicked: look.enter() }
    }
    Item {   // what else can be done with it
        z: 102
        opacity: look.ins * (1 - look.gone); visible: opacity > 0.01
        x: look.x0; y: look.eB - 140 + 18 * (1 - look.ins)
        Row {
            id: line
            spacing: 52
            scale: Math.min(1, (look.vw - 208) / Math.max(1, implicitWidth)); transformOrigin: Item.Left
            Repeater {
                model: look.actions
                Item {
                    id: word
                    required property var modelData
                    required property int index
                    readonly property bool on: look.act === index
                    width: wt.implicitWidth; height: 56
                    Text { id: wt; anchors.verticalCenter: parent.verticalCenter; text: word.modelData.label
                           color: word.on || wm.containsMouse ? look.ink : look.muted; opacity: word.on ? 1 : 0.86
                           font.family: look.family; font.pixelSize: 33; font.weight: word.on ? Font.DemiBold : look.light ? Font.Medium : Font.Light }
                    Rectangle { y: 54; width: parent.width; height: 4; radius: 2; color: look.ink; visible: word.on }
                    MouseArea { id: wm; anchors.fill: parent; anchors.margins: -18; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onClicked: { look.act = word.index; look.enter() } }
                }
            }
        }
        Text { y: 72; width: look.vw - 760; elide: Text.ElideRight; text: look.actions[look.act] ? look.actions[look.act].note : ""; color: look.muted
               font.family: look.family; font.pixelSize: 24; font.weight: look.light ? Font.Medium : Font.Light }
    }
    Repeater {   // the games round this one, while choosing
        model: look.count
        Item {
            id: small
            required property int index
            readonly property real o: look.off(index)
            readonly property real w: Math.max(0, 1 - Math.abs(o))
            z: 103
            width: 176 * (1 + 0.22 * w); height: width * 9 / 16
            x: look.eR - 72 - width + 24 * (1 - look.awake); y: 540 + o * 126 - height / 2
            opacity: look.awake * (1 - look.ins) * (1 - look.gone) * Math.max(0, Math.min(1, 2.6 - Math.abs(o))) * (1 - Math.abs(o) * 0.18)
            visible: opacity > 0.01 && look.count > 1
            Rectangle { anchors.fill: parent; anchors.margins: -3; anchors.topMargin: 1; anchors.bottomMargin: -7; radius: 16; color: "#50000000" }
            Rectangle { anchors.fill: parent; radius: 6; color: "#2a2d34" }
            Image { id: thumb; anchors.fill: parent; source: look.shot(small.index); sourceSize.width: 430; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
            LookIcon { anchors.centerIn: parent; visible: small.index >= look.games || thumb.status !== Image.Ready; name: small.index >= look.games ? "add" : "play"; size: 44 }
            Rectangle { anchors.fill: parent; anchors.margins: -4; radius: 9; color: "transparent"; border.color: "white"; border.width: 3.5; opacity: small.w }
            MouseArea { anchors.fill: parent; anchors.margins: -10; cursorShape: Qt.PointingHandCursor; onClicked: look.sel === small.index ? look.enter() : look.choose(small.index) }
        }
    }
    LookStat { z: 104; base: look; ink: look.ink; size: 26; x: look.eR - 66 - look.padW - width; y: look.eT + 34; opacity: 1 - look.gone }
    LookHints { z: 104; base: look; plain: true; ink: look.ink; muted: look.muted; size: 25; x: look.eR - 72 - width; y: look.eB - 84; opacity: Math.max(look.awake, look.ins) * (1 - look.gone); visible: opacity > 0.01 }
}
