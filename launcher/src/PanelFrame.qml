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
    // In a look (2026-12-31) a panel fills the window, laid out as the look's pause menu: its own menu at the left (PanelSide.qml: the
    // tabs, or the title), the body beside it. A small question (maxWidth up to 600) stays a card, in the look's colours
    property var tabIcons: []
    property string icon: "gear"      // (LookIcons.js) when there are no tabs
    property string menuName: title                              // what its own menu calls it, and what stands over that menu
    property string menuHead: tabs.length ? title : "Game Shelf"
    function shortTitle(t) { const at = t.lastIndexOf(": "); return at > 0 ? t.slice(at + 2) : t }   // (LookBase.name)
    readonly property bool full: Theme.skin !== "" && maxWidth > 600
    // Classic (2027-01-01): a darker room behind the card, the card comes up softly, what scrolls fades at the edges, and a large panel
    // says at its foot what the buttons do (as the home screen and the pause menu do)
    readonly property bool classic: Theme.skin === ""
    readonly property bool hinted: classic && maxWidth > 600
    readonly property bool pad: typeof win !== "undefined" && !!win && win.padUsed === true
    readonly property var hints: [{ cap: pad ? "A" : "Enter", text: qsTr("Choose") }, { cap: pad ? "B" : "Esc", text: qsTr("Back") }]
        .concat(tabs.length ? [{ cap: pad ? "L" : "Tab", cap2: pad ? "R" : "", text: qsTr("Next page") }] : [])
    readonly property real sideW: full ? Math.round(Math.max(Theme.skin === "dial" ? 350 : 300, width * (Theme.skin === "dial" ? 0.35 : 0.3))) : 0
    signal closed()
    onTabChanged: flick.contentY = 0
    function nextTab(d) { if (tabs.length) tab = (tab + d + tabs.length) % tabs.length }

    function scroll(px) {
        flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, flick.contentY + px))
    }
    onVisibleChanged: if (visible) { flick.contentY = 0; if (classic) intro.restart() }
    ParallelAnimation {
        id: intro
        NumberAnimation { target: card; property: "opacity"; from: 0; to: 1; duration: 150; easing.type: Easing.OutCubic }
        NumberAnimation { target: card; property: "scale"; from: 0.985; to: 1; duration: 190; easing.type: Easing.OutCubic }
    }

    // The shelf dims behind; a click outside closes. hoverEnabled + wheel: the pointer doesn't reach the shelf.
    Rectangle { anchors.fill: parent; color: Theme.c("#000000"); opacity: frame.classic ? 0.84 : 0.72; visible: !frame.full }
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
        visible: !frame.full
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
        width: frame.full ? parent.width : Math.min(parent.width - 80, frame.maxWidth)
        height: frame.full ? parent.height : Math.min(parent.height - 80, header.height + (frame.bodyHeight > 0 ? frame.bodyHeight : body.implicitHeight) + 64
                                              + (footerBar.visible ? footerBar.height : 0))
        radius: frame.full ? 0 : Theme.skin === "layers" ? 0 : 18
        color: frame.full ? Theme.paper : Theme.c("#141416")
        border.color: Theme.c("#2a2a2e")
        border.width: frame.full ? 0 : 1
        clip: true
        MouseArea { anchors.fill: parent; hoverEnabled: true }   // clicks on the card stay on it

        Loader { anchors.fill: parent; active: frame.full && frame.visible; sourceComponent: PanelSide { panel: frame } }
        // A thin red line along the top, as on the shelf.
        Rectangle {
            visible: !frame.full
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
            x: frame.sideW; y: frame.full ? 10 : 0
            width: parent.width - x
            height: headCol.implicitHeight + (frame.full ? 62 : 56)
            Column {
                id: headCol
                anchors.left: parent.left; anchors.right: closeBtn.left
                anchors.leftMargin: 40; anchors.rightMargin: 20
                anchors.verticalCenter: parent.verticalCenter
                spacing: 6
                Text {
                    width: parent.width; elide: Text.ElideRight
                    text: frame.full && frame.tabs.length ? frame.tabs[frame.tab] : frame.title
                    color: Theme.c("#f4f4f5"); font.family: Theme.family; font.pixelSize: Theme.px(30); font.weight: Theme.wt(Font.Bold)
                }
                Text {
                    visible: frame.subtitle !== ""
                    width: parent.width
                    text: frame.subtitle
                    wrapMode: Text.WordWrap
                    color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: Theme.px(15); lineHeight: 1.2
                }
                Row {   // the tabs
                    visible: frame.tabs.length > 0 && !frame.full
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
                                   color: parent.on ? Theme.written : Theme.c("#d4d4d8"); font.family: Theme.family; font.pixelSize: Theme.px(15); font.weight: Theme.wt(Font.DemiBold) }
                            MouseArea { id: tabMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                        onClicked: frame.tab = index }
                        }
                    }
                }
            }
            Rectangle {
                id: closeBtn
                anchors.right: parent.right; anchors.rightMargin: frame.full ? 48 : 28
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
            Rectangle { anchors.bottom: parent.bottom; x: 40; width: parent.width - 80; height: 1; color: Theme.c("#232326"); visible: !frame.full }
        }

        Flickable {
            id: flick
            anchors.top: header.bottom; anchors.bottom: footerBar.visible ? footerBar.top : parent.bottom
            anchors.left: parent.left; anchors.right: parent.right
            anchors.topMargin: frame.full ? 2 : 28; anchors.bottomMargin: footerBar.visible ? 8 : frame.full ? 40 : 36
            anchors.leftMargin: 40 + frame.sideW; anchors.rightMargin: 16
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
                width: frame.full ? Math.min(flick.width - 30, 1240) : flick.width - 30   // room for the scroll bar's strip (its left 6 px lie over the body's edge)
                spacing: 14
            }
        }

        // what scrolls fades out at the top and the bottom instead of being cut (Classic)
        Rectangle {
            visible: frame.classic && flick.contentY > 2
            anchors.top: flick.top; anchors.left: flick.left; anchors.right: flick.right; anchors.rightMargin: 24
            height: 26
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.c("#ff141416") }
                GradientStop { position: 1.0; color: Theme.c("#00141416") }
            }
        }
        Rectangle {
            visible: frame.classic && flick.contentHeight - flick.height - flick.contentY > 2
            anchors.bottom: flick.bottom; anchors.left: flick.left; anchors.right: flick.right; anchors.rightMargin: 24
            height: 34
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.c("#00141416") }
                GradientStop { position: 1.0; color: Theme.c("#ff141416") }
            }
        }

        Item {
            id: footerBar
            visible: footerRow.children.length > 0 || frame.hinted
            anchors.bottom: parent.bottom; anchors.bottomMargin: frame.full ? 24 : 0
            x: frame.sideW
            width: parent.width - x
            height: footerRow.children.length > 0 ? 76 : 60
            Rectangle { anchors.top: parent.top; x: 40; width: parent.width - 80; height: 1; color: Theme.c("#232326") }
            Row {   // what the buttons do: not buttons themselves
                id: hintRow
                visible: frame.hinted && footerRow.childrenRect.width + width + 110 < footerBar.width
                anchors.right: parent.right; anchors.rightMargin: 40
                anchors.verticalCenter: parent.verticalCenter
                spacing: 22
                Repeater {
                    model: frame.hints
                    Row {
                        required property var modelData
                        spacing: 8
                        Repeater {
                            model: modelData.cap2 ? [modelData.cap, modelData.cap2] : [modelData.cap]
                            Rectangle {
                                required property string modelData
                                anchors.verticalCenter: parent.verticalCenter
                                width: Math.max(28, capText.implicitWidth + 18); height: 28; radius: 14
                                color: Theme.c("#2c2c31")
                                Text { id: capText; anchors.centerIn: parent; text: parent.modelData; color: Theme.c("#f0f0f2")
                                       font.family: Theme.family; font.pixelSize: 14; font.weight: Font.DemiBold }
                            }
                        }
                        Text { anchors.verticalCenter: parent.verticalCenter; text: modelData.text; color: Theme.c("#9a9aa2")
                               font.family: Theme.family; font.pixelSize: 15 }
                    }
                }
            }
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
