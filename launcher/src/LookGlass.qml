import QtQuick
import QtQuick.Effects

// Glass (2026-12-31): the game fills the screen and one pane of frosted glass floating on it holds the names. The chosen one lies on a
// lighter plate. → : the pane holds what else can be done with the game.
LookBase {
    id: look
    family: "Geist"
    fades: true
    readonly property color ink: light ? "#101114" : "#ffffff"
    readonly property color muted: light ? "#3e4048" : "#d6d8e0"
    readonly property real gone: Math.min(1, launch * 1.5)
    readonly property real rowH: 86
    readonly property real head: inside ? 84 : 0
    readonly property int items: inside ? actions.length : count
    readonly property int rows: inside ? items : wraps ? 5 : Math.min(6, items)
    property real actPos: act
    Behavior on actPos { NumberAnimation { duration: 280; easing.type: Easing.OutCubic } }
    readonly property real at: inside ? actPos : pos
    // the first row that shows: the chosen one stays in the middle; a short list stands still and the plate moves
    readonly property real firstRow: inside ? 0 : wraps ? 0 : Math.max(0, Math.min(items - rows, at - (rows - 1) / 2))

    Rectangle { x: look.eL; y: look.eT; width: look.vw; height: look.vh; color: "#15161a" }
    Repeater {   // the pictures: one becomes the next, nothing slides
        model: look.count
        Item {
            id: pic
            required property int index
            readonly property real o: look.off(index)
            z: o <= 0 ? 0 : 1
            x: look.eL; y: look.eT; width: look.vw; height: look.vh
            opacity: o <= 0 ? 1 : 1 - o     // the next one comes in over the last
            visible: Math.abs(o) < 1
            Rectangle { anchors.fill: parent; gradient: Gradient { GradientStop { position: 0; color: "#3a3e48" } GradientStop { position: 1; color: "#15161a" } } }
            Image { anchors.fill: parent; source: look.shot(pic.index); sourceSize.width: 1920; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
        }
    }
    Rectangle { z: 2; x: look.eL; y: look.eT; width: look.vw; height: 190; opacity: 1 - look.gone; gradient: Gradient { GradientStop { position: 0; color: "#8c000000" } GradientStop { position: 1; color: "#00000000" } } }
    Rectangle { z: 2; x: look.eL; y: look.eB - 170; width: look.vw; height: 170; opacity: Math.max(look.awake, look.inside ? 1 : 0) * (1 - look.gone); visible: opacity > 0.01
                gradient: Gradient { GradientStop { position: 0; color: "#00000000" } GradientStop { position: 1; color: "#a8000000" } } }

    Item {
        id: pane
        z: 3
        width: 640; height: look.rows * look.rowH + 24 + look.head + foot
        readonly property real foot: 62
        Behavior on height { enabled: !look.still; NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        x: look.eL + 80 - look.gone * (width + 140); y: 540 - height / 2
        Rectangle { id: solid; anchors.fill: parent; radius: 34; color: "#777"; visible: false }
        MultiEffect { source: solid; anchors.fill: solid; shadowEnabled: true; shadowColor: "#000000"; shadowBlur: 1; blurMax: 48; shadowVerticalOffset: 14; shadowOpacity: 0.5 }
        Item {   // what is behind it, far out of focus: small pictures, so that it costs little
            id: behind
            anchors.fill: parent; clip: true
            layer.enabled: true     // its round corners
            layer.effect: MultiEffect { autoPaddingEnabled: false; maskEnabled: true; maskSource: shape; maskThresholdMin: 0.5; maskSpreadAtMin: 1 }
            Repeater {
                model: look.count
                Item {
                    id: blurred
                    required property int index
                    readonly property real o: look.off(index)
                    z: o <= 0 ? 0 : 1
                    opacity: o <= 0 ? 1 : 1 - o
                    visible: Math.abs(o) < 1
                    x: look.eL - pane.x; y: look.eT - pane.y
                    width: 480; height: 480 * look.vh / look.vw
                    scale: look.vw / 480; transformOrigin: Item.TopLeft
                    Rectangle { anchors.fill: parent; color: "#2a2c33" }
                    Image { id: far; anchors.fill: parent; visible: false; source: look.shot(blurred.index); sourceSize.width: 240; fillMode: Image.PreserveAspectCrop; asynchronous: true; smooth: true }
                    MultiEffect { anchors.fill: parent; visible: far.status === Image.Ready; source: far; blurEnabled: true; blurMax: 24; blur: 1; saturation: 0.3; autoPaddingEnabled: false }
                }
            }
        }
        Item { id: shape; anchors.fill: parent; visible: false; layer.enabled: true; layer.smooth: true; Rectangle { anchors.fill: parent; radius: 34; antialiasing: true } }
        Rectangle { anchors.fill: parent; radius: 34; color: look.light ? "#c2ffffff" : "#b815161c" }
        Rectangle { anchors.fill: parent; radius: 34; gradient: Gradient { GradientStop { position: 0; color: look.light ? "#50ffffff" : "#1cffffff" } GradientStop { position: 1; color: "#00ffffff" } }
                    border.width: 1.5; border.color: look.light ? "#a0ffffff" : "#38ffffff" }
        Text {   // the chosen one's small print
            x: 44; anchors.bottom: parent.bottom; anchors.bottomMargin: 26; width: parent.width - 88
            text: look.inside ? look.actions[look.act].note : look.meta(look.sel); color: look.muted
            font.family: look.family; font.pixelSize: 24; fontSizeMode: Text.HorizontalFit; minimumPixelSize: 18; elide: Text.ElideRight
        }
        Text { x: 44; y: 28; width: parent.width - 88; elide: Text.ElideRight; visible: look.inside; text: look.name(look.sel); color: look.muted
               font.family: look.family; font.pixelSize: 26; font.weight: Font.Medium }
        Item {
            y: look.head + 12; width: parent.width; height: parent.height - y - 12 - pane.foot
            clip: true
            Rectangle {   // the plate under the chosen one
                x: 18; width: parent.width - 36; height: look.rowH - 8; radius: 22
                y: 4 + (look.wraps && !look.inside ? 2 : look.at - look.firstRow) * look.rowH
                color: look.light ? "#a8ffffff" : "#2affffff"
            }
            Repeater {
                model: look.items
                Item {
                    id: row
                    required property int index
                    readonly property real o: look.inside ? index - look.actPos : look.off(index)
                    readonly property bool chosen: look.inside ? look.act === index : look.sel === index
                    readonly property real w: Math.max(0, 1 - Math.abs(o))
                    y: (look.wraps && !look.inside ? o + 2 : look.at + o - look.firstRow) * look.rowH
                    width: pane.width; height: look.rowH
                    visible: y > -height && y < parent.height
                    opacity: look.wraps && !look.inside ? Math.max(0, Math.min(1, 2.75 - Math.abs(o))) * (1 - Math.abs(o) * 0.13) : 1
                    Text { x: 44; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 88 - (pc.visible ? 90 : 0)
                           text: look.inside ? look.actions[row.index].label : look.name(row.index); color: look.mix(look.muted, look.ink, row.w)
                           font.family: look.family; font.pixelSize: 34; font.weight: Font.Medium
                           fontSizeMode: Text.HorizontalFit; minimumPixelSize: 24; elide: Text.ElideRight }
                    Text { id: pc; readonly property int n: look.inside ? -1 : look.percent(row.index); visible: n >= 0; anchors.right: parent.right; anchors.rightMargin: 44; anchors.verticalCenter: parent.verticalCenter
                           text: n + "%"; color: look.muted; font.family: look.family; font.pixelSize: 26 }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                                onClicked: { if (look.inside) { look.act = row.index; look.enter() } else if (row.chosen) look.enter(); else look.choose(row.index) } }
                }
            }
        }
    }
    LookStat { z: 3; base: look; size: 26; x: look.eR - 66 - look.padW - width; y: look.eT + 34; opacity: 1 - look.gone }
    LookHints { z: 3; base: look; plain: true; size: 25; x: look.eR - 72 - width; y: look.eB - 84; opacity: Math.max(look.awake, look.inside ? 1 : 0) * (1 - look.gone); visible: opacity > 0.01 }
}
