import QtQuick

import GameShelfTheme
// Options: how games are run, for every game on the shelf (games.json "mode", "gpu", "buttons"). A change is saved at
// once and applies the next time a game starts. Everything comes from backend.options / backend.setOption.
PanelFrame {
    id: panel
    signal pickLook(string look)      // 2026-12-31: changed by Main.qml, with its animation (LookSwap)
    property string lookComing: ""    // the one on its way
    signal openControls(string kind)   // "keys" or "pad": the bindings page to open
    signal openPairing()
    signal openPlayers()   // 2026-12-28: which controller is which player
    signal openTuning()
    signal openLanguage()   // b31
    signal changeFolder()
    signal moveShelfFolder()   // b47
    signal changeGameFiles()
    property string folderNote: ""
    property string uninstallAsk: ""   // b45: the game (its program's path) whose Uninstall was pressed: its row shows the two choices
    property bool folderNoteFailed: false
    title: qsTr("Options")
    tabIcons: ["pad", "snd", "gear", "win", "graph"]
    subtitle: qsTr("For every game on the shelf.")

    readonly property var o: backend.options
    Component.onCompleted: backend.refreshGpus()   // (a chip added or a driver updated since the shelf started)
    readonly property bool wide: bodyWidth >= 820
    readonly property real colW: wide ? (bodyWidth - 24) / 2 : bodyWidth

    // Tabs (2026-12-10: find an option without scrolling). 2026-12-28: named and ordered as the pause menu inside a game is
    // (Input settings, Sound and picture, Settings), then what only the shelf has (Folders, Storage)
    tabs: [qsTr("Input settings"), qsTr("Sound and picture"), qsTr("Settings"), qsTr("Folders"), qsTr("Storage")]
    // b18: measured each time the Storage tab opens (in the background; the card keeps its size, the list scrolls)
    onTabChanged: if (tab === 4) backend.refreshStorage()
    readonly property var st: backend.storage
    function size(b) { return Qt.locale().formattedDataSize(b || 0, 1, Locale.DataSizeTraditionalFormat) }
    readonly property var partNames: ({ graphics: qsTr("Prepared graphics"), game: qsTr("Game"), saves: qsTr("Saves"), older: qsTr("Older versions"),
                                        pictures: qsTr("Pictures"), logs: qsTr("Logs"), other: qsTr("Other files") })
    readonly property var partColors: ({ graphics: Theme.c("#dc1f26"), game: Theme.c("#9a9aa2"), saves: Theme.c("#2f9e5a"), older: Theme.c("#5e5e66"), pictures: Theme.c("#f0b429"),
                                         logs: Theme.c("#3a3a42"), other: Theme.c("#46464e") })
    readonly property var partOrder: ["graphics", "game", "saves", "older", "pictures", "logs", "other"]
    readonly property real minClean: 100 * 1024 * 1024   // less is not worth a button
    bodyHeight: Math.max(tabInput.implicitHeight, tabSettings.implicitHeight, tabFolders.implicitHeight, 520)

    // Input settings, as in the pause menu: keyboard and mouse, then the controller
    Column {
        id: tabInput
        visible: panel.tab === 0
        width: parent.width
        spacing: 14
        PanelHeading {
            text: qsTr("KEYBOARD AND MOUSE"); topPadding: 0
            detail: qsTr("Which key does what, for every game. Mouse sensitivity and Invert mouse are set per game, in its pause menu (Esc while playing).")
        }
        Row {
            spacing: 10
            PanelButton {
                label: qsTr("Key bindings…")
                onClicked: panel.openControls("keys")
            }
        }
        PanelHeading {
            text: qsTr("CONTROLLER")
            detail: !panel.o.buttons ? qsTr("Button layout not chosen yet: each game keeps the layout in its own settings file.") : ""
        }
        Flow {
            width: parent.width
            spacing: 24
            OptionChoice {
                width: panel.colW
                label: qsTr("Nintendo layout")
                detail: qsTr("By position, as on a Switch controller: A is the right button, B the bottom one.")
                chosen: panel.o.buttons === "switch"
                onPicked: backend.setOption("buttons", "switch")
            }
            OptionChoice {
                width: panel.colW
                label: qsTr("Xbox layout")
                detail: qsTr("By the printed letter: the button marked A is A, at the bottom. For Xbox and PlayStation controllers.")
                chosen: panel.o.buttons === "xbox"
                onPicked: backend.setOption("buttons", "xbox")
            }
        }
        Row {
            spacing: 10
            PanelButton {
                label: qsTr("Button bindings…")
                onClicked: panel.openControls("pad")
            }
            PanelButton {
                label: qsTr("Controller tuning…")
                onClicked: panel.openTuning()
            }
        }
        // Players, as on the pause menu's Input settings page
        PanelHeading {
            text: qsTr("PLAYERS")
            detail: qsTr("Which controller is Player 1, 2, 3 and 4, for every game.")
        }
        Row {
            spacing: 10
            PanelButton {
                label: qsTr("Players…")
                onClicked: panel.openPlayers()
            }
            PanelButton {
                label: qsTr("Add controller…")
                onClicked: panel.openPairing()
            }
        }
    }
    // Sound and picture: the shelf's own sounds, then how games are drawn (display mode, graphics chip, memory use)
    Column {
        id: tabAV
        visible: panel.tab === 1
        width: parent.width
        spacing: 14
        PanelHeading {
            text: qsTr("GAME SHELF SOUNDS"); topPadding: 0
            detail: (Theme.skin !== "" ? qsTr("A tap as you move through the games, and a sound as a list opens and closes.") : qsTr("A tap when you point at a case, and a sound as a case opens and closes."))
        }
        Flow {
            width: parent.width
            spacing: 24
            OptionChoice {
                width: panel.colW
                label: qsTr("On")
                chosen: panel.o.sounds === "on"
                onPicked: { backend.setOption("sounds", "on"); sounds.play("open", 1.0) }
            }
            OptionChoice {
                width: panel.colW
                label: qsTr("Quiet")
                detail: qsTr("The same sounds, softer.")
                chosen: panel.o.sounds === "quiet"
                onPicked: { backend.setOption("sounds", "quiet"); sounds.play("open", 0.4) }
            }
            OptionChoice {
                width: panel.colW
                label: qsTr("Off")
                chosen: panel.o.sounds === "off"
                onPicked: backend.setOption("sounds", "off")
            }
        }
        Column {
            width: parent.width
            spacing: 10
            PanelHeading { text: qsTr("DISPLAY MODE"); detail: (Theme.skin !== "" ? qsTr("A game can have its own, among its own options.") : qsTr("A game can have its own, chosen inside its case.")) }
            OptionChoice {
                label: qsTr("Automatic"); badge: qsTr("Recommended")
                detail: qsTr("Docked on a dedicated graphics chip, handheld on an integrated one.")
                chosen: panel.o.mode === "auto"
                onPicked: backend.setOption("mode", "auto")
            }
            OptionChoice {
                label: qsTr("Docked")
                detail: qsTr("Renders for a TV, like a Switch 2 on its dock. The sharpest picture and the most work for the graphics chip.")
                chosen: panel.o.mode === "docked"
                onPicked: backend.setOption("mode", "docked")
            }
            OptionChoice {
                label: qsTr("Handheld")
                detail: qsTr("Renders for the console's own 1080p screen. Much lighter: for a graphics chip that can't keep up docked, or to save battery.")
                chosen: panel.o.mode === "handheld"
                onPicked: backend.setOption("mode", "handheld")
            }
        }
        Column {
            width: parent.width
            spacing: 10
            PanelHeading { text: qsTr("GRAPHICS CHIP") }
            // the chips Vulkan really has here that can run games (tools/gpus.py), not the driver files installed
            readonly property var chips: panel.o.chips || []
            Text {
                visible: !panel.o.chipsKnown || parent.chips.length === 0
                width: parent.width; wrapMode: Text.WordWrap
                text: !panel.o.chipsKnown ? qsTr("Looking for graphics chips…")
                                          : qsTr("No graphics chip that can run games was found. Setup says what is missing.")
                color: Theme.c("#a8a8b0"); font.family: Theme.family; font.pixelSize: Theme.px(14)
            }
            OptionChoice {
                visible: parent.chips.length === 1
                label: parent.chips.length === 1 ? parent.chips[0].short : ""
                detail: parent.chips.length === 1 && parent.chips[0].supported === false
                        ? qsTr("The only graphics chip here, so every game uses it, but Intel graphics is not supported yet: games may run slowly, draw wrongly or use so much memory that the PC stops responding.")
                        : qsTr("The only graphics chip here that can run games: every game uses it.")
                chosen: true
            }
            OptionChoice {
                visible: parent.chips.length > 1
                label: qsTr("Automatic"); badge: qsTr("Recommended")
                // switching by power only means something on a laptop: a desktop (no battery) is always "plugged in"
                detail: panel.o.hybrid && panel.o.battery
                        ? qsTr("On a charger, the dedicated chip for the best picture; on battery, the integrated one so the battery lasts longer. Now %1: %2.")
                              .arg(panel.o.pluggedIn ? qsTr("plugged in") : qsTr("on battery")).arg(panel.o.autoName)
                        : qsTr("Always the fastest chip here: %1.").arg(panel.o.autoName)
                chosen: panel.o.gpu === "auto"
                onPicked: backend.setOption("gpu", "auto")
            }
            Repeater {
                model: parent.chips.length > 1 ? parent.chips : []
                OptionChoice {
                    required property var modelData
                    label: modelData.short
                    badge: modelData.supported === false ? qsTr("Not supported yet") : ""
                    detail: modelData.supported === false
                            ? qsTr("Intel graphics is not supported yet: Automatic never uses it. Games here may run slowly, draw wrongly or use so much memory that the PC stops responding.")
                            : modelData.kind === "dedicated"
                            ? qsTr("Always this chip: the fastest, and the most power.")
                            : modelData.kind === "integrated"
                              ? (panel.o.battery ? qsTr("Always this chip: slower, but quiet and easy on the battery.")
                                                 : qsTr("Always this chip: slower, but quieter and cooler."))
                              : qsTr("Always this chip.")
                    chosen: panel.o.gpu !== "auto" && panel.o.chosen === modelData.id
                    onPicked: backend.setOption("gpu", modelData.id)
                }
            }
        }
        // a28: how much of a game's graphics data is loaded when it starts (the runtime's pipeline prewarm)
        Column {
            width: parent.width
            spacing: 10
            PanelHeading { text: qsTr("MEMORY USE"); detail: qsTr("Applies the next time a game starts. The picture is the same either way.") }
            OptionChoice {
                label: qsTr("Load everything up front")
                detail: qsTr("A game loads all of its graphics data when it starts. Good: nothing is fetched while you play, so new areas appear without an extra pause. Bad: about 2 to 3 GB more memory for as long as the game runs, which can be too much for a large game on a 16 GB PC.")
                chosen: panel.o.memory !== "lean"
                onPicked: backend.setOption("memory", "full")
            }
            OptionChoice {
                label: qsTr("Save memory")
                detail: qsTr("A game loads graphics data as it is needed. Good: about 2 to 3 GB less memory, and no slower in play. Bad: the first time you enter an area it can pause about half a second longer. After a graphics driver update, a game loads everything up front for one start while it rebuilds its saved data.")
                chosen: panel.o.memory === "lean"
                onPicked: backend.setOption("memory", "lean")
            }
        }
    }
    // Settings: the rest (game language, shelf order, appearance)
    Column {
        id: tabSettings
        visible: panel.tab === 2
        width: parent.width
        spacing: 14
        // b31: the system language games read
        PanelHeading { text: qsTr("GAME LANGUAGE"); topPadding: 0; detail: (Theme.skin !== "" ? qsTr("A game can have its own, among its own options.") : qsTr("A game can have its own, chosen inside its case.")) }
        PanelButton {
            readonly property var names: ({"ja": "日本語", "en-US": "English (US)", "en-GB": "English (UK)", "fr": "Français", "fr-CA": "Français (Canada)",
                "de": "Deutsch", "it": "Italiano", "es": "Español (España)", "es-419": "Español (Latinoamérica)", "nl": "Nederlands",
                "pt": "Português", "pt-BR": "Português (Brasil)", "ru": "Русский", "ko": "한국어", "zh-Hans": "简体中文", "zh-Hant": "繁體中文"})
            label: (panel.o.language === "auto" || !panel.o.language
                    ? qsTr("Your desktop's: %1").arg(names[panel.o.desktopLanguage] || "English (US)")
                    : names[panel.o.language] || panel.o.language) + "   " + qsTr("Change…")
            onClicked: panel.openLanguage()
        }
        // b30: the shelf's order
        PanelHeading { text: qsTr("SHELF ORDER") }
        Flow {
            width: parent.width
            spacing: 24
            OptionChoice {
                width: panel.colW
                label: qsTr("Last played first")
                detail: (Theme.skin !== "" ? qsTr("The game you played last comes first.") : qsTr("The game you played last stands on the left."))
                chosen: panel.o.order === "recent"
                onPicked: backend.setOption("order", "recent")
            }
            OptionChoice {
                width: panel.colW
                label: qsTr("As added")
                detail: qsTr("In the order the games were added.")
                chosen: panel.o.order === "added"
                onPicked: backend.setOption("order", "added")
            }
        }
        // 2026-12-31: the look: how the home screen and the pause menu are laid out (Look*.qml; the runtime's overlay_looks.h)
        PanelHeading {
            text: qsTr("LOOK")
            detail: qsTr("How Game Shelf and the pause menu inside a game are laid out. It can't be changed while a game is running.")
        }
        Flow {
            width: parent.width
            spacing: 24
            Repeater {
                model: [{ v: "classic", t: qsTr("Classic"), d: qsTr("Game cases standing on a shelf.") },
                        { v: "layers", t: qsTr("Layers"), d: qsTr("Every game a slanted strip of its own picture.") },
                        { v: "dial", t: qsTr("Dial"), d: qsTr("Turn a metal dial, with the game in its lens.") },
                        { v: "clean", t: qsTr("Clean"), d: qsTr("Names on one side, the game on the other. Nothing else.") },
                        { v: "cinema", t: qsTr("Cinema"), d: qsTr("The game fills the screen. The rest shows only while you choose.") },
                        { v: "glass", t: qsTr("Glass"), d: qsTr("The game fills the screen, with its menu on a pane of frosted glass.") }]
                OptionChoice {
                    required property var modelData
                    width: panel.colW
                    label: modelData.t; badge: modelData.v === "classic" ? qsTr("Default") : ""
                    detail: modelData.d
                    chosen: (panel.lookComing || panel.o.look || "classic") === modelData.v
                    onPicked: panel.pickLook(modelData.v)
                }
            }
        }
        // 2026-12-16: Dark Mode, the black and red look (the default), or Light Mode, white and blue (Theme.qml);
        // the pause menu inside a game follows from its next start (SWR_APPEARANCE)
        PanelHeading {
            text: qsTr("APPEARANCE")
            detail: qsTr("Game Shelf and the pause menu inside a game. A game that is running changes at its next start.")
        }
        Flow {
            width: parent.width
            spacing: 24
            OptionChoice {
                width: panel.colW
                label: qsTr("Dark Mode"); badge: qsTr("Default")
                detail: Theme.skin !== "" ? qsTr("Dark backgrounds.") : qsTr("Black and red.")
                chosen: panel.o.appearance !== "light"
                onPicked: backend.setOption("appearance", "dark")
            }
            OptionChoice {
                width: panel.colW
                label: qsTr("Light Mode")
                detail: Theme.skin !== "" ? qsTr("Light backgrounds.") : qsTr("White and blue.")
                chosen: panel.o.appearance === "light"
                onPicked: backend.setOption("appearance", "light")
            }
        }
    }
    Column {
        id: tabFolders
        visible: panel.tab === 3
        width: parent.width
        spacing: 14
        // b45: everything in one folder (new installs). An install from before keeps its folders apart and shows no button here
        PanelHeading {
            visible: backend.shelfFolder !== ""
            text: qsTr("GAME SHELF FOLDER"); topPadding: 0
            detail: qsTr("Everything Game Shelf keeps is in this one folder: Games (each with its Saves, Screenshots and Settings), Shelf (your list of games and covers) and System. Copy it to back up or move to another PC; delete it to remove everything.")
        }
        Rectangle {
            visible: backend.shelfFolder !== ""
            width: parent.width
            height: rootPath.implicitHeight + 24
            radius: 10; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
            TextEdit {
                id: rootPath
                x: 16; y: 12; width: parent.width - 32
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.WrapAnywhere
                text: backend.shelfFolder
                color: Theme.c("#ececee"); selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
                font.family: Theme.family; font.pixelSize: Theme.px(15)
            }
        }
        PanelButton {
            visible: backend.shelfFolder !== ""
            label: qsTr("Open Game Shelf folder")
            onClicked: {
                panel.folderNoteFailed = !backend.openFolder(backend.shelfFolder)
                panel.folderNote = panel.folderNoteFailed ? qsTr("The file manager could not be opened. The folder is %1").arg(backend.shelfFolder) : ""
            }
        }
        // b47: the whole folder to another place (another drive: copied, the copy checked, then the original removed)
        PanelButton {
            visible: backend.shelfFolder !== "" && !backend.shelfFolderFixed
            label: backend.shelfMove.running === true ? qsTr("Moving…") : qsTr("Move Game Shelf folder…")
            enabled_: !backend.adding && !backend.playing && !backend.busy && backend.shelfMove.running !== true
            onClicked: panel.moveShelfFolder()
        }
        PanelNote {
            visible: backend.shelfFolder !== "" && backend.shelfFolderFixed
            text: qsTr("To move this Game Shelf, close it and move the whole folder yourself. Game Shelf finds it when you start it again.")
        }
        PanelNote {
            visible: backend.shelfMove.running === true
            text: backend.shelfMove.of > 0
                  ? qsTr("Copying to %1: %2 of %3 GB. The folder stays where it is until the copy is complete and checked.")
                        .arg(backend.shelfMove.dest).arg((backend.shelfMove.copied / 1e9).toFixed(1)).arg((backend.shelfMove.of / 1e9).toFixed(1))
                  : qsTr("Moving to %1…").arg(backend.shelfMove.dest)
        }
        PanelNote {
            visible: backend.shelfMove.running === false && (backend.shelfMove.done === true || (backend.shelfMove.error || "") !== "")
            failed: (backend.shelfMove.error || "") !== ""
            text: (backend.shelfMove.error || "") !== "" ? backend.shelfMove.error
                  : qsTr("Moved. Everything Game Shelf keeps is now in %1.").arg(backend.shelfFolder)
        }
        PanelHeading {
            text: qsTr("GAMES FOLDER")
            detail: backend.buildsFolderFixed ? qsTr("Set by how this Game Shelf was started, so it can't be changed here.")
                                              : qsTr("Where Game Shelf builds and keeps your playable games. Most take 5 to 25 GB, the largest over 60 GB.")
        }
        Rectangle {
            width: parent.width
            height: folderPath.implicitHeight + 24
            radius: 10; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
            TextEdit {
                id: folderPath
                x: 16; y: 12; width: parent.width - 32
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.WrapAnywhere
                text: backend.buildsFolder
                color: Theme.c("#ececee"); selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
                font.family: Theme.family; font.pixelSize: Theme.px(15)
            }
        }
        PanelNote { visible: panel.folderNote !== ""; text: panel.folderNote; failed: panel.folderNoteFailed }
        PanelButton {
            visible: !backend.buildsFolderFixed
            label: qsTr("Change folder…")
            enabled_: !backend.adding
            onClicked: panel.changeFolder()
        }

        PanelHeading {
            text: qsTr("GAME FILES")
            detail: qsTr("Where you keep the games you dumped from your console (.nup, .nsp). Add Game lists them for you.")
        }
        Rectangle {
            width: parent.width
            height: filesPath.implicitHeight + 24
            radius: 10; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
            TextEdit {
                id: filesPath
                x: 16; y: 12; width: parent.width - 32
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.WrapAnywhere
                text: backend.packageFolder !== "" ? backend.packageFolder : qsTr("Not chosen yet")
                color: backend.packageFolder !== "" ? Theme.c("#ececee") : Theme.c("#8a8a92"); selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
                font.family: Theme.family; font.pixelSize: Theme.px(15)
            }
        }
        PanelButton {
            label: backend.packageFolder !== "" ? qsTr("Change folder…") : qsTr("Choose folder…")
            onClicked: panel.changeGameFiles()
        }
    }

    Column {
        id: tabStorage
        visible: panel.tab === 4
        width: parent.width
        spacing: 14
        PanelHeading {
            text: qsTr("STORAGE"); topPadding: 0
            detail: qsTr("What each game takes on this PC's disk. Prepared graphics are made again when missing. Clean up never touches saves; Uninstall asks whether to keep them.")
        }
        Text {
            visible: !panel.st.known
            width: parent.width; wrapMode: Text.WordWrap
            text: panel.st.failed ? panel.st.message : qsTr("Measuring… large games take a few seconds each.")
            color: Theme.c("#a8a8b0"); font.family: Theme.family; font.pixelSize: Theme.px(14)
        }
        // the whole shelf, and the clean-up for all of it
        Rectangle {
            visible: panel.st.known === true
            width: parent.width; height: allCol.implicitHeight + 28
            radius: 12; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
            Column {
                id: allCol
                x: 16; y: 14; width: parent.width - 32
                spacing: 10
                Row {
                    spacing: 10
                    Text { text: qsTr("All games"); color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16); font.weight: Theme.wt(Font.DemiBold) }
                    Text { text: panel.size(panel.st.total); color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16) }
                    Text {
                        visible: panel.st.measuring === true
                        text: qsTr("measuring again…"); color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(14)
                        anchors.baseline: parent.children[0].baseline
                    }
                }
                Text {
                    width: parent.width; wrapMode: Text.WordWrap
                    text: (panel.st.cleanable || 0) >= panel.minClean
                          ? qsTr("Clean up can free %1: shader translations left behind when the translator was updated. No game uses them, nothing has to be prepared again and games play the same.").arg(panel.size(panel.st.cleanable))
                          : qsTr("Nothing to clean up: no game keeps old shader translations.")
                    color: Theme.c("#a8a8b0"); font.family: Theme.family; font.pixelSize: Theme.px(14)
                }
                PanelButton {
                    visible: (panel.st.cleanable || 0) >= panel.minClean
                    label: panel.st.cleaning ? qsTr("Cleaning up %1…").arg(panel.st.cleaning) : qsTr("Clean up all games")
                    primary: true
                    enabled_: !panel.st.cleaning && !panel.st.measuring && !panel.st.uninstalling
                    onClicked: backend.cleanStorage("")
                }
                PanelNote { visible: panel.st.known === true && (panel.st.message || "") !== ""; text: panel.st.message || ""; failed: panel.st.failed === true }
            }
        }
        Repeater {
            model: panel.st.known ? (panel.st.games || []).slice().sort((a, b) => b.total - a.total) : []
            Rectangle {
                id: gameRow
                required property var modelData
                width: tabStorage.width; height: gameCol.implicitHeight + 24
                radius: 12; color: Theme.c("#141416"); border.color: Theme.c("#2a2a2e"); border.width: 1
                Column {
                    id: gameCol
                    x: 16; y: 12; width: parent.width - 32
                    spacing: 8
                    Item {
                        width: parent.width; height: titleText.implicitHeight
                        Text {
                            id: titleText
                            width: parent.width - totalText.implicitWidth - 12; elide: Text.ElideRight
                            text: gameRow.modelData.title; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(15); font.weight: Theme.wt(Font.DemiBold)
                        }
                        Text {
                            id: totalText
                            anchors.right: parent.right
                            text: panel.size(gameRow.modelData.total); color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(15)
                        }
                    }
                    // one bar, a part each, in proportion
                    Row {
                        width: parent.width; height: 8
                        Repeater {
                            model: panel.partOrder
                            Rectangle {
                                required property string modelData
                                readonly property real share: gameRow.modelData.total > 0 ? gameRow.modelData.parts[modelData] / gameRow.modelData.total : 0
                                width: gameCol.width * share; height: 8
                                color: panel.partColors[modelData]
                                visible: width >= 1
                            }
                        }
                    }
                    Flow {
                        width: parent.width; spacing: 14
                        Repeater {
                            model: panel.partOrder.filter(k => gameRow.modelData.parts[k] >= 10 * 1024 * 1024)
                            Row {
                                required property string modelData
                                spacing: 6
                                Rectangle { width: 8; height: 8; radius: 2; color: panel.partColors[modelData]; anchors.verticalCenter: parent.verticalCenter }
                                Text {
                                    text: panel.partNames[modelData] + " " + panel.size(gameRow.modelData.parts[modelData])
                                    color: Theme.c("#a8a8b0"); font.family: Theme.family; font.pixelSize: Theme.px(13)
                                }
                            }
                        }
                    }
                    PanelButton {
                        visible: gameRow.modelData.cleanable >= panel.minClean
                        label: panel.st.cleaning === gameRow.modelData.title ? qsTr("Cleaning up…")
                                                                               : qsTr("Clean up: frees %1").arg(panel.size(gameRow.modelData.cleanable))
                        enabled_: !panel.st.cleaning && !panel.st.measuring && !panel.st.uninstalling
                        onClicked: backend.cleanStorage(gameRow.modelData.exe)
                    }
                    // b45 uninstall (2026-12-15): one press asks, then two ways to do it, or back out
                    PanelButton {
                        visible: panel.uninstallAsk !== gameRow.modelData.exe
                        label: panel.st.uninstalling === gameRow.modelData.title ? qsTr("Uninstalling…") : qsTr("Uninstall…")
                        enabled_: !panel.st.cleaning && !panel.st.uninstalling && !backend.playing && !backend.adding
                        onClicked: panel.uninstallAsk = gameRow.modelData.exe
                    }
                    Column {
                        visible: panel.uninstallAsk === gameRow.modelData.exe
                        width: parent.width; spacing: 8
                        Text {
                            width: parent.width; wrapMode: Text.WordWrap
                            text: qsTr("Uninstall %1? It leaves the shelf and its files are deleted from this PC for good (%2). The game file you added it from is not touched, so you can add it again.")
                                  .arg(gameRow.modelData.title).arg(panel.size(gameRow.modelData.total))
                            color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(14)
                        }
                        Flow {
                            width: parent.width; spacing: 10
                            PanelButton {
                                label: qsTr("Uninstall, keep my saves")
                                primary: true
                                onClicked: { panel.uninstallAsk = ""; backend.uninstallGame(gameRow.modelData.exe, true) }
                            }
                            PanelButton {
                                label: qsTr("Uninstall everything, saves too")
                                onClicked: { panel.uninstallAsk = ""; backend.uninstallGame(gameRow.modelData.exe, false) }
                            }
                            PanelButton {
                                label: qsTr("Cancel")
                                onClicked: panel.uninstallAsk = ""
                            }
                        }
                    }
                }
            }
        }
        Text {
            width: parent.width; wrapMode: Text.WordWrap
            text: qsTr("To remove Game Shelf itself, see UNINSTALL.md, beside Game Shelf: it lists every folder Game Shelf and its games write to.")
            color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(13)
        }
    }

    footer: [
        Row {
            spacing: 8
            Rectangle { width: 8; height: 8; radius: 4; color: Theme.c("#2f9e5a"); anchors.verticalCenter: parent.verticalCenter }
            Text {
                text: qsTr("Saved automatically. Changes apply the next time a game starts.")
                color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(14)
            }
        }
    ]
}
