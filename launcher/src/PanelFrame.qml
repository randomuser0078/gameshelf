import QtQuick
import GameShelfTheme
import QtQuick.Controls
import QtQuick.Effects

// The frame every full-window panel (Options, Help) shares: the shelf dims behind, a dark card with a header
// (title, subtitle, round close button), a scrolling body and an optional footer. Children go into the body.
//   PanelFrame { title: "Options"; subtitle: "…"; onClosed: …; Text { … } }
// tabs (2026-12-10): names shown as tabs under the title; `tab` is the chosen one (children show by it). bodyHeight: the body's
// fixed height (0 = as tall as its content), so switching tabs does not make the card jump
Item {
    id: frame
    property string title
    property string subtitle
    property real maxWidth: 1100
    default property alias content: body.data
    property alias footer: footerRow.data
    readonly property real bodyWidth: body.width
    // (2026-12-28) for a panel that keeps something in view beside a scrolling list: the scroll offset and the height that shows
    readonly property real scrollY: flick.contentY
    readonly property real viewHeight: flick.height
    property var tabs: []
    property int tab: 0
    property real bodyHeight: 0
    signal closed()
    onTabChanged: flick.contentY = 0
    function nextTab(d) { if (tabs.length) tab = (tab + d + tabs.length) % tabs.length }

    function scroll(px) {
        flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY + px))
    }
    onVisibleChanged: if (visible) flick.contentY = 0

    // The shelf dims behind; a click outside closes. hoverEnabled + wheel: the pointer doesn't reach the shelf.
    Rectangle { anchors.fill: parent; color: Theme.c("#000000"); opacity: 0.72 }
    MouseArea { anchors.fill: parent; hoverEnabled: true; onClicked: frame.closed(); onWheel: (wheel) => wheel.accepted = true }

    Rectangle {
        id: shadowSource
        anchors.fill: card
        radius: card.radius
        color: Theme.c("black")
        visible: false
    }
    MultiEffect {
        source: shadowSource
        anchors.fill: shadowSource
        shadowEnabled: true
        shadowColor: "#000000"
        shadowBlur: 1.0
        shadowVerticalOffset: 18
        opacity: 0.8
    }

    Rectangle {
        id: card
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, frame.maxWidth)
        height: Math.min(parent.height - 80, header.height + (frame.bodyHeight > 0 ? frame.bodyHeight : body.implicitHeight) + 64
                                              + (footerBar.visible ? footerBar.height : 0))
        radius: 18
        color: Theme.c("#141416")
        border.color: Theme.c("#2a2a2e")
        border.width: 1
        clip: true
        MouseArea { anchors.fill: parent; hoverEnabled: true }   // clicks on the card stay on it

        // A thin red line along the top, as on the shelf.
        Rectangle {
            x: 1; y: 1; width: parent.width - 2; height: 3; radius: 1.5
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: Theme.c("#00dc1f26") }
                GradientStop { position: 0.2; color: Theme.c("#dc1f26") }
                GradientStop { position: 0.8; color: Theme.c("#dc1f26") }
                GradientStop { position: 1.0; color: Theme.c("#00dc1f26") }
            }
        }

        Item {
            id: header
            width: parent.width
            height: headCol.implicitHeight + 56
            Column {
                id: headCol
                anchors.left: parent.left; anchors.right: closeBtn.left
                anchors.leftMargin: 40; anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                spacing: 6
                Text {
                    text: frame.title
                    color: Theme.c("#f4f4f5"); font.family: "Noto Sans"; font.pixelSize: 30; font.weight: Font.Bold
                }
                Text {
                    visible: frame.subtitle !== ""
                    width: parent.width
                    text: frame.subtitle
                    wrapMode: Text.WordWrap
                    color: Theme.c("#9a9aa2"); font.family: "Noto Sans"; font.pixelSize: 15; lineHeight: 1.2
                }
                Row {   // the tabs
                    visible: frame.tabs.length > 0
                    topPadding: 10
                    spacing: 6
                    Repeater {
                        model: frame.tabs
                        Rectangle {
                            required property var modelData
                            required property int index
                            readonly property bool on: frame.tab === index
                            width: tabText.implicitWidth + 32; height: 38; radius: 19
                            color: on ? Theme.c("#dc1f26") : tabMouse.containsMouse ? Theme.c("#232327") : Theme.c("#1b1b1e")
                            border.color: on ? "transparent" : tabMouse.containsMouse ? Theme.c("#3e3e45") : Theme.c("#2e2e33"); border.width: 1
                            Behavior on color { ColorAnimation { duration: 110 } }
                            Text { id: tabText; anchors.centerIn: parent; text: modelData
                                   color: parent.on ? Theme.c("white") : Theme.c("#d4d4d8"); font.family: "Noto Sans"; font.pixelSize: 15; font.weight: Font.DemiBold }
                            MouseArea { id: tabMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                        onClicked: frame.tab = index }
                        }
                    }
                }
            }
            Rectangle {
                id: closeBtn
                anchors.right: parent.right; anchors.rightMargin: 28
                anchors.top: parent.top; anchors.topMargin: 26
                width: 40; height: 40; radius: 20
                color: closeMouse.pressed ? Theme.c("#303036") : closeMouse.containsMouse ? Theme.c("#26262a") : "transparent"
                border.color: closeMouse.containsMouse ? Theme.c("#3a3a40") : Theme.c("#2a2a2e"); border.width: 1
                Behavior on color { ColorAnimation { duration: 120 } }
                // ✕ drawn as two bars, so it sits exactly in the middle
                Rectangle { anchors.centerIn: parent; width: 16; height: 2; radius: 1; rotation: 45; color: Theme.c("#c8c8cc") }
                Rectangle { anchors.centerIn: parent; width: 16; height: 2; radius: 1; rotation: -45; color: Theme.c("#c8c8cc") }
                MouseArea { id: closeMouse; property bool padIgnore: true; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: frame.closed() }
            }
            Rectangle { anchors.bottom: parent.bottom; x: 40; width: parent.width - 80; height: 1; color: Theme.c("#232326") }
        }

        Flickable {
            id: flick
            anchors.top: header.bottom; anchors.bottom: footerBar.visible ? footerBar.top : parent.bottom
            anchors.left: parent.left; anchors.right: parent.right
            anchors.topMargin: 28; anchors.bottomMargin: footerBar.visible ? 8 : 36
            anchors.leftMargin: 40; anchors.rightMargin: 16
            contentHeight: body.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                id: bar
                policy: flick.contentHeight > flick.height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                // a wide strip to grab (36 px, the room the body leaves), a thin handle drawn in it: the stick's pointer can hold it and drag
                leftPadding: 14; rightPadding: 17; topPadding: 0; bottomPadding: 0
                minimumSize: 0.12
                contentItem: Rectangle { implicitWidth: 5; radius: 2.5; color: bar.pressed ? Theme.c("#dc1f26") : bar.hovered ? Theme.c("#77777f") : Theme.c("#3a3a40") }
                background: Item {}
            }
            Column {
                id: body
                width: flick.width - 30   // room for the scroll bar's strip (its left 6 px lie over the body's edge)
                spacing: 14
            }
        }

        Item {
            id: footerBar
            visible: footerRow.children.length > 0
            anchors.bottom: parent.bottom
            width: parent.width
            height: 76
            Rectangle { anchors.top: parent.top; x: 40; width: parent.width - 80; height: 1; color: Theme.c("#232326") }
            Row {
                id: footerRow
                anchors.left: parent.left; anchors.right: parent.right
                anchors.leftMargin: 40; anchors.rightMargin: 40
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                layoutDirection: Qt.LeftToRight
            }
        }
    }
}
