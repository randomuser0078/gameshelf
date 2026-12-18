import QtQuick
import GameShelfTheme
import QtQuick.Dialogs

// What the Add Game case holds in its tray: choose a game package, see what it is, build it, and follow
// the build (it runs on its own: the shelf can close meanwhile and finds it again when it opens).
// Everything comes from backend: identifyPackage / addInfo, startAdd / addStatus / adding, cancelAdd, clearAdd.
Item {
    id: panel
    property real reveal: 1
    signal finished()

    readonly property var info: backend.addInfo
    readonly property var st: backend.addStatus
    readonly property string state_: st && st.state ? st.state : ""
    readonly property string view: backend.adding || state_ === "running" || state_ === "starting" || state_ === "preparing" ? "progress"
                                  : state_ === "done" ? "done"
                                  : state_ === "failed" ? "failed"
                                  : backend.identifying ? "reading"
                                  : info && info.error ? "badfile"
                                  : info && info.name ? "info"
                                  : backend.packageFolder !== "" ? "list"
                                  : "choose"

    function choose() {
        if (view === "choose" || view === "list" || view === "info" || view === "badfile")
            dialog.open()
    }
    function chooseFolder() { folderError = ""; folderDialog.open() }
    property string folderError: ""
    // the list of game files is looked over again each time it shows (new files, a game added meanwhile)
    onViewChanged: if (view === "list" && visible) backend.scanPackages()
    onVisibleChanged: if (view === "list" && visible) backend.scanPackages()
    FolderDialog {
        id: folderDialog
        title: qsTr("Choose the folder with your game files")
        currentFolder: backend.packageFolder !== "" ? "file://" + backend.packageFolder : backend.gamesFolder
        onAccepted: panel.folderError = backend.setPackageFolder(selectedFolder.toString())
    }

    FileDialog {
        id: dialog
        title: qsTr("Choose a game file")
        currentFolder: backend.gamesFolder
        nameFilters: [qsTr("Game files (*.nup *.nsp)"), qsTr("All files (*)")]
        onAccepted: backend.identifyPackage(selectedFile.toString())
    }

    // Seconds since the build started, for the "running for" line.
    property int elapsed: 0
    Timer {
        interval: 1000; repeat: true; running: panel.view === "progress"
        triggeredOnStart: true
        onTriggered: {
            const t = panel.st && panel.st.started ? Date.parse(panel.st.started) : NaN
            panel.elapsed = isNaN(t) ? 0 : Math.max(0, Math.round((Date.now() - t) / 1000))
        }
    }
    // The steps' names as the failed view says them, and the test run's verdict colours.
    readonly property var stepWords: ({ identify: qsTr("reading the game file"), profile: qsTr("finding its settings"),
                                        build: qsTr("recompiling"), capture: qsTr("the test run"),
                                        shaders: qsTr("translating the shaders"), shelf: qsTr("putting it on the shelf") })
    readonly property var health: st && st.health ? st.health : null
    function healthColor(v) { return v === "starts" ? Theme.c("#2f8f4f") : v === "problems" ? Theme.c("#9a5a00") : Theme.c("#b3000e") }

    function clock(s) {
        const m = Math.floor(s / 60)
        return m >= 60 ? qsTr("%1 h %2 min").arg(Math.floor(m / 60)).arg(m % 60) : m > 0 ? qsTr("%1 min").arg(m) : qsTr("%1 s").arg(s)
    }

    opacity: reveal

    // The paper card all of it is printed on.
    Rectangle {
        id: paper
        anchors.fill: parent
        radius: 18
        color: Theme.c("#fbf7ef")
        border.color: Theme.c("#5c0006")
        border.width: 4
    }

    component Button: Rectangle {
        id: b
        property string label
        property bool primary: true
        signal clicked()
        width: Math.max(150, t.implicitWidth + 44); height: 58
        radius: 29
        color: primary ? (m.pressed ? Theme.c("#a5000c") : m.containsMouse ? Theme.c("#ff2a37") : Theme.c("#dc1f26")) : (m.containsMouse ? Theme.c("#efe6d6") : "transparent")
        border.color: primary ? Theme.c("#5c0006") : Theme.c("#c9bca6")
        border.width: 3
        Text {
            id: t
            anchors.centerIn: parent
            text: b.label
            color: b.primary ? Theme.c("white") : Theme.c("#5c4f40")
            font.family: "Noto Sans"; font.pixelSize: 22; font.weight: Font.Black; font.letterSpacing: 1
        }
        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: b.clicked() }
    }
    component Heading: Text {
        width: parent ? parent.width : 0
        wrapMode: Text.WordWrap
        color: Theme.c("#1f1b17")
        font.family: "Noto Sans"; font.pixelSize: 30; font.weight: Font.Black
        lineHeight: 1.05
    }
    component Body: Text {
        width: parent ? parent.width : 0
        wrapMode: Text.WordWrap
        color: Theme.c("#4a4137")
        font.family: "Noto Sans"; font.pixelSize: 19
        lineHeight: 1.15
    }
    component Small: Text {
        width: parent ? parent.width : 0
        wrapMode: Text.WordWrap
        color: Theme.c("#8b8174")
        font.family: "Noto Sans"; font.pixelSize: 15; font.weight: Font.Bold; font.letterSpacing: 1.5
    }

    Item {
        anchors.fill: parent
        anchors.margins: 30

        // 1. Nothing chosen yet: one big button.
        Column {
            visible: panel.view === "choose"
            anchors.centerIn: parent
            width: parent.width
            spacing: 22
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: "+"
                color: Theme.c("#dc1f26")
                font.family: "Noto Sans"; font.pixelSize: 150; font.weight: Font.Black
                height: 150
                verticalAlignment: Text.AlignVCenter
            }
            Heading { text: qsTr("Add a game"); horizontalAlignment: Text.AlignHCenter }
            Body { text: qsTr("Choose the folder where you keep the games you dumped from your own console (.nup or .nsp): Game Shelf lists them here."); horizontalAlignment: Text.AlignHCenter }
            Button { anchors.horizontalCenter: parent.horizontalCenter; label: qsTr("CHOOSE FOLDER"); onClicked: panel.chooseFolder() }
            Body { text: panel.folderError; visible: text !== ""; color: Theme.c("#b3000e"); font.pixelSize: 16; horizontalAlignment: Text.AlignHCenter }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("or choose one file")
                color: oneMouse.containsMouse ? Theme.c("#dc1f26") : Theme.c("#8b8174")
                font.family: "Noto Sans"; font.pixelSize: 17; font.weight: Font.Bold; font.underline: oneMouse.containsMouse
                MouseArea { id: oneMouse; anchors.fill: parent; anchors.margins: -8; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onClicked: panel.choose() }
            }
        }

        // 1b. The game files in the person's folder (2026-12-02): each one read in the background; pick one to add it.
        Item {
            visible: panel.view === "list"
            anchors.fill: parent
            readonly property var found: backend.foundPackages
            Column {
                id: listHead
                width: parent.width
                spacing: 4
                Small { text: qsTr("YOUR GAME FILES") }
                Row {
                    width: parent.width
                    spacing: 12
                    Text {
                        width: parent.width - changeLink.width - 12
                        text: backend.packageFolder.replace(/^\/home\/[^/]+/, "~")
                        elide: Text.ElideMiddle
                        color: Theme.c("#4a4137"); font.family: "Noto Sans"; font.pixelSize: 16
                    }
                    Text {
                        id: changeLink
                        text: qsTr("Change")
                        color: chMouse.containsMouse ? Theme.c("#ff2a37") : Theme.c("#dc1f26")
                        font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.Bold; font.underline: chMouse.containsMouse
                        MouseArea { id: chMouse; anchors.fill: parent; anchors.margins: -8; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.chooseFolder() }
                    }
                }
                Text { text: panel.folderError; visible: text !== ""; width: parent.width; wrapMode: Text.WordWrap
                       color: Theme.c("#b3000e"); font.family: "Noto Sans"; font.pixelSize: 15 }
            }
            ListView {
                id: files
                anchors.top: listHead.bottom; anchors.topMargin: 14
                anchors.bottom: listFoot.top; anchors.bottomMargin: 12
                width: parent.width
                clip: true
                spacing: 8
                boundsBehavior: Flickable.StopAtBounds
                model: parent.found
                delegate: Rectangle {
                    id: fileRow
                    required property var modelData
                    readonly property var f: modelData
                    readonly property bool usable: !f.checking   // a file that can't be read opens its full reason
                    width: files.width
                    height: 84
                    radius: 12
                    color: rowMouse.containsMouse && usable ? Theme.c("#f3ead9") : Theme.c("#f7f1e6")
                    border.color: rowMouse.containsMouse && usable ? Theme.c("#dc1f26") : Theme.c("#e3d8c5"); border.width: 2
                    opacity: f.onShelf ? 0.62 : 1
                    Rectangle {   // the cover, or a plain card while it isn't known
                        id: thumb
                        x: 10; y: 10; width: 46; height: 64; radius: 4
                        color: Theme.c("#e3d8c5"); clip: true
                        Image { anchors.fill: parent; source: fileRow.f.cover ? "file://" + fileRow.f.cover : ""; fillMode: Image.PreserveAspectCrop
                                asynchronous: true; sourceSize.width: 92 }
                        Text { anchors.centerIn: parent; visible: !fileRow.f.cover; text: fileRow.f.error ? "!" : "…"
                               color: fileRow.f.error ? Theme.c("#b3000e") : Theme.c("#8b8174"); font.family: "Noto Sans"; font.pixelSize: 24; font.weight: Font.Black }
                    }
                    Column {
                        x: thumb.x + thumb.width + 14
                        width: parent.width - x - 14
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 3
                        Text {
                            width: parent.width; elide: Text.ElideRight
                            text: fileRow.f.name || fileRow.f.file
                            color: Theme.c("#1f1b17"); font.family: "Noto Sans"; font.pixelSize: 18; font.weight: Font.Bold
                        }
                        Text {
                            width: parent.width; elide: Text.ElideRight
                            text: fileRow.f.checking ? qsTr("Reading…")
                                : fileRow.f.error ? (fileRow.f.incomplete ? qsTr("Incomplete copy") : /keys/i.test(fileRow.f.error) ? qsTr("Needs console keys") : qsTr("Can't be read")) + "  ·  " + qsTr("click for why")
                                : fileRow.f.onShelf ? qsTr("On the shelf")
                                : qsTr("Ready to add") + "  ·  " + qsTr("%1 GB").arg(fileRow.f.sizeGB.toFixed(1))
                            color: fileRow.f.error ? Theme.c("#b3000e") : fileRow.f.onShelf || fileRow.f.checking ? Theme.c("#8b8174") : Theme.c("#2f8f4f")
                            font.family: "Noto Sans"; font.pixelSize: 15; font.weight: Font.DemiBold
                        }
                    }
                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent; hoverEnabled: true
                        cursorShape: fileRow.usable ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: if (fileRow.usable) backend.identifyPackage(fileRow.f.path)
                    }
                }
                // nothing there
                Column {
                    visible: files.count === 0
                    anchors.centerIn: parent
                    width: parent.width
                    spacing: 10
                    Body { text: qsTr("No game files here yet"); horizontalAlignment: Text.AlignHCenter; font.weight: Font.Bold }
                    Body { text: qsTr("Put your .nup or .nsp files in this folder, or choose another."); font.pixelSize: 16
                           horizontalAlignment: Text.AlignHCenter; color: Theme.c("#6d6255") }
                }
            }
            Row {
                id: listFoot
                anchors.bottom: parent.bottom
                spacing: 12
                Button { label: qsTr("OTHER FILE"); primary: false; onClicked: panel.choose() }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: backend.scanning
                    text: qsTr("Reading the files…")
                    color: Theme.c("#8b8174"); font.family: "Noto Sans"; font.pixelSize: 15
                }
            }
        }

        // 2. Reading it.
        Column {
            visible: panel.view === "reading"
            anchors.centerIn: parent
            width: parent.width
            spacing: 16
            Heading { text: qsTr("Reading the game file…"); horizontalAlignment: Text.AlignHCenter }
            Body { text: panel.info && panel.info.package ? panel.info.package.split("/").pop() : ""; horizontalAlignment: Text.AlignHCenter; elide: Text.ElideMiddle; wrapMode: Text.NoWrap }
        }

        // 3. Not a game this can use.
        Column {
            visible: panel.view === "badfile"
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            spacing: 16
            Heading { text: qsTr("That file can't be used"); color: Theme.c("#b3000e") }
            // the file's path is on its own line below, not inside the sentence
            Body { text: panel.info && panel.info.error ? panel.info.error.split(panel.info.package + ": ").join("").split(panel.info.package).join(qsTr("the file")) : "" }
            Body { text: panel.info && panel.info.package ? panel.info.package.split("/").pop() : ""; font.pixelSize: 15; color: Theme.c("#8b8174")
                   elide: Text.ElideMiddle; wrapMode: Text.NoWrap }
            Body { text: panel.info && panel.info.detail ? panel.info.detail : ""; font.pixelSize: 16; color: Theme.c("#6d6255") }
            Row {
                spacing: 12
                Button { label: qsTr("BACK"); onClicked: backend.clearAdd() }
                Button { label: qsTr("OTHER FILE"); primary: false; onClicked: panel.choose() }
            }
        }

        // 4. What it is, and the button that builds it.
        Column {
            visible: panel.view === "info"
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            spacing: 14
            Small { text: qsTr("FOUND") }
            Heading { text: panel.info && panel.info.name ? panel.info.name : "" }
            Body {
                font.pixelSize: 17
                text: !panel.info || !panel.info.titleId ? "" :
                      qsTr("Title %1").arg(panel.info.titleId) + "\n" +
                      (panel.info.profile === "ours" ? qsTr("Known game: its settings are ready.")
                       : panel.info.profile === "nxnative" ? qsTr("Game Shelf has settings for this game.")
                       : qsTr("Game Shelf has not seen this game before. It is built on general settings, so it may not run yet."))
            }
            Body {
                visible: panel.info && panel.info.built === true
                text: qsTr("It is built already. Rebuild compiles it again (saves and settings stay).")
                color: Theme.c("#9a5a00")
            }
            Body {
                font.pixelSize: 16; color: Theme.c("#6d6255")
                text: qsTr("The build takes 10 to 60 minutes and keeps the PC busy. You can play or close the shelf meanwhile.")
            }
            Row {
                spacing: 12
                Button {
                    label: panel.info && panel.info.built ? qsTr("REBUILD") : qsTr("BUILD")
                    onClicked: backend.startAdd(panel.info && panel.info.built === true)
                }
                Button { label: qsTr("BACK"); primary: false; onClicked: backend.clearAdd() }
            }
        }

        // 5. Building.
        Column {
            visible: panel.view === "progress"
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            spacing: 14
            Small { text: panel.st && panel.st.step ? qsTr("STEP %1 OF %2").arg(panel.st.step).arg(panel.st.steps) : qsTr("STARTING") }
            Heading { text: panel.st && panel.st.title ? panel.st.title : (panel.info && panel.info.name ? panel.info.name : "") }
            Body { text: panel.st && panel.st.message ? panel.st.message : "" }
            Rectangle {
                width: parent.width; height: 22; radius: 11
                color: Theme.c("#eadfcd"); border.color: Theme.c("#c9bca6"); border.width: 2
                Rectangle {
                    x: 3; y: 3; height: parent.height - 6; radius: 8
                    width: Math.max(16, (parent.width - 6) * Math.min(1, (panel.st && panel.st.percent ? panel.st.percent : 0) / 100))
                    color: Theme.c("#dc1f26")
                    Behavior on width { NumberAnimation { duration: 600; easing.type: Easing.OutCubic } }
                }
            }
            Body { font.pixelSize: 16; color: Theme.c("#6d6255"); text: panel.st && panel.st.detail ? panel.st.detail : " " }
            Small { text: qsTr("RUNNING FOR %1").arg(panel.clock(panel.elapsed).toUpperCase()) }
            Repeater {
                model: panel.st && panel.st.warnings ? panel.st.warnings : []
                Body { required property string modelData; text: "⚠ " + modelData; font.pixelSize: 15; color: Theme.c("#9a5a00") }
            }
            // the last step (shaders, textures): the game is on the shelf and can be played; Play, or this button, stops the
            // step and the background catch-up finishes it later (2026-12-03)
            Body {
                visible: panel.state_ === "preparing"
                font.pixelSize: 15; color: Theme.c("#2e6b3a")
                text: qsTr("It is on the shelf and you can play now. Until this is done, the game can pause to load when you reach a new place. Pressing Play stops this, and it finishes later by itself.")
            }
            Button { label: panel.state_ === "preparing" ? qsTr("STOP FOR NOW") : qsTr("CANCEL"); primary: false; onClicked: backend.cancelAdd() }
        }

        // 6. Done.
        Column {
            visible: panel.view === "done"
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            spacing: 16
            Text {
                text: "✓"
                color: Theme.c("#2f8f4f")
                font.family: "Noto Sans"; font.pixelSize: 96; font.weight: Font.Black
            }
            Heading { text: qsTr("%1 is on the shelf").arg(panel.st && panel.st.title ? panel.st.title : "") }
            Body { text: panel.st && panel.st.message ? panel.st.message : "" }
            Small {
                visible: panel.health !== null
                text: panel.health ? qsTr("TEST RUN: %1").arg(panel.health.label.toUpperCase()) : ""
                color: panel.health ? panel.healthColor(panel.health.verdict) : Theme.c("#8b8174")
            }
            Repeater {
                model: panel.health && panel.health.notes ? panel.health.notes : []
                Body { required property string modelData; text: "• " + modelData; font.pixelSize: 15; color: Theme.c("#6d6255") }
            }
            Repeater {
                model: panel.st && panel.st.warnings ? panel.st.warnings : []
                Body { required property string modelData; text: "⚠ " + modelData; font.pixelSize: 15; color: Theme.c("#9a5a00") }
            }
            Button { label: qsTr("DONE"); onClicked: { backend.clearAdd(); panel.finished() } }
        }

        // 7. Failed: the reason in words, the log's last lines, and where the whole log is.
        Column {
            id: failedView
            visible: panel.view === "failed"
            anchors.fill: parent
            spacing: 12
            Heading { text: qsTr("The build stopped"); color: Theme.c("#b3000e") }
            Body { text: panel.st && panel.st.message ? panel.st.message : "" }
            Rectangle {
                width: parent.width
                height: Math.max(80, failedView.height - y - failedButtons.height - logLine.height - (resumeLine.visible ? resumeLine.height + failedView.spacing : 0) - 2 * failedView.spacing)
                radius: 8
                color: Theme.c("#f1e9dc")
                border.color: Theme.c("#d9cfbe")
                clip: true
                Flickable {
                    anchors.fill: parent; anchors.margins: 10
                    contentHeight: detailText.implicitHeight
                    Text {
                        id: detailText
                        width: parent.width
                        text: panel.st && panel.st.detail ? panel.st.detail : ""
                        wrapMode: Text.WrapAnywhere
                        color: Theme.c("#3a332b")
                        font.family: "monospace"; font.pixelSize: 13
                    }
                }
            }
            Small { id: logLine; text: panel.st && panel.st.log ? qsTr("Full log: %1").arg(panel.st.log) : ""; font.letterSpacing: 0; wrapMode: Text.WrapAnywhere }
            Body {
                id: resumeLine
                readonly property string at: panel.st ? (panel.st.failedStep || panel.st.stepName || "") : ""
                visible: at !== "" && at !== "identify"
                text: qsTr("Try again picks up at %1; the steps before it are kept.").arg(panel.stepWords[at] || at)
                font.pixelSize: 15; color: Theme.c("#6d6255")
            }
            Row {
                id: failedButtons
                spacing: 12
                Button { label: qsTr("TRY AGAIN"); visible: panel.info && panel.info.name ? true : false
                         onClicked: backend.startAdd(panel.info && panel.info.built === true, true) }
                Button { label: qsTr("CLOSE"); primary: false; onClicked: backend.clearAdd() }
            }
        }
    }
}
