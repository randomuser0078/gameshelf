import QtQuick

import GameShelfTheme
// The first run (an empty shelf), as guided steps on the black stage (2026-12-03): Welcome -> Game Shelf folder (b47,
// 2026-12-15: where everything is kept is asked FIRST, and nothing is made before Next is pressed there) -> This PC -> Memory
// (2026-12-14: the person picks how games use memory, and is told it can be changed any time) -> Game files -> Add your first game. Dots on top, the step beneath, Back / Next at the bottom; the big white title
// at the left (Main.qml) says the step's name. Shown whenever the shelf is empty (no saved "seen" flag).
// This PC: shown even when all is well; something the games need to RUN missing blocks Next until it is fixed.
// Last step: the game files found in the chosen folder, with covers; picking one opens Add Game for it.
Item {
    id: steps
    property int step: 0
    property bool canInstall: false
    property string folderNote: ""
    property bool folderNoteFailed: false
    signal openInstall()
    signal changeFolder()
    signal changeShelfFolder()
    signal changeGameFiles()
    signal addFile(string path)
    signal finished()

    readonly property var setup: backend.setup
    readonly property var names: [qsTr("Welcome"), qsTr("Game Shelf folder"), qsTr("This PC"), qsTr("Memory"), qsTr("Game files"), qsTr("Add a game")]
    readonly property var titles: [qsTr("Welcome to Game Shelf"), qsTr("Where Game Shelf keeps everything"), qsTr("This PC"), qsTr("How games use memory"),
                                   qsTr("Your game files"), qsTr("Add your first game")]
    readonly property string title: titles[step]
    readonly property var gamesCheck: (setup.checks || []).find(c => c.id === "games") || null
    readonly property bool reported: !!setup && (setup.checks !== undefined || setup.error !== undefined)
    // the PC step lets you on only when the games can run (setup.ok) and the check is not running
    readonly property bool canNext: step !== 2 || (pcProblems.done && setup.ok === true)
    // the folder step: the folder is made when Next is pressed there (b47), and a folder that can't be made keeps the step
    property string shelfNote: ""
    property bool showDetails: false
    Component.onCompleted: if (backend.shelfFolderMissing !== "") step = 1   // the folder is gone: straight to where it is asked

    function next() {
        if (!canNext) return
        if (step === 1 && backend.shelfFolderPending) {
            shelfNote = backend.confirmShelfFolder()
            if (shelfNote !== "") return
        }
        if (step === 4 && backend.packageFolder !== "") backend.scanPackages()
        if (step < 5) step += 1
        else steps.finished()
    }
    function back() { if (step > 0) step -= 1 }
    // this PC's memory in GB (0 = not known) and what suits it: under about 20 GB, Save memory
    readonly property int pcGB: backend.options.memoryGB || 0
    readonly property string suggested: pcGB > 0 && pcGB <= 20 ? "lean" : "full"
    onStepChanged: {
        showDetails = false
        if (step === 2 && !backend.checkingSetup) backend.checkSetup()
        // nothing chosen yet: what suits this PC is picked, in plain sight, for the person to keep or change
        if (step === 3 && !backend.options.memoryChosen) backend.setOption("memory", suggested)
    }

    component Lede: Text {
        width: steps.width
        wrapMode: Text.WordWrap; textFormat: Text.StyledText
        color: Theme.c("#b5b5bb"); font.family: "Noto Sans"; font.pixelSize: 18; lineHeight: 1.15
    }
    component Link: Text {
        id: lk
        signal clicked()
        color: lkMouse.containsMouse ? Theme.c("#ff5a66") : Theme.c("#ff3d4a")
        font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold; font.underline: lkMouse.containsMouse
        MouseArea { id: lkMouse; anchors.fill: parent; anchors.margins: -6; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: lk.clicked() }
    }
    // one folder: its mark, name and path, what it is for, and the link to change it
    component FolderLine: Column {
        id: fline
        property string state_: "info"
        property string name
        property string value
        property string about
        property string linkText
        property bool linkShown: true
        signal clicked()
        width: steps.width
        spacing: 8
        Row {
            spacing: 14
            SetupMark { state_: fline.state_; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                width: steps.width - 40
                wrapMode: Text.WrapAnywhere; textFormat: Text.StyledText
                text: "<b>" + fline.name + "</b>&nbsp;&nbsp;<font color=\"" + Theme.hex("#9a9aa2") + "\">"
                      + fline.value.replace(/&/g, "&amp;").replace(/</g, "&lt;") + "</font>"
                color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 18
            }
        }
        Text { x: 38; width: parent.width - 38; wrapMode: Text.WordWrap; text: fline.about
               color: Theme.c("#8a8a92"); font.family: "Noto Sans"; font.pixelSize: 15 }
        Link { x: 38; visible: fline.linkShown; text: fline.linkText; onClicked: fline.clicked() }
    }

    // the dots: done (red, filled), this one (red ring), still to come (grey)
    Row {
        id: dots
        spacing: 0
        Repeater {
            model: steps.names.length
            Row {
                id: dot
                required property int index
                spacing: 0
                Rectangle {   // the line from the previous dot
                    visible: dot.index > 0
                    width: 104; height: 2; anchors.verticalCenter: parent.verticalCenter
                    color: dot.index <= steps.step ? Theme.c("#dc1f26") : Theme.c("#3a3a40")
                }
                Item {
                    width: 16; height: 16
                    Rectangle {
                        anchors.centerIn: parent
                        width: 14; height: 14; radius: 7
                        color: dot.index < steps.step ? Theme.c("#dc1f26") : "transparent"
                        border.width: 2
                        border.color: dot.index <= steps.step ? Theme.c("#dc1f26") : Theme.c("#4a4a52")
                    }
                    Text {   // the step's name under its dot
                        anchors.top: parent.bottom; anchors.topMargin: 8
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: steps.names[dot.index]
                        color: dot.index === steps.step ? Theme.c("#ececee") : Theme.c("#6e6e76")
                        font.family: "Noto Sans"; font.pixelSize: 12; font.weight: Font.Bold; font.letterSpacing: 1.2
                        font.capitalization: Font.AllUppercase
                    }
                }
            }
        }
    }

    // the step itself, between the dots and the buttons
    Item {
        id: body
        anchors.top: dots.bottom; anchors.topMargin: 52
        anchors.bottom: foot.top; anchors.bottomMargin: 20
        width: parent.width

        // 1. Welcome
        Column {
            visible: steps.step === 0
            width: parent.width
            spacing: 16
            Lede {
                text: qsTr("Game Shelf turns games you dumped from your own console into games that run on this PC, natively.")
                color: Theme.c("#ececee"); font.pixelSize: 22
            }
            Lede {
                text: qsTr("Five short steps: where Game Shelf keeps everything, a look at what this PC has, how games should use its memory, where your game files are, and then your first game.")
            }
            Lede {
                text: qsTr("Nothing is downloaded, and nothing is installed unless you say so.")
                color: Theme.c("#8a8a92"); font.pixelSize: 15
            }
        }

        // 3. This PC: only what needs a look; the full list behind Details
        Flickable {
            id: pcFlick
            visible: steps.step === 2
            anchors.fill: parent
            contentHeight: pcCol.height
            clip: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            Column {
                id: pcCol
                width: parent.width
                spacing: 14
                SetupList { id: pcProblems; width: parent.width; fontPx: 17; only: ["play", "add"]; skip: ["games"]
                            problemsOnly: true; showGameFiles: false }
                Row {   // nothing needs a look
                    visible: pcProblems.done && pcProblems.rows.length === 0
                    spacing: 14
                    SetupMark { state_: "ok"; anchors.verticalCenter: parent.verticalCenter }
                    Text { anchors.verticalCenter: parent.verticalCenter
                           text: qsTr("This PC is ready to play and add games.")
                           color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 20; font.weight: Font.DemiBold }
                }
                Lede {
                    visible: pcProblems.done && pcProblems.rows.length > 0
                    // a processor that is too old is the one thing nothing on this PC can fix (checklist a9)
                    readonly property bool oldCpu: (steps.setup.checks || []).some(c => c.id === "processor" && c.state === "missing")
                    text: oldCpu
                          ? qsTr("Sorry: this PC's processor is too old for the games, and nothing can be installed to change that. Game Shelf needs a processor from about 2013 or newer.")
                          : steps.setup.ok !== true
                          ? qsTr("Your games can't run until what is marked with a cross is fixed. Fix it, then press Check again.")
                          : steps.setup.can_add !== true
                          ? qsTr("Your games can run. Adding a game needs what is marked above; you can go on and fix it later.")
                          : qsTr("Everything needed is here. What is marked above is worth a look, but you can go on.")
                    color: steps.setup.ok !== true ? Theme.c("#ffb3b8") : Theme.c("#b5b5bb")
                    font.pixelSize: 16
                }
                Link {
                    visible: pcProblems.done
                    text: steps.showDetails ? qsTr("Hide details") : qsTr("Details: everything that was checked")
                    onClicked: steps.showDetails = !steps.showDetails
                }
                SetupList { visible: steps.showDetails; width: parent.width; fontPx: 15; only: ["play", "add", "add-nsp"]
                            skip: ["games"]; showGameFiles: false; showWaiting: false }
            }
        }

        // 4. Memory: everything up front, or as needed (the same two cards as Options > Graphics > Memory use)
        Flickable {
            visible: steps.step === 3
            anchors.fill: parent
            contentHeight: memCol.height
            clip: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            Column {
                id: memCol
                width: parent.width
                spacing: 14
                Lede {
                    text: (steps.pcGB > 0 ? qsTr("This PC has %1 GB of memory.").arg(steps.pcGB) + " " : "")
                          + qsTr("Games can load all of their graphics data when they start, or only as it is needed. The picture is the same either way.")
                }
                OptionChoice {
                    label: qsTr("Load everything up front")
                    badge: steps.suggested === "full" ? qsTr("Suggested for this PC") : ""
                    detail: qsTr("Good: nothing is fetched while you play, so new areas appear without an extra pause. Bad: about 2 to 3 GB more memory for as long as the game runs, which is too much for a large game on a PC with 16 GB.")
                    chosen: backend.options.memory !== "lean"
                    onPicked: backend.setOption("memory", "full")
                }
                OptionChoice {
                    label: qsTr("Save memory")
                    badge: steps.suggested === "lean" ? qsTr("Suggested for this PC") : ""
                    detail: qsTr("Good: about 2 to 3 GB less memory, and no slower in play. Bad: the first time you enter an area it can pause about half a second longer.")
                    chosen: backend.options.memory === "lean"
                    onPicked: backend.setOption("memory", "lean")
                }
                Lede {
                    text: qsTr("You can change this any time: <b>Options</b>, <b>Sound and picture</b>, <b>Memory use</b>. It applies the next time a game starts.")
                    color: Theme.c("#8a8a92"); font.pixelSize: 15
                }
            }
        }

        // 2. Game Shelf folder (b47): the one folder for everything, asked before anything is made
        Column {
            visible: steps.step === 1 && (backend.shelfFolderPending || backend.shelfFolder !== "")
            width: parent.width
            spacing: 22
            Lede { text: qsTr("Game Shelf keeps everything in one folder: your games, their saves, screenshots and settings. Most games take 5 to 25 GB and the largest over 60 GB, so pick a drive with room. Backing everything up is copying that folder.") }
            Lede {
                visible: backend.shelfFolderMissing !== ""
                text: qsTr("Your Game Shelf folder is not at %1. If you moved it, choose where it is now and your games come back. If it is on a drive that is not connected, close Game Shelf and connect it. Going on makes a new, empty folder there.")
                          .arg(backend.shelfFolderMissing.replace(/&/g, "&amp;").replace(/</g, "&lt;"))
                color: Theme.c("#ffb3b8"); font.pixelSize: 16
            }
            FolderLine {
                state_: backend.shelfFolderPending ? "info" : "ok"
                name: qsTr("Game Shelf folder")
                value: backend.shelfFolderPending ? backend.shelfFolderChoice : backend.shelfFolder
                about: !backend.shelfFolderPending ? qsTr("Made already. Options, Folders can move it later.")
                       : backend.shelfFolderFixed ? qsTr("Set by how this Game Shelf was started, so it can't be changed here.")
                       : (backend.shelfFolderFree !== "" ? backend.shelfFolderFree + ". " : "")
                         + (backend.shelfFolderNote !== "" ? backend.shelfFolderNote
                            : qsTr("The default is fine for most people. Nothing is made until you press Next, and you can move the folder later."))
                linkText: backend.shelfFolderMissing !== "" ? qsTr("Choose where it is now…") : qsTr("Choose another place…")
                linkShown: backend.shelfFolderPending && !backend.shelfFolderFixed
                onClicked: { steps.shelfNote = ""; steps.changeShelfFolder() }
            }
            Lede { visible: steps.shelfNote !== "" || steps.folderNote !== ""
                   text: (steps.shelfNote !== "" ? steps.shelfNote : steps.folderNote).replace(/&/g, "&amp;").replace(/</g, "&lt;")
                   color: steps.shelfNote !== "" || steps.folderNoteFailed ? Theme.c("#ffb3b8") : Theme.c("#ececee"); font.pixelSize: 16 }
        }

        // 2, for an install from before the one folder (its games folder is the only one to choose)
        Column {
            visible: steps.step === 1 && !backend.shelfFolderPending && backend.shelfFolder === ""
            width: parent.width
            spacing: 26
            Lede { text: qsTr("Game Shelf builds a playable copy of each game you add and keeps it in one folder. Most games take 5 to 25 GB and the largest over 60 GB, so pick a drive with room.") }
            FolderLine {
                state_: "info"
                name: qsTr("Games folder")
                value: backend.buildsFolder
                about: backend.buildsFolderFixed ? qsTr("Set by how this Game Shelf was started, so it can't be changed here.")
                       : qsTr("The default is fine for most people. Games already built stay where they are if you change it later.")
                linkText: qsTr("Change folder…")
                linkShown: !backend.buildsFolderFixed
                onClicked: steps.changeFolder()
            }
            Lede { visible: steps.folderNote !== ""; text: steps.folderNote.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                   color: steps.folderNoteFailed ? Theme.c("#ffb3b8") : Theme.c("#ececee"); font.pixelSize: 16 }
        }

        // 5. Game files: the person's own dumps
        Column {
            visible: steps.step === 4
            width: parent.width
            spacing: 26
            Lede { text: qsTr("Where do you keep the games you dumped from your console (.nup or .nsp files)? Game Shelf lists them for you, so adding one is a click. Any folder works, even on another drive.") }
            FolderLine {
                state_: backend.packageFolder !== "" ? "ok" : "info"
                name: qsTr("Game files")
                value: backend.packageFolder === "" ? qsTr("not chosen yet")
                       : backend.packageFolder + (backend.foundPackages.length === 1 ? qsTr(", 1 game file")
                          : backend.foundPackages.length > 1 ? qsTr(", %1 game files").arg(backend.foundPackages.length) : "")
                about: backend.packageFolder === "" ? qsTr("You can skip this and pick a single file in Add Game instead.")
                       : qsTr("Game Shelf only reads this folder; it never changes or moves your files.")
                linkText: backend.packageFolder === "" ? qsTr("Choose folder…") : qsTr("Change folder…")
                onClicked: steps.changeGameFiles()
            }
            Lede { visible: steps.folderNote !== ""; text: steps.folderNote.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                   color: steps.folderNoteFailed ? Theme.c("#ffb3b8") : Theme.c("#ececee"); font.pixelSize: 16 }
        }

        // 6. Add your first game: the found files as small cases with their covers
        Item {
            visible: steps.step === 5
            anchors.fill: parent
            readonly property var found: backend.foundPackages
            Lede {
                id: addLede
                text: backend.packageFolder === ""
                      ? qsTr("No game files folder was chosen. Press <b>Done</b>, then <b>+ Add Game</b> on the right to pick a game file.")
                      : parent.found.length === 0
                      ? qsTr("There are no game files in %1 yet. Put your .nup or .nsp files there, or press <b>Done</b> and use <b>+ Add Game</b> on the right.")
                            .arg(backend.packageFolder.replace(/&/g, "&amp;").replace(/</g, "&lt;"))
                      : qsTr("Pick a game to add it. Building one takes 10 to 60 minutes and goes on even if you close Game Shelf.")
            }
            Flickable {
                anchors.top: addLede.bottom; anchors.topMargin: 24
                anchors.bottom: parent.bottom
                width: parent.width
                contentHeight: grid.height
                clip: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                interactive: contentHeight > height
                Flow {
                    id: grid
                    width: parent.width
                    spacing: 22
                    Repeater {
                        model: steps.step === 5 ? backend.foundPackages : []
                        Item {
                            id: card
                            required property var modelData
                            readonly property var f: modelData
                            readonly property bool usable: !f.checking && !f.onShelf
                            width: 150; height: 290
                            opacity: f.onShelf ? 0.5 : 1
                            Rectangle {
                                id: cover
                                width: 150; height: 208; radius: 8
                                color: Theme.c("#1b1b1e"); clip: true
                                border.width: 2
                                border.color: cardMouse.containsMouse && card.usable ? Theme.c("#dc1f26") : Theme.c("#2e2e33")
                                scale: cardMouse.containsMouse && card.usable ? 1.04 : 1
                                Behavior on scale { NumberAnimation { duration: 120 } }
                                Image { anchors.fill: parent; anchors.margins: 2; source: card.f.cover ? "file://" + card.f.cover : ""
                                        fillMode: Image.PreserveAspectCrop; asynchronous: true; sourceSize.width: 300 }
                                Text { anchors.centerIn: parent; visible: !card.f.cover; text: card.f.error ? "!" : "…"
                                       color: card.f.error ? Theme.c("#ff4d58") : Theme.c("#6e6e76"); font.family: "Noto Sans"; font.pixelSize: 40; font.weight: Font.Black }
                            }
                            Text {
                                anchors.top: cover.bottom; anchors.topMargin: 10
                                width: parent.width; elide: Text.ElideRight
                                wrapMode: Text.WordWrap; maximumLineCount: 2   // long names on two lines
                                text: card.f.name || card.f.file
                                color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 15; font.weight: Font.Bold
                            }
                            Text {
                                anchors.bottom: parent.bottom
                                width: parent.width; elide: Text.ElideRight
                                text: card.f.checking ? qsTr("Reading…")
                                    : card.f.error ? (card.f.incomplete ? qsTr("Incomplete copy") : /keys/i.test(card.f.error) ? qsTr("Needs console keys") : qsTr("Can't be read"))
                                    : card.f.onShelf ? qsTr("On the shelf")
                                    : qsTr("Ready to add") + "  ·  " + qsTr("%1 GB").arg(card.f.sizeGB.toFixed(1))
                                color: card.f.error ? Theme.c("#ff4d58") : card.f.onShelf || card.f.checking ? Theme.c("#8a8a92") : Theme.c("#3ccf7a")
                                font.family: "Noto Sans"; font.pixelSize: 13; font.weight: Font.DemiBold
                            }
                            MouseArea {
                                id: cardMouse
                                anchors.fill: parent; hoverEnabled: true
                                cursorShape: card.usable ? Qt.PointingHandCursor : Qt.ArrowCursor
                                // a file that can't be read opens Add Game too: it shows the full reason
                                onClicked: if (card.usable) steps.addFile(card.f.path)
                            }
                        }
                    }
                }
            }
        }
    }

    // Back / Next (the PC step also: Install, Check again)
    Row {
        id: foot
        anchors.bottom: parent.bottom
        spacing: 18
        PanelButton { visible: steps.step > 0; label: qsTr("Back"); onClicked: steps.back() }
        PanelButton {
            visible: steps.step === 2 && steps.canInstall && pcProblems.done
            label: qsTr("Install what's missing…"); primary: true
            onClicked: steps.openInstall()
        }
        PanelButton {
            visible: steps.step === 2
            label: backend.checkingSetup ? qsTr("Checking…") : qsTr("Check again")
            enabled_: !backend.checkingSetup
            onClicked: backend.checkSetup()
        }
        PanelButton {
            label: steps.step === 0 ? qsTr("Get started")
                 : steps.step === 4 && backend.packageFolder === "" ? qsTr("Skip")
                 : steps.step === 5 ? qsTr("Done") : qsTr("Next")
            primary: !(steps.step === 2 && steps.canInstall && pcProblems.done) && !(steps.step === 5 && backend.foundPackages.length > 0)
            enabled_: steps.canNext
            onClicked: steps.next()
        }
    }
}
