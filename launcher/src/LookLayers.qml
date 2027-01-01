import QtQuick

// Layers: every game a strip of its own picture, all on one slant of 4 degrees; the chosen one is open.
LookBase {
    id: look
    family: "Barlow Condensed"
    actionsInRow: true
    readonly property var heights: [640 + (vh - 1080) * 0.6, 116, 92, 78, 70]
    function tall(a) {   // a strip's height by its distance from the chosen place
        const i = Math.min(4, Math.floor(a)), f = Math.min(1, a - i)
        const h = heights[i] + (heights[Math.min(4, i + 1)] - heights[i]) * f
        return i === 0 ? h + (vh + 700 - h) * launch * (1 - f) : h
    }
    // every strip's top and height, stacked from the edge between the two the list is between
    readonly property var lay: {
        const at = {}, list = []
        for (let i = 0; i < count; i++) list.push({ i: i, o: off(i) })
        list.sort((p, q) => p.o - q.o)
        const lower = list.findIndex(e => e.o > 0), a = -(lower < 0 ? list[list.length - 1] : list[Math.max(0, lower - 1)]).o
        const edge = 540 + tall(0) / 2 * (1 - 2 * Math.max(0, Math.min(1, a)))
        let y = edge
        for (let n = lower < 0 ? list.length : lower; n < list.length; n++) { const h = tall(Math.abs(list[n].o)); at[list[n].i] = [y, h, list[n].o]; y += h }
        y = edge
        for (let n = (lower < 0 ? list.length : lower) - 1; n >= 0; n--) { const h = tall(Math.abs(list[n].o)); y -= h; at[list[n].i] = [y, h, list[n].o] }
        return at
    }
    Rectangle { x: look.eL; y: look.eT; width: look.vw; height: look.vh; color: look.mix(look.deep, "#060709", 0.6) }
    Item {
        width: 1920; height: 1080
        rotation: -4
        Repeater {
            model: look.count
            Item {
                id: strip
                required property int index
                readonly property var at: look.lay[index] || [0, 0, 99]
                readonly property real o: at[2]
                readonly property real w: Math.max(0, 1 - Math.abs(o))      // 1 = the chosen one
                readonly property bool chosen: look.sel === index
                readonly property string deep: look.deepOf(index)
                readonly property string accent: look.accentOf(index)
                x: look.eL - 130; width: look.vw + 260
                y: at[0]; height: at[1]
                z: 9 - Math.abs(o)
                visible: Math.abs(o) < 5.5 && y < look.eB + 160 && y + height > look.eT - 160
                Item {
                    anchors.fill: parent
                    clip: true
                    Rectangle {
                        anchors.fill: parent; antialiasing: true
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0; color: look.mix(strip.deep, "#ffffff", 0.1) }
                            GradientStop { position: 1; color: look.mix(strip.deep, "#08090b", 0.5) }
                        }
                    }
                    Image {
                        width: parent.width; height: Math.max(width * 9 / 16, look.vh + 160)
                        y: (parent.height - height) / 2 - strip.o * 46
                        source: look.shot(strip.index)
                        sourceSize.width: 1920
                        fillMode: Image.PreserveAspectCrop
                        asynchronous: true; smooth: true
                    }
                    Rectangle {   // the others lie in their own deep colour
                        anchors.fill: parent
                        opacity: 1 - strip.w
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0.12; color: strip.deep }
                            GradientStop { position: 0.42; color: look.fade(strip.deep, 0.76) }
                            GradientStop { position: 1; color: look.fade(strip.deep, 0.36) }
                        }
                    }
                    Rectangle {   // the chosen one is dark only behind its name
                        anchors.fill: parent
                        opacity: strip.w * (1 - look.launch)
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0.08; color: "#f208090c" }
                            GradientStop { position: 0.26; color: "#c908090c" }
                            GradientStop { position: 0.46; color: "#5908090c" }
                            GradientStop { position: 0.62; color: "#0008090c" }
                        }
                    }
                }
                // the edges, and the shadow the open strip throws on its neighbours
                Rectangle { width: parent.width; height: 34; y: -34; opacity: strip.w * 0.7; visible: opacity > 0
                            gradient: Gradient { GradientStop { position: 0; color: "#00000000" } GradientStop { position: 1; color: "#d0000000" } } }
                Rectangle { width: parent.width; height: 34; y: parent.height; opacity: strip.w * 0.7; visible: opacity > 0
                            gradient: Gradient { GradientStop { position: 0; color: "#d0000000" } GradientStop { position: 1; color: "#00000000" } } }
                Rectangle { width: parent.width; height: 2.5; y: -1; color: look.mix(strip.deep, "#ffffff", 0.45); antialiasing: true }
                Rectangle { width: parent.width; height: 3; y: parent.height - 2; color: "#0a0b0e"; antialiasing: true }
                Rectangle { width: parent.width * strip.w; height: 9; y: parent.height - 7; color: strip.accent; antialiasing: true; visible: strip.w > 0.01 }
                Row {   // a closed strip: its name and how long it was played
                    x: 235; anchors.verticalCenter: parent.verticalCenter
                    spacing: 24
                    opacity: Math.max(0, 1 - strip.w * 2.4)
                    visible: opacity > 0
                    Text { id: nm; text: look.name(strip.index); color: "white"; font.family: look.family; font.pixelSize: 47; font.weight: Font.Bold }
                    Text {
                        anchors.baseline: nm.baseline
                        readonly property var s: strip.index < look.games ? backend.stats[strip.index] : null
                        readonly property int pc: look.percent(strip.index)
                        text: strip.index >= look.games ? (backend.adding ? look.meta(strip.index) : "") : pc >= 0 ? qsTr("Getting ready %1%").arg(pc) : s && /\d/.test(s.playTime || "") ? s.playTime : ""
                        color: "#c0ffffff"; font.family: look.family; font.pixelSize: 29; font.weight: Font.Medium
                    }
                }
                MouseArea { anchors.fill: parent; enabled: !strip.chosen; cursorShape: Qt.PointingHandCursor; onClicked: look.choose(strip.index) }
                Column {   // the open strip
                    id: big
                    readonly property real show: Math.max(0, strip.w * 2 - 1) * (1 - look.launch)
                    x: 235 - 50 * (1 - show); anchors.verticalCenter: parent.verticalCenter
                    opacity: show; visible: show > 0
                    readonly property bool game: strip.index < look.games
                    Text { text: big.game ? look.part(strip.index, "spineTop") : ""; visible: text !== ""; color: "white"
                           font.family: look.family; font.pixelSize: 40; font.weight: Font.DemiBold }
                    Text {
                        width: 1120; height: 156; x: -5
                        text: (big.game ? look.part(strip.index, "spineTitle") : look.name(strip.index)).toUpperCase()
                        color: "white"; verticalAlignment: Text.AlignVCenter
                        fontSizeMode: Text.HorizontalFit; minimumPixelSize: 60; elide: Text.ElideRight
                        font.family: look.family; font.pixelSize: 156; font.weight: Font.ExtraBold; font.letterSpacing: -1.5
                    }
                    Text { text: look.meta(strip.index); color: "#e0ffffff"; font.family: look.family; font.pixelSize: 34; font.weight: Font.Medium; topPadding: 10; bottomPadding: 30 }
                    Row {
                        x: 9; spacing: 8; height: 76
                        Repeater {
                            model: strip.chosen ? look.actions : []
                            Rectangle {
                                id: tab
                                required property var modelData
                                required property int index
                                readonly property bool on: look.act === index
                                readonly property bool open_: on || index === 0
                                width: (open_ ? 52 + words.implicitWidth + 16 : 36) + (index === 0 ? 60 : 44); height: 76
                                Behavior on width { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
                                color: on ? look.accent : tabMouse.containsMouse ? "#4dffffff" : "#26ffffff"
                                antialiasing: true
                                clip: false
                                transform: Matrix4x4 { matrix: Qt.matrix4x4(1, -0.2493, 0, 9.5, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) }
                                Item {
                                    anchors.fill: parent
                                    transform: Matrix4x4 { matrix: Qt.matrix4x4(1, 0.2493, 0, -9.5, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) }
                                    LookIcon { id: ic; name: tab.modelData.icon; size: 38; x: tab.index === 0 ? 32 : 21; anchors.verticalCenter: parent.verticalCenter
                                               color: tab.on ? look.accentInk : "white" }
                                    Text { id: words; x: ic.x + 54; anchors.verticalCenter: parent.verticalCenter
                                           text: tab.modelData.label; color: tab.on ? look.accentInk : "white"
                                           opacity: tab.open_ ? 1 : 0; Behavior on opacity { NumberAnimation { duration: 160 } }
                                           font.family: look.family; font.pixelSize: 36; font.weight: Font.Bold }
                                }
                                MouseArea { id: tabMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                            onClicked: { look.act = tab.index; look.enter() } }
                            }
                        }
                    }
                    Text { x: 0; topPadding: 16; text: look.act > 0 && strip.chosen ? look.actions[look.act].note : " "; color: "#d0ffffff"
                           font.family: look.family; font.pixelSize: 28; font.weight: Font.Medium }
                }
            }
        }
    }
    Rectangle {
        anchors.fill: stat; anchors.margins: -8; anchors.leftMargin: -22; anchors.rightMargin: -22; radius: 30; color: "#d90b0c0f"; opacity: stat.opacity
    }
    LookStat { id: stat; base: look; x: look.eR - 66 - look.padW - width; y: look.eT + 34; opacity: 1 - look.launch }
    Rectangle {
        anchors.fill: keys; anchors.margins: -8; anchors.leftMargin: -14; anchors.rightMargin: -22; radius: 30; color: "#d90b0c0f"; opacity: keys.opacity
    }
    LookHints { id: keys; base: look; x: look.eR - 66 - width; y: look.eB - 78; opacity: 1 - look.launch }
}
