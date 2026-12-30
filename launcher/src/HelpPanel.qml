import QtQuick

import GameShelfTheme
// Help: how the shelf works for someone opening it the first time, in tabs by what they need (2026-12-18: Start here,
// Saves, Controllers, In a game, Problems, About), each with its shortcuts and a button to the panel that does the work.
// Opened by the "? Help" button (top right), or the ?, H or F1 key. Same frame as Options (PanelFrame).
PanelFrame {
    id: panel
    title: qsTr("Help")
    signal openSetup()      // "Check this PC": the setup checks (SetupPanel)
    signal openPair()       // "Add controller" (PairPanel)
    signal openControls()   // "Buttons and keys" (ControlsPanel, the shelf's)
    signal openOptions()    // Options (for the folders, storage and uninstall)
    subtitle: qsTr("Game Shelf keeps your games as cases on a shelf: take one off, open it and press Play. Everything works with the mouse, the keyboard or a controller.")

    tabs: [qsTr("Start here"), qsTr("Saves"), qsTr("Controllers"), qsTr("In a game"), qsTr("Problems"), qsTr("About")]
    bodyHeight: Math.max(tabStart.implicitHeight, tabSaves.implicitHeight, tabPads.implicitHeight, tabGame.implicitHeight,
                         tabProblems.implicitHeight, tabAbout.implicitHeight)
    readonly property bool wide: bodyWidth >= 820
    readonly property real colW: wide ? (bodyWidth - 40) / 2 : bodyWidth

    component Para: Text {
        width: parent ? parent.width : 0
        wrapMode: Text.WordWrap; textFormat: Text.StyledText
        color: Theme.c("#9a9aa2"); font.family: "Noto Sans"; font.pixelSize: 14; lineHeight: 1.3
    }
    // A numbered step: a ring with the number, a bold line, then the explanation.
    component Step: Item {
        id: s
        property int n
        property string head
        property string body
        width: parent ? parent.width : 0
        height: Math.max(32, stepCol.implicitHeight)
        Rectangle {
            id: num
            width: 30; height: 30; radius: 15
            color: Theme.c("#1f1416"); border.color: Theme.c("#dc1f26"); border.width: 1.5
            Text { anchors.centerIn: parent; text: s.n; color: Theme.c("#ff4d58"); font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.Bold }
        }
        Column {
            id: stepCol
            anchors.left: num.right; anchors.leftMargin: 14; anchors.right: parent.right
            spacing: 3
            Text { width: parent.width; text: s.head; wrapMode: Text.WordWrap; color: Theme.c("#ececee")
                   font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold; topPadding: 4 }
            Text { width: parent.width; text: s.body; wrapMode: Text.WordWrap; textFormat: Text.StyledText; color: Theme.c("#9a9aa2")
                   font.family: "Noto Sans"; font.pixelSize: 14; lineHeight: 1.25 }
        }
    }
    // A key cap.
    component Key: Rectangle {
        property alias label: keyText.text
        width: Math.max(32, keyText.implicitWidth + 18); height: 30; radius: 7
        color: Theme.c("#1e1e22"); border.color: Theme.c("#3a3a40"); border.width: 1
        Text { id: keyText; anchors.centerIn: parent; color: Theme.c("#e4e4e7")
               font.family: "Noto Sans"; font.weight: Font.Bold
               font.pixelSize: text === "←" || text === "→" ? 18 : 13 }   // the arrows are tiny at 13
    }
    // A short topic in a quiet card.
    component Tip: Rectangle {
        id: t
        property string head
        property string body
        width: parent ? parent.width : 0
        height: tipCol.implicitHeight + 32
        radius: 12
        color: Theme.c("#19191c"); border.color: Theme.c("#26262a"); border.width: 1
        Column {
            id: tipCol
            x: 18; y: 16; width: parent.width - 36
            spacing: 6
            Text { text: t.head; color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold }
            Para { text: t.body }
        }
    }

    // Rows of key caps with what each does.
    component Keys: Grid {
        id: kg
        property var rows: []
        property real rowW: panel.colW
        width: parent ? parent.width : 0
        columns: 1
        rowSpacing: 10
        Repeater {
            model: kg.rows
            Row {
                width: kg.rowW
                spacing: 14
                Row {
                    width: 118
                    spacing: 6
                    Repeater { model: modelData[0]; Key { label: modelData } }
                }
                Text {
                    width: parent.width - 132
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData[1]; wrapMode: Text.WordWrap
                    color: Theme.c("#b4b4bb"); font.family: "Noto Sans"; font.pixelSize: 15
                }
            }
        }
    }

    // ---- Start here
    Flow {
        id: tabStart
        visible: panel.tab === 0
        width: parent.width
        spacing: 40
        Column {
            width: panel.colW
            spacing: 16
            PanelHeading { text: qsTr("PLAYING A GAME"); topPadding: 0 }
            Step { n: 1; head: qsTr("Choose a game")
                   body: qsTr("Point at a case, or use ← →. Its picture fills the background.") }
            Step { n: 2; head: qsTr("Take it off the shelf")
                   body: qsTr("Click the case or press Enter. It opens: the left side has the description, play time and "
                            + "settings; the right side holds the cartridge.") }
            Step { n: 3; head: qsTr("Press Play")
                   body: qsTr("The game starts in its own window, full screen. Nothing on your system is changed for it, "
                            + "and no password is asked.") }
            Step { n: 4; head: qsTr("Play, then come back")
                   body: qsTr("The shelf steps aside while the game runs and returns when you quit it. Esc puts the case back.") }
        }
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("GOOD TO KNOW"); topPadding: 0 }
            Tip { head: qsTr("Adding a game")
                  body: qsTr("Click <b>+ Add Game</b> at the end of the row and choose a game file you dumped yourself from your own console "
                           + "(.nup or .nsp). The build takes 10 to 60 minutes and keeps going if you close the shelf. "
                           + "Games the shelf already knows get their name and description on their own; the cover and background are taken from your first play.") }
            Tip { head: qsTr("Inside a case")
                  body: qsTr("<b>Display mode</b> picks docked (sharpest) or handheld (lighter) for that game. "
                           + "<b>Earlier saves</b> brings back a save from before a session. "
                           + "<b>Pictures</b> changes the cover, background and cartridge label.") }
            Keys { rowW: panel.colW
                   rows: [[["←", "→"], qsTr("Move along the shelf")],
                          [["Enter"], qsTr("Take the game off the shelf, then play it")],
                          [["Esc"], qsTr("Put the game back, or close a panel; on the shelf, exit Game Shelf")],
                          [["O"], qsTr("Options")],
                          [["F11"], qsTr("Full screen on or off")],
                          [["?", "F1"], qsTr("This help")],
                          [["Q"], qsTr("Quit Game Shelf")]] }
        }
    }

    // ---- Saves
    Flow {
        id: tabSaves
        visible: panel.tab === 1
        width: parent.width
        spacing: 40
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("YOUR SAVES"); topPadding: 0 }
            Tip { head: qsTr("Games save as they do on the console")
                  body: qsTr("Each game keeps its own save, written by the game itself when it saves. Nothing is saved for you "
                           + "in the middle of play: use the game's own save points or its autosave.") }
            Tip { head: qsTr("A copy at every start")
                  body: qsTr("Each time you start a game, Game Shelf first keeps a copy of its save if it changed since the last "
                           + "copy. The last 10 are kept. If a game closes with an error, the save from before that session is still there.") }
            Tip { head: qsTr("Where they are")
                  body: qsTr("In your Game Shelf folder, under <b>Games</b>, then the game, then <b>Saves</b>. Options, Folders shows "
                           + "where your Game Shelf folder is.") }
        }
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("GOING BACK, AND MOVING A SAVE"); topPadding: 0 }
            Step { n: 1; head: qsTr("Open the game's case")
                   body: qsTr("Take the game off the shelf, then choose <b>Earlier saves</b> (or press S; X on a controller).") }
            Step { n: 2; head: qsTr("Put an earlier save back")
                   body: qsTr("Pick one from the list. Your current save is kept in the list too, so you can always return to it.") }
            Step { n: 3; head: qsTr("Export or import")
                   body: qsTr("<b>Export this save…</b> writes one file you can keep or carry to another PC. <b>Import a save…</b> "
                            + "brings such a file in, for the same game; the save it replaces is kept in the list.") }
            Keys { rowW: panel.colW; rows: [[["S"], qsTr("Earlier saves of the open game")]] }
        }
    }

    // ---- Controllers
    Flow {
        id: tabPads
        visible: panel.tab === 2
        width: parent.width
        spacing: 40
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("CONNECTING ONE"); topPadding: 0 }
            Tip { head: qsTr("With a cable")
                  body: qsTr("Plug it in. It works at once and shows at the bottom of the shelf with its player number.") }
            Tip { head: qsTr("Over Bluetooth")
                  body: qsTr("Choose <b>Add controller</b> at the bottom of the shelf, put the controller into pairing mode and pick "
                           + "it from the list. Joy-Con: hold the small round sync button on the rail. Pro Controller: hold the sync "
                           + "button on the top. The panel lists the others. Once paired, a controller connects by itself when you turn it on.") }
            Tip { head: qsTr("Joy-Cons: a pair, or one each")
                  body: qsTr("Two Joy-Cons play as one controller. For two players with one Joy-Con each, click the pair at the "
                           + "bottom of the shelf and choose <b>Separate Joy-Cons</b>; <b>Combine Joy-Cons</b> joins them again. "
                           + "In a game, the pause menu's Players page does the same.") }
            Tip { head: qsTr("It was used on a console since")
                  body: qsTr("A controller that has been paired with a console again forgets this PC. Open <b>Add controller</b>, "
                           + "hold its sync button, and press <b>Pair</b> on its row.") }
            PanelButton { label: qsTr("Add controller…"); onClicked: panel.openPair() }
        }
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("USING ONE"); topPadding: 0 }
            Tip { head: qsTr("On the shelf")
                  body: qsTr("The <b>d-pad</b> walks the shelf and moves the white ring in a case or a panel; the <b>left stick</b> "
                           + "moves a pointer instead, the <b>right stick</b> scrolls. <b>A</b> opens, presses or clicks, <b>B</b> goes back, "
                           + "<b>+</b> Options, <b>−</b> Help, and in an open case <b>X</b> Earlier saves, <b>Y</b> Pictures. A and B follow "
                           + "your Controls. The arrow keys and Enter move the same ring.") }
            Tip { head: qsTr("Buttons and keys")
                  body: qsTr("<b>Controls</b> (C, or Options, Input settings) has two pages, <b>Key bindings</b> and <b>Button bindings</b>: "
                           + "what each keyboard key and controller button does, for every game. They look and work like the same "
                           + "pages in a game's pause menu: choose an action, then press the key or button you want for it. One game can have "
                           + "its own: <b>Controls</b> in its open case (or C there). Other games keep the shelf's.") }
            Tip { head: qsTr("Sticks, rumble and motion")
                  body: qsTr("<b>Controller tuning</b>, in Options, Input settings, and on the Button bindings page, sets each controller's dead zones, sensitivity, rumble and "
                           + "motion, and has a live test that shows what the controller sends.") }
            PanelButton { label: qsTr("Buttons and keys…"); onClicked: panel.openControls() }
            Keys { rowW: panel.colW; rows: [[["C"], qsTr("Controls: change buttons and keys")]] }
        }
    }

    // ---- In a game
    Flow {
        id: tabGame
        visible: panel.tab === 3
        width: parent.width
        spacing: 40
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("THE PAUSE MENU"); topPadding: 0 }
            Tip { head: qsTr("Esc, or the Home button")
                  body: qsTr("Opens the pause menu over the game, and the game waits. From it: <b>Resume</b>, <b>Input settings</b> "
                           + "(keyboard and mouse, controller, players), <b>Sound and picture</b>, <b>Settings</b>, <b>Take a screenshot</b> and <b>Quit game</b>.") }
            Tip { head: qsTr("Players")
                  body: qsTr("The Players page shows which controller is which player, pairs or reconnects a controller, "
                           + "and switches Joy-Cons between a pair and one per player without leaving the game.") }
            Tip { head: qsTr("Leaving a game")
                  body: qsTr("Choose <b>Quit game</b> in the pause menu. Progress since the game last saved is lost, as on the "
                           + "console, so save in the game first.") }
        }
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("KEYS WHILE PLAYING"); topPadding: 0 }
            Keys { rowW: panel.colW
                   rows: [[["Esc"], qsTr("The pause menu")],
                          [["F1"], qsTr("This game's controls")],
                          [["F3"], qsTr("A screenshot, into the game's Screenshots folder")],
                          [["F6"], qsTr("The frame-rate counter")],
                          [["F11"], qsTr("Full screen on or off")],
                          [["F12"], qsTr("A report of this run, for a bug report")]] }
            Tip { head: qsTr("The first minutes of a new game")
                  body: qsTr("Until a game's graphics are prepared, a new place can pause for a moment while it loads. Game Shelf "
                           + "prepares them in the background after a game is added; the case shows how far it is.") }
        }
    }

    // ---- Problems
    Flow {
        id: tabProblems
        visible: panel.tab === 4
        width: parent.width
        spacing: 40
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("WHEN SOMETHING GOES WRONG"); topPadding: 0 }
            Tip { head: qsTr("A game closed with an error")
                  body: qsTr("A bar on the shelf explains what happened and offers <b>Start again</b>. Your saves from before "
                           + "that session are kept.") }
            Tip { head: qsTr("Games stopped starting")
                  body: qsTr("After a system update, something a game needs may be gone (a graphics driver, a library). "
                           + "<b>Check this PC</b> looks at everything and says what is missing and how to get it.") }
            Tip { head: qsTr("A game is slow or runs out of memory")
                  body: qsTr("Try <b>Handheld</b> inside the game's case, and <b>Save memory</b> in Options, Sound and picture. On a laptop, "
                           + "plug it in and choose the dedicated graphics chip in Options, Sound and picture.") }
            PanelButton { label: qsTr("Check this PC…"); onClicked: panel.openSetup() }
        }
        Column {
            width: panel.colW
            spacing: 12
            PanelHeading { text: qsTr("REPORTING IT"); topPadding: 0 }
            Step { n: 1; head: qsTr("Copy the details")
                   body: qsTr("Press <b>Copy diagnostics</b> on the error bar, or F12 while the game runs. Your name and your "
                            + "folders are taken out of the text.") }
            Step { n: 2; head: qsTr("Open an issue")
                   body: qsTr("On the project's GitHub page, under Issues: github.com/randomuser0078/gameshelf") }
            Step { n: 3; head: qsTr("Say what you did")
                   body: qsTr("Paste the details, name the game and where in it, and say whether it happens every time. "
                            + "Please do not share game files or keys.") }
        }
    }

    // ---- About (b16: the version, for bug reports; Copy diagnostics names it too)
    Column {
        id: tabAbout
        visible: panel.tab === 5
        width: parent.width
        spacing: 12
        PanelHeading { text: qsTr("ABOUT"); topPadding: 0 }
        Para { text: qsTr("Game Shelf <b>%1</b>, game runtime %2. Please name both in a bug report.").arg(Qt.application.version).arg(backend.runtimeId()) }
        Para { text: qsTr("Game Shelf is free software: the recompiler and the game runtime under the AGPL-3.0, the launcher under the MIT licence. The notices of everything else inside are in NOTICE.txt and THIRD_PARTY.md, beside Game Shelf. It is built on SwitchRecomp by MZ Labs.") }
        Para { text: qsTr("Game Shelf is an independent project, not affiliated with or endorsed by Nintendo. It contains no games, keys or firmware.") }
        PanelHeading { text: qsTr("UPDATING AND REMOVING") }
        Para { text: qsTr("<b>Updating:</b> download the new release and start it. Your games and saves stay in your Game Shelf folder, and each game takes the new version at its next start.") }
        Para { text: qsTr("<b>Removing a game:</b> Options, Storage lists every game with its size and an Uninstall button; you choose whether its saves go too.") }
        Para { text: qsTr("<b>Removing Game Shelf:</b> UNINSTALL.md, beside Game Shelf, lists every folder it uses.") }
        PanelButton { label: qsTr("Options…"); onClicked: panel.openOptions() }
    }
}
