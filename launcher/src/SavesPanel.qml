import QtQuick
import GameShelfTheme
import QtCore
import QtQuick.Dialogs

// A game's earlier saves (the snapshots taken before each start, tools/prelaunch.py): pick one to put back. The save it
// replaces is kept as a snapshot too, so a restore can always be undone. backend.listSaves / backend.restoreSave.
PanelFrame {
    id: panel
    property int gameIndex: -1
    property string gameTitle: ""
    property var saves: []
    property string pending: ""     // the snapshot waiting for "Yes, put it back"
    property string message: ""
    property bool failed: false
    property string importFile: ""  // b28: the file waiting for "Yes, use this save"

    title: qsTr("Earlier saves")
    menuHead: shortTitle(gameTitle)
    subtitle: qsTr("%1 · Game Shelf keeps a copy of your save each time the game starts, if it changed (the last 10 are kept). Putting one back keeps your current save here too, so you can always return to it.").arg(gameTitle)
    maxWidth: 860
    icon: "save"

    function load() { saves = gameIndex >= 0 ? backend.listSaves(gameIndex) : []; pending = ""; importFile = "" }
    // visible and gameIndex follow the same value in Main: whichever changes last loads the list
    onVisibleChanged: if (visible) { message = ""; load() }
    onGameIndexChanged: if (visible) { message = ""; load() }

    function when(iso) {
        const d = new Date(iso), now = new Date()
        const day = d.toDateString() === now.toDateString() ? qsTr("Today")
                  : new Date(now - 86400000).toDateString() === d.toDateString() ? qsTr("Yesterday")
                  : Qt.formatDate(d, "ddd MMM d")
        return day + ", " + Qt.formatTime(d, "h:mm AP")
    }

    PanelNote { text: panel.message; failed: panel.failed }

    // b28: the save into one file (to keep, or to take to another PC), and an exported save back in. The tool's reasons come in
    // lower case ("this save is from another game (...)"): shown with a capital
    function say(why, done) {
        failed = why !== ""
        message = why !== "" ? why.charAt(0).toUpperCase() + why.slice(1) : done
    }
    function fileName(url) { const p = decodeURIComponent(url.toString()); return p.substring(p.lastIndexOf("/") + 1) }
    FileDialog {
        id: exportPicker
        title: qsTr("Export the save of %1").arg(panel.gameTitle)
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Saved game (*.tar.gz)")]
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        // the suggested name: title, date and time (2026-12-15: with the date alone a second export on the same day, or the
        // same game's from another install, proposed replacing the first). Made when the browser opens, so the time is now's.
        // No ':' (the title's or the time's): not allowed on the drives a save is carried on
        function suggest() {
            selectedFile = currentFolder + "/" + encodeURIComponent(panel.gameTitle.replace(/[\/:]/g, "-").replace(/-\s+/g, " - ").replace(/\s+/g, " ")
                           + " save " + Qt.formatDateTime(new Date(), "yyyy-MM-dd HH.mm") + ".tar.gz")
        }
        onAccepted: {
            const why = backend.exportSave(panel.gameIndex, selectedFile.toString())
            panel.say(why, qsTr("Exported to %1. Import it here, or on another PC, to put this save back.").arg(panel.fileName(selectedFile)))
        }
    }
    FileDialog {
        id: importPicker
        title: qsTr("Import a save for %1").arg(panel.gameTitle)
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Saved game (*.tar.gz)"), qsTr("All files (*)")]
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: { panel.importFile = selectedFile.toString(); panel.pending = ""; panel.message = "" }
    }
    Row {
        spacing: 10
        visible: panel.importFile === ""
        PanelButton { label: qsTr("Export this save…"); enabled_: !backend.busy; onClicked: { panel.message = ""; exportPicker.suggest(); exportPicker.open() } }
        PanelButton { label: qsTr("Import a save…"); enabled_: !backend.busy; onClicked: { panel.message = ""; importPicker.open() } }
    }
    // the import asked first, as Put back is
    Rectangle {
        visible: panel.importFile !== ""
        width: parent.width; height: Math.max(72, importCol.implicitHeight + 28); radius: 12
        color: Theme.c("#1f1416"); border.color: Theme.c("#dc1f26"); border.width: 1.5
        Column {
            id: importCol
            // both sides anchored: with only the right one the column had no width, so its two lines (as wide as it) drew nothing
            anchors.left: parent.left; anchors.leftMargin: 18; anchors.right: importActions.left; anchors.rightMargin: 12; anchors.verticalCenter: parent.verticalCenter
            spacing: 3
            Text { width: parent.width; elide: Text.ElideMiddle; text: panel.fileName(panel.importFile); color: Theme.c("#ececee")
                   font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
            Text { width: parent.width; wrapMode: Text.WordWrap; text: qsTr("Use this save? Your current save is kept in this list.")
                   color: Theme.c("#ff8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13) }
        }
        Row {
            id: importActions
            anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            PanelButton { label: qsTr("Cancel"); onClicked: panel.importFile = "" }
            PanelButton {
                primary: true
                label: qsTr("Yes, use this save")
                onClicked: {
                    const why = backend.importSave(panel.gameIndex, panel.importFile)
                    const name = panel.fileName(panel.importFile)
                    panel.load()
                    panel.say(why, qsTr("Done: the save from %1 is in use. Your previous save is kept in this list.").arg(name))
                }
            }
        }
    }

    // Nothing kept yet.
    Rectangle {
        visible: panel.saves.length === 0
        width: parent.width; height: 96; radius: 12
        color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        Column {
            anchors.centerIn: parent
            spacing: 4
            Text { anchors.horizontalCenter: parent.horizontalCenter; text: qsTr("No earlier saves yet")
                   color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
            Text { anchors.horizontalCenter: parent.horizontalCenter; text: qsTr("The first one is kept the next time you start the game.")
                   color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: Theme.px(14) }
        }
    }

    PanelHeading { visible: panel.saves.length > 0; text: qsTr("KEPT SAVES · NEWEST FIRST"); topPadding: 0 }
    Repeater {
        model: panel.saves
        Rectangle {
            required property var modelData
            required property int index
            readonly property bool asking: panel.pending === modelData.name
            width: parent ? parent.width : 0
            height: Math.max(72, rowCol.implicitHeight + 28)
            radius: 12
            color: asking ? Theme.c("#1f1416") : (rowMouse.containsMouse ? Theme.c("#1e1e22") : Theme.c("#19191c"))
            border.color: asking ? Theme.c("#dc1f26") : (rowMouse.containsMouse ? Theme.c("#34343a") : Theme.c("#26262a"))
            border.width: asking ? 1.5 : 1
            Behavior on color { ColorAnimation { duration: 120 } }
            MouseArea { id: rowMouse; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }

            Rectangle {   // a small save icon: a rounded square with the number
                id: badge
                x: 16; anchors.verticalCenter: parent.verticalCenter
                width: 40; height: 40; radius: 10
                color: modelData.current ? Theme.c("#16301f") : Theme.c("#232327")
                border.color: modelData.current ? Theme.c("#2f9e5a") : Theme.c("#33333a"); border.width: 1
                Text { anchors.centerIn: parent; text: index + 1; color: modelData.current ? Theme.c("#3ccf7a") : Theme.c("#a8a8b0")
                       font.family: Theme.family; font.pixelSize: Theme.px(15); font.weight: Theme.wt(Font.Bold) }
            }
            Column {
                id: rowCol
                anchors.left: badge.right; anchors.leftMargin: 14; anchors.right: actions.left; anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3
                Row {
                    spacing: 10
                    // a labelled snapshot (the no-cheats snapshot, kept for good): its name first, the time after it
                    Text { text: modelData.label ? qsTr("%1 · %2").arg(modelData.label).arg(panel.when(modelData.saved || modelData.taken)) : panel.when(modelData.saved || modelData.taken); color: Theme.c("#ececee")
                           font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
                    Rectangle {
                        visible: !!modelData.current
                        anchors.verticalCenter: parent.verticalCenter
                        width: curText.implicitWidth + 14; height: 20; radius: 10
                        color: Theme.c("#16301f")
                        Text { id: curText; anchors.centerIn: parent; text: qsTr("Same as now"); color: Theme.c("#3ccf7a")
                               font.family: Theme.family; font.pixelSize: Theme.px(12); font.weight: Theme.wt(Font.Bold) }
                    }
                }
                Text {
                    width: parent.width; wrapMode: Text.WordWrap
                    text: asking ? qsTr("Put this save back? Your current save is kept in this list.")
                                 : (modelData.files === 1 ? qsTr("Kept %1 · 1 file, %2 KB").arg(panel.when(modelData.taken)) : qsTr("Kept %1 · %2 files, %3 KB").arg(panel.when(modelData.taken)).arg(modelData.files)).arg(Math.max(1, Math.round(modelData.bytes / 1024)))
                    color: asking ? Theme.c("#ff8a92") : Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13)
                }
            }
            Row {
                id: actions
                anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                PanelButton {
                    visible: !asking
                    label: qsTr("Put back")
                    enabled_: !modelData.current && !backend.busy
                    onClicked: { panel.pending = modelData.name; panel.importFile = ""; panel.message = "" }
                }
                PanelButton { visible: asking; label: qsTr("Cancel"); onClicked: panel.pending = "" }
                PanelButton {
                    visible: asking
                    primary: true
                    label: qsTr("Yes, put it back")
                    onClicked: {
                        const why = backend.restoreSave(panel.gameIndex, modelData.name)
                        panel.failed = why !== ""
                        panel.message = why !== "" ? why : qsTr("Done: the save from %1 is back. Your previous save is the newest one in this list.").arg(panel.when(modelData.saved || modelData.taken))
                        panel.load()
                    }
                }
            }
        }
    }
}
