import QtQuick
import QtQuick.Effects

// Dial: one metal instrument (generated/dial-*.png, tools/make-dial.py). The ring turns a game to the pointer, the lens shows it.
// The metal and the glass are a drawn object: the same in Dark and Light Mode; the ground and the names follow.
LookBase {
    id: look
    family: "Lexend"
    shotSize: Qt.size(0, 1080)
    readonly property color ink: light ? "#15161a" : "#ffffff"
    readonly property color ground: light ? "#eef0f3" : "#07080a"
    readonly property color wash: light ? mix("#f4f5f8", accent, 0.16) : deep
    readonly property color glow: mix(accent, "#ffffff", 0.22)
    readonly property real cx: eL + 300 + 660 * launch
    property real ins: inside ? 1 : 0                                   // 1 = this game's options are on the ring
    Behavior on ins { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
    property real actPos: act
    Behavior on actPos { NumberAnimation { duration: 380; easing.type: Easing.OutCubic } }
    readonly property real ringTurn: inside ? actPos : pos
    readonly property int perTurn: 9
    function rad(d) { return d * Math.PI / 180 }
    function arc(o) { const a = Math.abs(o), t = a < 1 ? a * 15.5 : 15.5 + (a - 1) * 9.5; return o < 0 ? -t : t }

    Rectangle { x: look.eL; y: look.eT; width: look.vw; height: look.vh; color: look.ground }
    Repeater {   // the game's picture, far out of focus
        model: look.count
        Item {
            required property int index
            x: look.eL; y: look.eT; width: look.vw; height: look.vh
            opacity: look.sel === index ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 480 } }
            Image { id: far; anchors.fill: parent; visible: false; source: look.shot(parent.index); sourceSize.width: 240; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
            MultiEffect { anchors.fill: parent; source: far; blurEnabled: true; blurMax: 64; blur: 1; blurMultiplier: 1.5; autoPaddingEnabled: false }
        }
    }
    Rectangle {
        x: look.eL; y: look.eT; width: look.vw; height: look.vh
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0; color: look.fade(look.ground, 0.55) }
            GradientStop { position: 0.6; color: look.fade(look.mix(look.wash, look.ground, look.light ? 0.2 : 0.3), 0.9) }
            GradientStop { position: 1; color: look.fade(look.mix(look.wash, look.ground, 0.55), 0.985) }
        }
    }

    // ---- the instrument
    Item {
        id: dial
        x: look.cx; y: 540
        scale: 1 + 1.9 * look.launch
        // the lens lies under the ring, which is open there
        Item {
            x: -398; y: -398; width: 796; height: 796
            clip: true
            Rectangle { anchors.fill: parent; gradient: Gradient { GradientStop { position: 0; color: "#3a3e48" } GradientStop { position: 1; color: "#15161a" } } }
            Repeater {
                model: look.count
                Image {
                    required property int index
                    anchors.fill: parent
                    source: look.shot(index); sourceSize.height: 1080
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true; smooth: true
                    opacity: look.sel === index ? 1 : 0
                    visible: opacity > 0
                    scale: look.sel === index ? 1 : 1.12
                    Behavior on opacity { NumberAnimation { duration: 340 } }
                    Behavior on scale { NumberAnimation { duration: 600; easing.type: Easing.OutCubic } }
                }
            }
            LookIcon { anchors.centerIn: parent; name: "add"; size: 260; visible: look.onAdd }
            Rectangle { anchors.fill: parent; color: look.fade(look.mix(look.deep, "#08090b", 0.45), 0.86); opacity: look.ins }
            Column {
                anchors.horizontalCenter: parent.horizontalCenter; anchors.horizontalCenterOffset: 44
                anchors.verticalCenter: parent.verticalCenter
                opacity: look.ins; visible: opacity > 0
                spacing: 14
                LookIcon { anchors.horizontalCenter: parent.horizontalCenter; name: look.actions[Math.min(look.act, look.actions.length - 1)].icon; size: 112 }
                Text { width: 470; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap; text: look.name(look.sel); color: "white"
                       font.family: look.family; font.pixelSize: 46; font.weight: Font.Medium }
                Text { width: 470; horizontalAlignment: Text.AlignHCenter; color: "#c9ffffff"; font.family: look.family; font.pixelSize: 27; font.weight: Font.Light
                       readonly property string t: look.sel < look.games && backend.stats[look.sel] ? backend.stats[look.sel].playTime || "" : ""
                       text: /\d/.test(t) ? t : "" }
            }
        }
        Image { id: metal; visible: false; source: "generated/dial-bezel.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
        Image { source: "generated/dial-ring.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
        MultiEffect {   // the bezel in the game's deep colour
            source: metal
            x: -700; y: -700; width: 1400; height: 1400
            autoPaddingEnabled: false
            colorization: 0.75
            readonly property real most: Math.max(0.05, look.deep.r, look.deep.g, look.deep.b)   // its hue at full strength, a little white in it
            colorizationColor: Qt.rgba(0.2 + 0.8 * look.deep.r / most, 0.2 + 0.8 * look.deep.g / most, 0.2 + 0.8 * look.deep.b / most, 1)
        }
        Image { source: "generated/dial-grip.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true; rotation: -look.ringTurn * 40 }

        Repeater {   // the ports: nine round the ring, forty degrees apart; more games than that come in at the far side
            model: look.inside ? look.actions.length : look.count
            Item {
                id: port
                required property int index
                readonly property real o: look.inside ? index - look.actPos : look.off(index)
                readonly property bool chosen: look.inside ? look.act === index : look.sel === index
                readonly property real a: look.rad(o * 40)
                x: 491 * Math.cos(a); y: 491 * Math.sin(a)
                visible: Math.abs(o) <= 4.5
                opacity: Math.min(1, (4.5 - Math.abs(o)) * 2.5)
                scale: 1
                Rectangle {   // the light round the chosen one
                    anchors.centerIn: parent; width: 260; height: 260; radius: 130; visible: port.chosen
                    color: "transparent"
                    Canvas {
                        anchors.fill: parent
                        property color c: look.accent
                        onCChanged: requestPaint()
                        onPaint: { const x = getContext("2d"); x.reset(); const g = x.createRadialGradient(130, 130, 66, 130, 130, 118)
                                   g.addColorStop(0, look.fade(c, 0.85)); g.addColorStop(0.45, look.fade(c, 0.28)); g.addColorStop(1, look.fade(c, 0)); x.fillStyle = g; x.fillRect(0, 0, 260, 260) }
                    }
                }
                Rectangle { anchors.centerIn: parent; width: 143; height: 143; radius: 71.5; color: port.chosen ? "#ffffff" : "#3a3c42" }
                Rectangle { anchors.centerIn: parent; width: port.chosen ? 133 : 140; height: width; radius: width / 2; color: "#0a0b0d" }
                Item {
                    anchors.centerIn: parent; width: 124; height: 124
                    Rectangle { anchors.fill: parent; radius: 62; color: "#0f1013"; border.color: "#24262b"; border.width: 1.5 }
                    Image { id: thumb; anchors.fill: parent; visible: false; source: look.inside ? "" : look.shot(port.index); sourceSize.height: 260; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true; mipmap: true }
                    Item { id: round; anchors.fill: parent; visible: false; layer.enabled: true; layer.smooth: true; layer.textureSize: Qt.size(372, 372)
                           Rectangle { anchors.fill: parent; radius: 62; color: "white" } }
                    MultiEffect { anchors.fill: parent; visible: thumb.status === Image.Ready && !look.inside; source: thumb; autoPaddingEnabled: false
                                  maskEnabled: true; maskSource: round; maskThresholdMin: 0.5; maskSpreadAtMin: 1.0 }
                    Rectangle { anchors.fill: parent; radius: 62; opacity: 0.55   // set into the metal: dark along its top
                                gradient: Gradient { GradientStop { position: 0; color: "#e0000000" } GradientStop { position: 0.28; color: "#00000000" } } }
                    LookIcon { anchors.centerIn: parent; size: 52; visible: look.inside || port.index >= look.games
                               name: look.inside ? look.actions[port.index].icon : "add"; color: port.chosen ? "white" : "#a6ffffff" }
                }
                MouseArea { x: -62; y: -62; width: 124; height: 124; enabled: port.visible; cursorShape: Qt.PointingHandCursor
                            onClicked: { if (look.inside) { if (port.chosen) look.enter(); else look.act = port.index } else if (port.chosen) look.enter(); else look.choose(port.index) } }
            }
        }
        Repeater {   // the drilled holes between them
            model: 27
            Item {
                required property int index
                readonly property real a: look.rad((Math.floor(index / 3) - look.ringTurn) * 40 + 13.3 + (index % 3) * 6.7)
                x: 491 * Math.cos(a); y: 491 * Math.sin(a)
                Rectangle { x: -5; y: -3.6; width: 10; height: 10; radius: 5; color: "#3dffffff" }
                Rectangle { x: -5; y: -5; width: 10; height: 10; radius: 5; color: "#060708" }
            }
        }
        Image { source: "generated/dial-glass.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
        Canvas {   // the pointer
            x: 566; y: -36; width: 120; height: 84
            property color c: look.accent
            onCChanged: requestPaint()
            onPaint: {
                const x = getContext("2d"); x.reset(); x.translate(6, 11)
                const body = () => { x.beginPath(); x.moveTo(0, 25); x.lineTo(27, 4); x.lineTo(104, 13); x.lineTo(104, 37); x.lineTo(27, 46); x.closePath() }
                x.save(); x.shadowColor = "#b0000000"; x.shadowBlur = 9; x.shadowOffsetY = 5; x.fillStyle = "#888"; body(); x.fill(); x.restore()
                const g = x.createLinearGradient(0, 4, 0, 46); g.addColorStop(0, "#ffffff"); g.addColorStop(0.49, "#d2d4da"); g.addColorStop(0.51, "#a9acb4"); g.addColorStop(1, "#e9eaee")
                x.fillStyle = g; body(); x.fill(); x.fillStyle = c; x.fillRect(38, 22, 66, 6)
            }
        }
    }

    // ---- the names, on an arc round it
    Repeater {
        model: look.inside ? look.actions.length : look.count
        Item {
            id: spoke
            required property int index
            readonly property real o: look.inside ? index - look.actPos : look.off(index)
            readonly property bool chosen: look.inside ? look.act === index : look.sel === index
            readonly property real w: Math.max(0, 1 - Math.abs(o))
            readonly property real t: look.rad(look.arc(o))
            x: look.eL + 300 + 708 * Math.cos(t); y: 540 + 708 * Math.sin(t)
            opacity: Math.max(0, 1 - Math.abs(o) * 0.15) * Math.max(0, Math.min(1, (4.6 - Math.abs(o)) * 2)) * Math.max(0, 1 - look.launch * 5)
            visible: opacity > 0.01
            readonly property real room: look.eR - 60 - x
            Text {
                id: label
                y: -height / 2 - 0 * spoke.w
                width: Math.min(implicitWidth, spoke.room / scale)
                transformOrigin: Item.Left
                scale: (43 + 33 * spoke.w) / 76
                text: look.inside ? look.actions[spoke.index].label : look.name(spoke.index)
                color: look.ink; opacity: spoke.chosen ? 1 : 0.78
                font.family: look.family; font.pixelSize: 76; font.weight: spoke.chosen ? Font.DemiBold : Font.Light; font.letterSpacing: -1
                fontSizeMode: Text.HorizontalFit; minimumPixelSize: 44; elide: Text.ElideRight
            }
            Text {
                y: 58; x: 3
                width: spoke.room - 4; wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                visible: spoke.chosen
                opacity: Math.max(0, spoke.w * 2 - 1) * 0.86
                text: look.inside ? look.actions[spoke.index].note : look.meta(spoke.index)
                color: look.ink; font.family: look.family; font.pixelSize: 28; font.weight: look.light ? Font.Normal : Font.Light
            }
            MouseArea { x: -14; y: -38; width: label.width * label.scale + 28; height: 76; cursorShape: Qt.PointingHandCursor
                        onClicked: { if (look.inside) { look.act = spoke.index; look.enter() } else if (spoke.chosen) look.enter(); else look.choose(spoke.index) } }
        }
    }
    LookStat { base: look; ink: look.ink; x: look.eR - 56 - look.padW - width; y: look.eT + 34; opacity: 1 - look.launch }
    LookHints { base: look; ink: look.ink; muted: look.ink; plate: look.light ? "#15161a" : "#ffffff"; plateInk: look.light ? "#ffffff" : "#111214"
                x: look.eR - 56 - width; y: look.eB - 78; opacity: 1 - look.launch }
}
