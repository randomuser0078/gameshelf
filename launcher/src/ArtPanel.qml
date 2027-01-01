import QtQuick
import GameShelfTheme
import QtQuick.Dialogs

// A game's pictures: the cover (the case, and the cartridge unless it has a label of its own), the background (behind the
// shelf and the header inside the case) and the cartridge label. Each from a file, or from the game's own screenshots
// (F12 reports, F3 captures). backend.arts / setArt / clearArt / gameShots.
PanelFrame {
    id: panel
    property int gameIndex: -1
    property string gameTitle: ""
    property string picking: ""     // the slot the screenshot strip fills: cover, screenshot or label
    property var shots: []
    property string message: ""
    property bool failed: false

    title: qsTr("Pictures")
    menuHead: shortTitle(gameTitle)
    subtitle: qsTr("%1 · Choose a picture from a file, or one the game took (F12 or F3 while playing). It is copied into Game Shelf, so you can move or delete the original afterwards.").arg(gameTitle)
    maxWidth: 1140
    icon: "pic"

    readonly property var art: gameIndex >= 0 && backend.arts.length > gameIndex ? backend.arts[gameIndex] : ({})
    onVisibleChanged: if (visible) { message = ""; picking = ""; shots = backend.gameShots(gameIndex) }
    onGameIndexChanged: if (visible) { message = ""; picking = ""; shots = backend.gameShots(gameIndex) }

    function done(why, what) {
        failed = why !== ""
        message = why !== "" ? why : what
        picking = ""
    }

    FileDialog {
        id: dialog
        property string kind: ""
        title: qsTr("Choose a picture")
        nameFilters: [qsTr("Pictures (*.png *.jpg *.jpeg *.webp)"), qsTr("All files (*)")]
        onAccepted: panel.done(backend.setArt(panel.gameIndex, kind, selectedFile.toString()), qsTr("Picture changed."))
    }

    // One picture: a card with its preview, what it is for, and where to take it from.
    component Slot: Rectangle {
        id: slot
        property string kind
        property string heading
        property string use
        property real previewH
        property string fallback: ""   // what shows when it has none
        readonly property string current: panel.art ? panel.art[kind] || "" : ""
        readonly property bool active: panel.picking === slot.kind
        height: slotCol.implicitHeight + 36
        radius: 14
        color: active ? Theme.c("#1f1416") : Theme.c("#19191c")
        border.color: active ? Theme.c("#dc1f26") : Theme.c("#26262a"); border.width: active ? 1.5 : 1
        Column {
            id: slotCol
            x: 18; y: 18; width: parent.width - 36
            spacing: 12
            Item {
                width: parent.width; height: 22
                PanelHeading { text: slot.heading; topPadding: 0; width: parent.width - removeLink.width; anchors.verticalCenter: parent.verticalCenter }
                Text {   // Remove, as a quiet link in the corner
                    id: removeLink
                    visible: slot.current !== ""
                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Remove")
                    color: removeMouse.containsMouse ? Theme.c("#ff4d58") : Theme.c("#8a8a92")
                    font.family: Theme.family; font.pixelSize: Theme.px(13); font.weight: Theme.wt(Font.DemiBold)
                    MouseArea { id: removeMouse; anchors.fill: parent; anchors.margins: -6; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onClicked: panel.done(backend.clearArt(panel.gameIndex, slot.kind), qsTr("Picture removed.")) }
                }
            }
            Rectangle {   // the preview, on a dark checker-free well
                width: parent.width; height: slot.previewH
                radius: 10
                color: Theme.c("#0f0f11")
                border.color: Theme.c("#26262a"); border.width: 1
                clip: true
                Image {
                    id: img
                    anchors.fill: parent; anchors.margins: 1
                    source: slot.current || slot.fallback
                    fillMode: Image.PreserveAspectFit
                    sourceSize.width: 600
                    asynchronous: true
                    smooth: true; mipmap: true
                    opacity: slot.current ? 1 : 0.35
                }
                Rectangle {   // "none" / "uses the cover" label
                    visible: !slot.current
                    anchors.centerIn: parent
                    width: noneText.implicitWidth + 24; height: 30; radius: 15
                    color: Theme.c("#cc141416"); border.color: Theme.c("#3a3a40"); border.width: 1
                    Text { id: noneText; anchors.centerIn: parent
                           text: slot.fallback ? qsTr("Uses the cover") : qsTr("None yet")
                           color: Theme.c("#c8c8cc"); font.family: Theme.family; font.pixelSize: Theme.px(13); font.weight: Theme.wt(Font.DemiBold) }
                }
            }
            Text { width: parent.width; wrapMode: Text.WordWrap; text: slot.use; color: Theme.c("#8a8a92")
                   font.family: Theme.family; font.pixelSize: Theme.px(13); lineHeight: 1.2 }
            Row {
                id: btnRow
                width: parent.width
                spacing: 8
                PanelButton { width: (btnRow.width - btnRow.spacing) / 2; label: qsTr("Choose file…"); onClicked: { dialog.kind = slot.kind; dialog.open() } }
                PanelButton { width: (btnRow.width - btnRow.spacing) / 2; label: qsTr("From the game"); on: slot.active
                              onClicked: panel.picking = slot.active ? "" : slot.kind }
            }
        }
    }

    PanelNote { text: panel.message; failed: panel.failed }

    Row {
        id: slots
        width: parent.width
        spacing: 16
        readonly property real w: (width - 2 * spacing) / 3
        Slot { width: slots.w; kind: "cover"; heading: qsTr("COVER"); previewH: 280
               use: qsTr("The front of the case. Portrait, like a real cover (about 5:8); other shapes are cropped.") }
        Slot { width: slots.w; kind: "screenshot"; heading: qsTr("BACKGROUND"); previewH: 280
               use: qsTr("Behind the shelf when the game is chosen, and the header inside its case. Wide (16:9).") }
        Slot { width: slots.w; kind: "label"; heading: qsTr("CARTRIDGE LABEL"); previewH: 280
               fallback: panel.art ? panel.art.cover || "" : ""
               use: qsTr("The picture on the cartridge in the open case. Optional: without one, the cover is used.") }
    }

    // The game's own screenshots, for the slot being filled.
    Column {
        visible: panel.picking !== ""
        width: parent.width
        spacing: 10
        PanelHeading {
            text: qsTr("THE GAME'S SCREENSHOTS")
            detail: qsTr("Click one to use it as the %1.").arg(panel.picking === "cover" ? qsTr("cover") : panel.picking === "screenshot" ? qsTr("background") : qsTr("cartridge label"))
        }
        Rectangle {
            visible: panel.shots.length === 0
            width: parent.width; height: 64; radius: 12
            color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
            Text { anchors.centerIn: parent; width: parent.width - 40; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                   text: qsTr("None yet. While playing, press F3 for a screenshot or F12 for a report; they show up here.")
                   color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: Theme.px(14) }
        }
        Flow {
            width: parent.width
            spacing: 10
            Repeater {
                model: panel.shots
                Rectangle {
                    required property var modelData
                    width: 208; height: 117; radius: 8
                    color: Theme.c("#0f0f11")
                    border.color: shotMouse.containsMouse ? Theme.c("#dc1f26") : Theme.c("#26262a"); border.width: shotMouse.containsMouse ? 2 : 1
                    clip: true
                    Image { anchors.fill: parent; anchors.margins: 1; source: modelData; fillMode: Image.PreserveAspectCrop
                            sourceSize.width: 416; asynchronous: true }
                    MouseArea {
                        id: shotMouse
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: panel.done(backend.setArt(panel.gameIndex, panel.picking, modelData), qsTr("Picture changed."))
                    }
                }
            }
        }
    }
}
