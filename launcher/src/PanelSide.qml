import QtQuick
import QtQuick.Effects
import GameShelfTheme

// The left of a panel in a look (2026-12-31): the panel's tabs as the look's own menu, as its pause menu has them (the runtime's
// overlay_looks.h). Layers: rows on the slant, the open one on the game's colour. Dial: the tabs round the instrument, the title in
// its lens. Clean: names along the edge. Cinema: words on
// the darkened picture. Glass: a pane for the names and one for what they open, on the picture out of focus. A panel without tabs shows its title there. panel: the PanelFrame
Item {
    id: side
    property var panel
    readonly property var names: panel.tabs.length ? panel.tabs : [panel.menuName]
    readonly property bool single: panel.tabs.length === 0
    readonly property int at: single ? 0 : panel.tab
    property real pos: at
    Behavior on pos { NumberAnimation { duration: 340; easing.type: Easing.OutCubic } }
    readonly property real w: panel.sideW
    function icon(i) { return single ? panel.icon : panel.tabIcons[i] || "gear" }
    function pick(i) { if (!single) panel.tab = i }
    function fade(c, a) { const p = Qt.color(c); return Qt.rgba(p.r, p.g, p.b, a) }

    Loader { anchors.fill: parent; sourceComponent: Theme.skin === "layers" ? layers : Theme.skin === "dial" ? dial : Theme.skin === "cinema" ? cinema : Theme.skin === "glass" ? glass : clean }

    component Press: MouseArea { hoverEnabled: true; enabled: !side.single; cursorShape: side.single ? Qt.ArrowCursor : Qt.PointingHandCursor }

    Component {
        id: layers
        Item {
            id: ly
            readonly property real rowH: Math.min(58, (height - 260) / Math.max(1, side.names.length))
            readonly property real openH: rowH + 44
            Image {   // the game's picture, deep in the dark
                anchors.fill: parent; source: Theme.shot; sourceSize.width: 1920; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true
                opacity: Theme.light ? 0.5 : 0.6
            }
            Rectangle {
                anchors.fill: parent
                gradient: Gradient { orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: side.fade(Theme.paper, 0.97) } GradientStop { position: 0.3; color: side.fade(Theme.paper, 0.9) }
                    GradientStop { position: 1; color: side.fade(Theme.paper, 0.93) } }
            }
            Text { x: 40; y: 34; width: side.w - 60; text: side.panel.menuHead; elide: Text.ElideRight
                   color: Theme.ink; font.family: Theme.family; font.pixelSize: 30; font.weight: Font.ExtraBold }
            Item {   // the rows, on the slant
                id: rows
                x: 0; y: 150; width: side.w; height: side.names.length * ly.rowH + 44
                rotation: -4; transformOrigin: Item.Left
                Repeater {
                    model: side.names
                    Item {
                        id: row
                        required property var modelData
                        required property int index
                        readonly property real o: index - side.pos
                        readonly property real on: Math.max(0, 1 - Math.abs(o))
                        y: index * ly.rowH + Math.max(0, Math.min(1, o)) * 44; width: side.w; height: ly.rowH + 44 * on
                        Rectangle {   // the open one's plate; its right end is on the slant the other way
                            x: -60; width: parent.width + 34; height: parent.height; antialiasing: true
                            color: Theme.main; opacity: row.on
                            transform: Matrix4x4 { matrix: Qt.matrix4x4(1, -0.2493, 0, 9.5, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) }
                        }
                        Rectangle { x: -60; width: parent.width + 60 - 30 * row.on; height: 1; y: parent.height; color: Theme.ink; opacity: 0.12; antialiasing: true }
                        LookIcon { id: ic; x: 40; anchors.verticalCenter: parent.verticalCenter; name: side.icon(row.index); size: 22 + 6 * row.on
                                   color: row.on > 0.5 ? Theme.written : Theme.ink; opacity: row.on > 0.5 || rowMouse.containsMouse ? 1 : 0.75 }
                        Text { x: 84; anchors.verticalCenter: parent.verticalCenter; width: side.w - 84 - 60; elide: Text.ElideRight
                               fontSizeMode: Text.HorizontalFit; minimumPixelSize: 17; text: row.modelData; color: row.on > 0.5 ? Theme.written : Theme.ink; opacity: row.on > 0.5 || rowMouse.containsMouse ? 1 : 0.82
                               font.family: Theme.family; font.pixelSize: 25 + 11 * row.on; font.weight: row.on > 0.5 ? Font.ExtraBold : Font.DemiBold }
                        Press { id: rowMouse; property real padTilt: rows.rotation; x: 8; y: 3; width: side.w - 44; height: parent.height - 6; onClicked: side.pick(row.index) }
                    }
                }
            }
        }
    }

    Component {
        id: dial
        Item {
            id: dl
            readonly property real s: Math.min(0.46, height / 1080 * 0.5, side.w / 1100)    // the instrument is drawn at 1400 (LookDial)
            readonly property real cx: 14
            readonly property real cy: height / 2
            Rectangle {   // the game's light on the ground, from the left
                anchors.fill: parent
                gradient: Gradient { orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: Theme.light ? "#ffffff" : side.fade(Theme.deep, 0.75) }
                    GradientStop { position: 0.6; color: side.fade(Theme.deep, Theme.light ? 0.04 : 0.28) } GradientStop { position: 1; color: side.fade(Theme.deep, Theme.light ? 0.08 : 0.2) } }
            }
            Item {
                x: dl.cx; y: dl.cy; scale: dl.s
                Rectangle { x: -400; y: -400; width: 800; height: 800; radius: 400
                            gradient: Gradient { GradientStop { position: 0; color: Qt.lighter(Theme.deep, 1.25) } GradientStop { position: 1; color: Qt.darker(Theme.deep, 1.9) } } }
                Image { id: metal; visible: false; source: "generated/dial-bezel.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
                Image { source: "generated/dial-ring.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
                MultiEffect {
                    source: metal; x: -700; y: -700; width: 1400; height: 1400; autoPaddingEnabled: false; colorization: 0.75
                    readonly property real most: Math.max(0.05, Theme.deep.r, Theme.deep.g, Theme.deep.b)
                    colorizationColor: Qt.rgba(0.2 + 0.8 * Theme.deep.r / most, 0.2 + 0.8 * Theme.deep.g / most, 0.2 + 0.8 * Theme.deep.b / most, 1)
                }
                Image { source: "generated/dial-grip.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true; rotation: -side.pos * 40 }
                Repeater {
                    model: side.names.length
                    Item {
                        id: port
                        required property int index
                        readonly property real a: (index - side.pos) * 40 * Math.PI / 180
                        readonly property bool on: side.at === index
                        x: 491 * Math.cos(a); y: 491 * Math.sin(a)
                        Rectangle { anchors.centerIn: parent; width: 176; height: 176; radius: 88; color: "transparent"; border.color: Theme.main; border.width: 14; opacity: 0.45; visible: port.on }
                        Rectangle { anchors.centerIn: parent; width: 146; height: 146; radius: 73; color: "#0f1013"; border.color: port.on ? "#ffffff" : "#3a3c42"; border.width: port.on ? 6 : 2 }
                        LookIcon { anchors.centerIn: parent; name: side.icon(port.index); size: 66; color: port.on ? "white" : "#b0ffffff" }
                        Press { x: -73; y: -73; width: 146; height: 146; property bool padIgnore: true; onClicked: side.pick(port.index) }
                    }
                }
                Image { source: "generated/dial-glass.png"; x: -700; y: -700; width: 1400; height: 1400; smooth: true; mipmap: true }
                Canvas {   // the pointer (LookDial's)
                    x: 566; y: -36; width: 120; height: 84
                    property color c: Theme.main
                    onCChanged: requestPaint()
                    onPaint: {
                        const x = getContext("2d"); x.reset(); x.translate(6, 11)
                        const body = () => { x.beginPath(); x.moveTo(0, 25); x.lineTo(27, 4); x.lineTo(104, 13); x.lineTo(104, 37); x.lineTo(27, 46); x.closePath() }
                        const g = x.createLinearGradient(0, 4, 0, 46); g.addColorStop(0, "#ffffff"); g.addColorStop(0.49, "#d2d4da"); g.addColorStop(0.51, "#a9acb4"); g.addColorStop(1, "#e9eaee")
                        x.fillStyle = g; body(); x.fill(); x.fillStyle = c; x.fillRect(38, 22, 66, 6)
                    }
                }
            }
            Text {   // the title in the lens, which shows its right half
                x: 12; width: dl.cx + 385 * dl.s - 20; anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap; maximumLineCount: 4; elide: Text.ElideRight
                text: side.panel.menuHead; color: "white"
                font.family: Theme.family; font.pixelSize: 24; font.weight: Font.Medium
            }
            Repeater {   // the names, on the arc round it
                model: side.names
                Item {
                    id: spoke
                    required property var modelData
                    required property int index
                    readonly property real o: index - side.pos
                    readonly property real on: Math.max(0, 1 - Math.abs(o))
                    readonly property real d: Math.abs(o) < 1 ? Math.abs(o) * 14.5 : 14.5 + (Math.abs(o) - 1) * 10
                    readonly property real t: (o < 0 ? -d : d) * Math.PI / 180
                    readonly property real r: 716 * dl.s
                    x: dl.cx + r * Math.cos(t); y: dl.cy + r * Math.sin(t)
                    opacity: Math.max(0.35, 1 - Math.abs(o) * 0.13)
                    Text { id: nm; anchors.verticalCenter: parent.verticalCenter; width: Math.min(implicitWidth, side.w - spoke.x)
                           elide: Text.ElideRight; wrapMode: side.single ? Text.WordWrap : Text.NoWrap; maximumLineCount: 4; fontSizeMode: side.single ? Text.FixedSize : Text.HorizontalFit; minimumPixelSize: 12
                           text: spoke.modelData; color: Theme.ink; opacity: spokeMouse.containsMouse || spoke.on > 0.5 ? 1 : 0.85
                           font.family: Theme.family; font.pixelSize: 17 + 5 * spoke.on; font.weight: spoke.on > 0.5 ? Font.DemiBold : Theme.light ? Font.Medium : Font.Light }
                    Press { id: spokeMouse; x: -8; y: -17; width: nm.width + 16; height: 34; onClicked: side.pick(spoke.index) }
                }
            }
        }
    }

    Component {
        id: cinema
        Item {
            id: ci
            Image { anchors.fill: parent; source: Theme.shot; sourceSize.width: 1920; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
            Rectangle {
                anchors.fill: parent
                gradient: Gradient { orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: side.fade(Theme.paper, 0.76) } GradientStop { position: 0.22; color: side.fade(Theme.paper, 0.68) }
                    GradientStop { position: 0.36; color: side.fade(Theme.paper, 0.95) } GradientStop { position: 1; color: side.fade(Theme.paper, 0.95) } }
            }
            Text { x: 48; y: 34; width: side.w - 60; text: side.panel.menuHead; elide: Text.ElideRight
                   color: Theme.ink; opacity: 0.85; font.family: Theme.family; font.pixelSize: 17; font.weight: Font.Medium }
            Column {
                x: 48; anchors.verticalCenter: parent.verticalCenter
                Repeater {
                    model: side.names
                    Item {
                        id: cw
                        required property var modelData
                        required property int index
                        readonly property real on: Math.max(0, 1 - Math.abs(index - side.pos))
                        width: side.w - 66; height: Math.min(48, (ci.height - 180) / side.names.length) + 16 * on
                        Text { id: ct; anchors.verticalCenter: parent.verticalCenter; width: parent.width; wrapMode: side.single ? Text.WordWrap : Text.NoWrap; maximumLineCount: 4
                               fontSizeMode: side.single ? Text.FixedSize : Text.HorizontalFit; minimumPixelSize: 14; elide: Text.ElideRight
                               text: cw.modelData; color: Theme.ink; opacity: cw.on > 0.5 || cm.containsMouse ? 1 : 0.8
                               font.family: Theme.family; font.pixelSize: 20 + 11 * cw.on; font.weight: cw.on > 0.5 ? Font.DemiBold : Theme.light ? Font.Medium : Font.Light }
                        Press { id: cm; x: -14; width: Math.min(parent.width, ct.contentWidth) + 28; height: parent.height; onClicked: side.pick(cw.index) }
                    }
                }
            }
        }
    }

    Component {
        id: glass
        Item {
            id: gl
            Image { id: gFar; anchors.fill: parent; visible: false; source: Theme.shot; sourceSize.width: 240; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
            MultiEffect { anchors.fill: parent; visible: gFar.status === Image.Ready; source: gFar; blurEnabled: true; blurMax: 64; blur: 1; saturation: 0.25; autoPaddingEnabled: false }
            Rectangle {   // the pane of what the names open
                x: side.w + 4; y: 20; width: parent.width - x - 20; height: parent.height - 40; radius: 24
                color: side.fade(Theme.paper, 0.93); border.width: 1; border.color: Theme.light ? "#a0ffffff" : "#30ffffff"
            }
            Rectangle {   // the pane of the names
                id: gp
                readonly property real rowH: Math.min(52, (gl.height - 150) / side.names.length)
                x: 20; width: side.w - 32; height: gNames.height + 74; y: Math.max(20, (gl.height - height) / 2); radius: 24
                color: side.fade(Theme.paper, Theme.light ? 0.76 : 0.72); border.width: 1; border.color: Theme.light ? "#a0ffffff" : "#38ffffff"
                Text { x: 26; y: 20; width: parent.width - 52; text: side.panel.menuHead; elide: Text.ElideRight
                       color: Theme.ink; opacity: 0.8; font.family: Theme.family; font.pixelSize: 16; font.weight: Font.Medium }
                Rectangle { x: 10; y: gNames.y + side.pos * gp.rowH + 2; width: parent.width - 20; height: (side.single ? gNames.height : gp.rowH) - 4; radius: 14; color: Theme.light ? "#b0ffffff" : "#2affffff" }
                Column {
                    id: gNames
                    y: 60; width: parent.width
                    Repeater {
                        model: side.names
                        Item {
                            id: gw
                            required property var modelData
                            required property int index
                            readonly property bool on: side.at === index
                            width: gp.width; height: side.single ? Math.max(gp.rowH, gt.implicitHeight + 24) : gp.rowH
                            Text { id: gt; x: 26; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 52; wrapMode: side.single ? Text.WordWrap : Text.NoWrap; maximumLineCount: 4
                                   fontSizeMode: side.single ? Text.FixedSize : Text.HorizontalFit; minimumPixelSize: 14; elide: Text.ElideRight
                                   text: gw.modelData; color: Theme.ink; opacity: gw.on || gm.containsMouse ? 1 : 0.84
                                   font.family: Theme.family; font.pixelSize: 20; font.weight: Font.Medium }
                            Press { id: gm; anchors.fill: parent; anchors.leftMargin: 10; anchors.rightMargin: 10; onClicked: side.pick(gw.index) }
                        }
                    }
                }
            }
        }
    }

    Component {
        id: clean
        Item {
            id: cl
            Text { x: 40; y: 34; width: side.w - 60; text: side.panel.menuHead; elide: Text.ElideRight
                   color: Theme.ink; font.family: Theme.family; font.pixelSize: 17; font.weight: Font.Medium }
            Rectangle {   // the window at the edge, where the game is on the home screen
                x: side.w; y: 24; width: parent.width - x - 24; height: parent.height - 48; radius: 20
                color: Theme.light ? "#ffffff" : "#18181b"; border.color: Theme.light ? "#e6e6ea" : "#232327"; border.width: 1
            }
            Repeater {
                model: side.names
                Item {
                    id: name
                    required property var modelData
                    required property int index
                    readonly property real o: index - side.pos
                    readonly property real on: Math.max(0, 1 - Math.abs(o))
                    readonly property real d: Math.abs(o) < 1 ? Math.abs(o) * 58 : 58 + (Math.abs(o) - 1) * 42
                    y: cl.height / 2 + (o < 0 ? -d : d)
                    opacity: Math.max(0.3, 1 - Math.abs(o) * 0.07)
                    Text { id: nt; x: side.w - 30 - width; anchors.verticalCenter: parent.verticalCenter; width: side.single ? side.w - 70 : Math.min(implicitWidth, side.w - 60)
                           horizontalAlignment: Text.AlignRight; wrapMode: side.single ? Text.WordWrap : Text.NoWrap; maximumLineCount: 4; elide: Text.ElideRight
                           text: name.modelData; color: name.on > 0.5 || nameMouse.containsMouse ? Theme.ink : Theme.light ? "#6d6d75" : "#96969f"
                           font.family: Theme.family; font.pixelSize: 20 + 14 * name.on; font.weight: Font.Medium; font.letterSpacing: -0.9 * name.on }
                    Press { id: nameMouse; x: nt.x - 10; y: -20; width: nt.width + 20; height: 40; onClicked: side.pick(name.index) }
                }
            }
        }
    }
}
