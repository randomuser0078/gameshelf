import QtQuick

import GameShelfTheme
// What this PC has and lacks (backend.setup, from tools/setup_check.py): grouped "To play" / "To add games" / "Only for
// .nsp game files", one row per check with its mark, name and what was found; a missing one also shows what to do,
// as selectable text so a command can be copied. Rows turn from "checking" to their answer one after another, so the
// first run reads as the PC being looked over. Used on the welcome stage (Main.qml) and in SetupPanel.
Column {
    id: list
    property var setup: backend.setup
    property bool checking: backend.checkingSetup
    property real fontPx: 15
    // only these groups (the welcome splits them in two columns); empty = all
    property var only: []
    // rows shown before this list in reading order: its rows start answering after those (one pass over the PC)
    property int lead: 0
    property bool showWaiting: true   // "Looking at this PC…" before the first report (one column says it)
    signal changeFolder()             // the Games folder row's "Change folder…" (Main.qml opens the folder picker)
    signal changeGameFiles()          // the Game files line's "Choose / Change folder…"
    property bool showGameFiles: true // the Game files line under the games folder
    property bool problemsOnly: false // only what is missing or needs a look (the welcome's This PC step)
    property var skip: []             // check ids left out (the welcome has its own Games folder step)
    spacing: 4

    // the folder lines' explanation and link (under the Games folder row)
    component FolderNote: Text {
        property real indent: 0
        x: indent
        width: parent ? parent.width - indent : 0
        wrapMode: Text.WordWrap
        color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: list.fontPx - 2
    }
    component FolderLink: Text {
        id: fl
        property real indent: 0
        signal clicked()
        x: indent
        bottomPadding: 6
        color: flMouse.containsMouse ? Theme.c("#ff5a66") : Theme.c("#ff3d4a")
        font.family: Theme.family; font.pixelSize: list.fontPx - 1; font.weight: Theme.wt(Font.DemiBold)
        font.underline: flMouse.containsMouse
        MouseArea { id: flMouse; anchors.fill: parent; anchors.margins: -4; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: fl.clicked() }
    }

    readonly property var groups: [
        { key: "play", head: qsTr("TO PLAY") },
        { key: "add", head: qsTr("TO ADD GAMES") },
        { key: "add-nsp", head: qsTr("ONLY FOR .NSP GAME FILES") }
    ]
    // the rows, in group order; the check itself failing (no Python, a crash) is one row with what it said
    readonly property var rows: {
        const s = list.setup || {}
        if (s.error !== undefined)
            return [{ id: "check", title: qsTr("The setup check"), state: "missing", detail: s.error, fix: s.detail || "", for: "play" }]
        const all = s.checks || []
        let out = []
        for (const g of groups)
            if (list.only.length === 0 || list.only.indexOf(g.key) >= 0)
                for (const c of all)
                    if ((c.for || "play") === g.key && list.skip.indexOf(c.id) < 0
                            && (!list.problemsOnly || c.state === "missing" || c.state === "warn"))
                        out.push(c)
        return out
    }
    // how many rows show their answer: counts up after each new report (rows past it still say "checking")
    property int revealed: 0
    onRowsChanged: { revealed = -lead; reveal.restart() }
    onCheckingChanged: if (checking) { revealed = -lead; reveal.stop() }
    Timer {
        id: reveal
        interval: 110; repeat: true
        onTriggered: { list.revealed += 1; if (list.revealed >= list.rows.length) stop() }
    }
    // a report is in (or the check itself failed) and every row of this list shows its answer; a list with no rows of
    // its own (the other column has them all) is done as soon as the report is in
    readonly property bool reported: !!list.setup && (list.setup.checks !== undefined || list.setup.error !== undefined)
    readonly property bool done: !checking && reported && revealed >= rows.length

    // Before the first report: the checks' names are not known yet, so a single line
    Row {
        visible: list.showWaiting && list.rows.length === 0 && !list.reported
        spacing: 12
        SetupMark { state_: "checking"; anchors.verticalCenter: parent.verticalCenter }
        Text { text: qsTr("Looking at this PC…"); color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: list.fontPx
               anchors.verticalCenter: parent.verticalCenter }
    }

    Repeater {
        model: list.rows.length
        Column {
            id: row
            required property int index
            readonly property var c: list.rows[index]
            readonly property bool shown: index < list.revealed && !list.checking
            readonly property string st: shown ? (c.state || "info") : "checking"
            readonly property bool groupStart: index === 0 || (list.rows[index - 1].for || "play") !== (c.for || "play")
            width: list.width
            spacing: 2
            Text {
                visible: row.groupStart
                topPadding: row.index === 0 ? 0 : 14
                bottomPadding: 6
                text: { for (const g of list.groups) if (g.key === (row.c.for || "play")) return g.head; return "" }
                color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(12); font.weight: Theme.wt(Font.Bold); font.letterSpacing: 1.8
            }
            Item {
                width: parent.width
                height: Math.max(mark.height, line.implicitHeight) + 6
                SetupMark { id: mark; state_: row.st; y: 3 }
                Text {
                    id: line
                    x: mark.width + 14; y: 3 + (mark.height - font.pixelSize * 1.4) / 2
                    width: parent.width - x
                    wrapMode: Text.WordWrap; textFormat: Text.StyledText
                    text: "<b>" + row.c.title + "</b>&nbsp;&nbsp;<font color=\"" + (row.shown ? Theme.hex("#9a9aa2") : Theme.hex("#5e5e66")) + "\">"
                          + (row.shown ? (row.c.detail || "").replace(/&/g, "&amp;").replace(/</g, "&lt;") : qsTr("checking…")) + "</font>"
                    color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: list.fontPx
                }
            }
            // what to do: only for what is missing or needs a look, as text that can be selected and copied
            TextEdit {
                visible: row.shown && row.c.fix !== "" && row.st !== "ok"
                x: mark.width + 14
                width: parent.width - x
                bottomPadding: 6
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.WordWrap
                text: "→ " + row.c.fix
                color: row.st === "missing" ? Theme.c("#ffb3b8") : Theme.c("#c8c8cc")
                selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
                font.family: Theme.family; font.pixelSize: list.fontPx - 1
            }
            // the two folders, told apart (2026-12-02): the games folder is where Game Shelf BUILDS the playable games; the
            // game files are the person's own dumps, which Add Game lists. Each says what it is for and can be changed here
            FolderNote {
                indent: mark.width + 14
                visible: row.shown && row.c.id === "games"
                text: qsTr("Where Game Shelf builds and keeps your playable games. Most take 5 to 25 GB, the largest over 60 GB.")
            }
            FolderLink {
                indent: mark.width + 14
                visible: row.shown && row.c.id === "games" && !backend.buildsFolderFixed
                text: qsTr("Change folder…")
                onClicked: list.changeFolder()
            }
            // Game files: not a check (nothing is missing without it), so it is drawn here, under the games folder
            Item {
                visible: row.shown && row.c.id === "games" && list.showGameFiles
                width: parent.width
                height: filesLine.implicitHeight + 10
                SetupMark { id: filesMark; y: 7; state_: backend.packageFolder !== "" ? "ok" : "info" }
                Text {
                    id: filesLine
                    x: filesMark.width + 14; y: 7 + (filesMark.height - font.pixelSize * 1.4) / 2
                    width: parent.width - x
                    wrapMode: Text.WordWrap; textFormat: Text.StyledText
                    text: "<b>" + qsTr("Game files") + "</b>&nbsp;&nbsp;<font color=\"" + Theme.hex("#9a9aa2") + "\">"
                          + (backend.packageFolder === "" ? qsTr("not chosen yet")
                             : backend.packageFolder.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                               + (backend.foundPackages.length === 1 ? qsTr(", 1 game file") : backend.foundPackages.length > 1
                                  ? qsTr(", %1 game files").arg(backend.foundPackages.length) : qsTr(", none in it yet")))
                          + "</font>"
                    color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: list.fontPx
                }
            }
            FolderNote {
                indent: mark.width + 14
                visible: row.shown && row.c.id === "games" && list.showGameFiles
                text: qsTr("Where you keep the games you dumped from your console (.nup, .nsp). Add Game lists them for you. Can be any folder, even another drive.")
            }
            FolderLink {
                indent: mark.width + 14
                visible: row.shown && row.c.id === "games" && list.showGameFiles
                text: backend.packageFolder === "" ? qsTr("Choose folder…") : qsTr("Change folder…")
                onClicked: list.changeGameFiles()
            }
        }
    }
}
