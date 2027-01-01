import QtQuick
import GameShelfTheme
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Dialogs
import QtQuick.Effects
import QtQuick.Window

import "generated/layout.js" as Layout

ApplicationWindow {
    id: win
    width: 1600
    height: 900
    minimumWidth: 960
    minimumHeight: 540
    visible: true
    title: qsTr("Game Shelf")
    color: Theme.c("black")     // the bars around the 16:9 stage

    Material.theme: Material.Light
    Material.accent: Theme.c("#dc1f26")

    property int hoverIndex: -1
    // Interface sounds (Options -> Sound and picture). Not while a game is running: the shelf is behind it.
    function sound(name) {
        const level = backend.options.sounds
        if (level !== "off" && !backend.playing)
            sounds.play(name, level === "quiet" ? 0.4 : 1.0)
    }
    onHoverIndexChanged: if (hoverIndex >= 0 && selectedIndex < 0) sound("hover")
    // Play: the closing taps in reverse, a step up (12-06), only when the game really starts
    function startGame(i) {
        const wasBusy = backend.busy
        backend.play(i)
        if (!wasBusy && backend.busy)
            sounds.play("play", backend.options.sounds === "quiet" ? 0.4 : backend.options.sounds === "off" ? 0 : 1.0)
    }
    property int selectedIndex: -1
    property bool helpVisible: false
    property bool optionsVisible: false
    property bool controlsVisible: false
    property bool pairVisible: false   // Add controller (PairPanel)
    property bool playersVisible: false   // Players (PlayersPanel, 2026-12-28)
    property bool tuneVisible: false   // Controller tuning (TuningPanel, b24), over Controls when opened from there
    property bool langVisible: false   // Game language (LanguagePanel, b31): from Options, or a case (langGame)
    property int langGame: -1
    property int tuneGame: -1          // its game (-1: the shelf's tuning)
    property int controlsGame: -1   // b8: the Controls panel is for this game's own set (-1: the shelf's)
    property int savesIndex: -1   // the game whose Earlier saves panel is open
    property int artIndex: -1     // the game whose Pictures panel is open
    property bool setupVisible: false   // This PC (SetupPanel): from Help, or the notice when something the games need is gone
    property bool installVisible: false // Install what's missing (InstallDialog): only ever opened by the person
    // the looks (2026-12-31, Options > Settings > Look): Classic is the shelf below; the others take its place (LookBase.qml) while there
    // are games on it. lookGame: the game chosen there; Add a game and About open as panels of their own
    readonly property string look: backend.options.look || "classic"
    readonly property bool swapping: lookSwap.running   // from one look to the next
    readonly property bool themed: look !== "classic" && !welcoming
    property int lookGame: -1
    readonly property real padBarW: controllerBar.width
    property bool addVisible: false
    property int aboutIndex: -1
    property alias prepAll: stage.prepAll
    readonly property int currentGame: selectedIndex >= 0 ? selectedIndex : themed ? lookGame : -1
    onThemedChanged: if (themed) { if (selectedIndex === count && count > 0) addVisible = true; selectedIndex = -1; hoverIndex = -1 }
                     else { addVisible = false; aboutIndex = -1 }
    property bool exitVisible: false    // Exit Game Shelf? (Esc or the controller's B on the bare shelf)
    // the games folder is the person's choice (2026-12-02): the picker, and what happened after a pick ("" = nothing to say)
    property string folderNote: ""
    property bool folderNoteFailed: false
    function pickBuildsFolder() { folderNote = ""; folderPicker.open() }
    FolderDialog {
        id: folderPicker
        title: qsTr("Choose a folder for your games")
        currentFolder: {
            // the chosen folder if it is there yet, else the nearest folder above it that is
            let p = backend.buildsFolder
            return "file://" + p.substring(0, p.lastIndexOf("/") > 0 ? p.lastIndexOf("/") : p.length)
        }
        onAccepted: {
            const err = backend.setBuildsFolder(selectedFolder.toString())
            win.folderNoteFailed = err !== ""
            win.folderNote = err !== "" ? err
                : backend.games.length > 0 ? qsTr("New games will be built in %1. Games already on the shelf stay where they are.").arg(backend.buildsFolder)
                : qsTr("Your games will be built in %1.").arg(backend.buildsFolder)
            if (err === "") folderNoteClear.restart()
        }
    }
    // b47: the Game Shelf folder. During the first run the pick is only noted (made when Next is pressed); from Options it moves it
    property bool shelfPickMoves: false
    function pickShelfFolder(move) { folderNote = ""; shelfPickMoves = move; shelfFolderPicker.open() }
    FolderDialog {
        id: shelfFolderPicker
        title: win.shelfPickMoves ? qsTr("Choose the new place for the Game Shelf folder") : qsTr("Choose where the Game Shelf folder goes")
        currentFolder: {
            let p = win.shelfPickMoves ? backend.shelfFolder : backend.shelfFolderChoice
            return "file://" + p.substring(0, p.lastIndexOf("/") > 0 ? p.lastIndexOf("/") : p.length)
        }
        onAccepted: {
            const err = win.shelfPickMoves ? backend.moveShelfFolder(selectedFolder.toString()) : backend.chooseShelfFolder(selectedFolder.toString())
            win.folderNoteFailed = err !== ""
            win.folderNote = err
        }
    }
    function pickGameFiles() { folderNote = ""; gameFilesPicker.open() }
    FolderDialog {
        id: gameFilesPicker
        title: qsTr("Choose the folder with your game files")
        currentFolder: backend.packageFolder !== "" ? "file://" + backend.packageFolder : backend.gamesFolder
        onAccepted: {
            const err = backend.setPackageFolder(selectedFolder.toString())
            win.folderNoteFailed = err !== ""
            win.folderNote = err !== "" ? err : qsTr("Add Game will list the game files in %1.").arg(backend.packageFolder)
            if (err === "") folderNoteClear.restart()
        }
    }
    Timer { id: folderNoteClear; interval: 9000; onTriggered: if (!win.folderNoteFailed) win.folderNote = "" }
    readonly property bool panelOpen: helpVisible || optionsVisible || controlsVisible || pairVisible || playersVisible || tuneVisible || langVisible || setupVisible || installVisible || exitVisible || addVisible || aboutIndex >= 0 || savesIndex >= 0 || artIndex >= 0
    // something missing that the system's package manager can install, and a way to ask for the password (setup_check)
    readonly property bool canInstall: !!(backend.setup.installer && backend.setup.installer.pkexec)
                                       && (backend.setup.checks || []).some(c => c.state !== "ok" && (c.packages || []).length > 0)
    // the first run: nothing on the shelf yet, so the stage itself is the welcome with the setup checks (2026-12-02)
    readonly property bool welcoming: count === 0
    property bool welcomeDone: false   // the welcome's Done: this session only, an empty shelf brings it back next start
    // after that, only something the games need to RUN going missing is brought up again (a red notice by Help)
    readonly property bool setupBroken: count > 0 && backend.setup.ok === false
    readonly property int shownIndex: selectedIndex >= 0 ? selectedIndex : hoverIndex
    readonly property int count: backend.games.length
    readonly property int total: count + 1          // the games, then the Add Game case
    // b30: the shelf's order, left to right (backend.shelfOrder: last played first, or as added); only taken while no case is open
    // or a game runs, so a case never moves out from under you. slot(i): where game i stands; at(s): the game at slot s
    property var order: []
    function syncOrder() { if (selectedIndex < 0 && !backend.busy) order = backend.shelfOrder }
    onSelectedIndexChanged: syncOrder()
    Connections { target: backend; function onStatsChanged() { win.syncOrder() } function onStateChanged() { win.syncOrder() } }
    // b33: the shelf reads Joy-Cons as the games will (a pair, or each its own player); live, so Separate / Combine show at once
    function syncJoycons() { controls.setJoyconsCombined(backend.options.joycons !== "separate") }
    Connections { target: backend; function onOptionsChanged() { win.syncJoycons() } }
    // the panels wear the look too, in the colours of the game that is chosen (Theme.qml)
    readonly property var wornGame: themed && lookGame >= 0 && lookGame < count ? backend.games[lookGame] : null
    Binding { target: Theme; property: "skin"; value: win.themed ? win.look : "" }
    Binding { target: Theme; property: "accent"; value: win.wornGame ? win.wornGame.accent : "#8d939f" }
    Binding { target: Theme; property: "deep"; value: win.wornGame ? win.wornGame.deep : "#2b2e36" }
    Binding { target: Theme; property: "shot"; value: win.wornGame && backend.arts[win.lookGame] ? backend.arts[win.lookGame].screenshot || backend.arts[win.lookGame].cover || "" : "" }
    // b29: gameshelf --play <id> (a game's launcher entry): at start, or handed over by a second start. Not over an open panel or a
    // running game: then the shelf only comes forward
    function playFromLauncher(i) {
        win.raise(); win.requestActivate()
        if (i < 0 || i >= count || backend.busy || panelOpen) return
        if (themed && lookView.item) lookView.item.show(i)
        else pick(i)
        startGame(i)
    }
    Connections {
        target: backend
        function onPlayRequested(i) { win.playFromLauncher(i) }
        function onRaiseRequested() { win.raise(); win.requestActivate() }
    }
    function slot(i) { return order.length === count && i >= 0 && i < count ? order.indexOf(i) : i }
    function at(s) { return order.length === count && s >= 0 && s < count ? order[s] : s }
    readonly property var adderGame: ({
        id: "add", title: qsTr("Add Game"), spineTop: "", spineTitle: qsTr("ADD GAME"), accent: Theme.c("#2f8f6a"), cover: "", screenshot: "",
        description: qsTr("Turn a game you dumped from your own console into a native Linux game. Choose its game file on the right: Game Shelf reads it, recompiles its code and prepares its graphics, then puts it on the shelf with its own case. The build takes 10 to 60 minutes and goes on if you close the shelf; open this case again to see how far it is.")
    })
    readonly property real k: Math.min(width / 1920, height / 1080)
    property bool wasFullScreen: false

    Component.onCompleted: {
        syncJoycons()
        syncOrder()
        if (startPlay !== "") Qt.callLater(() => backend.Play(startPlay))
        if (startFullScreen) showFullScreen()
        controls.navigate(navOn)   // b14: the controller drives the shelf
        controls.watchMouse(win)
        controls.seatIds = backend.options.players || ""
        controls.watchSeats(true)   // the controller bar
        backend.checkSetup()   // read-only, a fraction of a second, in the background (tools/setup_check.py)
        if (welcoming && backend.packageFolder !== "") backend.scanPackages()   // the welcome says how many game files
    }

    function pick(i) {
        if (i < 0 || i >= total || backend.busy)
            return
        hoverIndex = i
        selectedIndex = i
    }
    function putBack() {
        if (selectedIndex >= 0 && !backend.busy)
            selectedIndex = -1
    }
    function step(d) {
        if (selectedIndex >= 0 || panelOpen)
            return
        hoverIndex = at(hoverIndex < 0 ? (d > 0 ? 0 : total - 1)
                                       : Math.max(0, Math.min(total - 1, slot(hoverIndex) + d)))
    }
    function activate() {
        if (panelOpen)
            return
        if (themed) {
            if (lookView.item) lookView.item.enter()
        } else if (selectedIndex < 0) {
            pick(hoverIndex < 0 ? at(0) : hoverIndex)
        } else if (selectedIndex === count) {
            if (adderCase.isOpen)
                adderCase.chooseFile()
        } else {
            const c = cases.itemAt(selectedIndex)
            if (c && c.isOpen)
                win.startGame(selectedIndex)
        }
    }

    // Esc / Backspace / the controller's B: closes what is on top, else puts the case back. mayExit (Esc and B, not Backspace):
    // with nothing open at all, asks whether to exit Game Shelf
    function back(mayExit) {
        if (swapping) { lookSwap.finish(); return }
        if (exitVisible) exitVisible = false
        else if (welcomeKeys && welcome.step > 0) welcome.back()
        else if (controllerBar.menuSeat >= 0) controllerBar.menuSeat = -1   // a controller's menu, on the bare shelf
        else if (tuneVisible) { if (tunePanel.testing) tunePanel.testing = false; else tuneVisible = false }   // Esc ends a live test first
        else if (langVisible) langVisible = false
        else if (controlsVisible) controlsPanel.requestClose()
        else if (pairVisible) pairVisible = false
        else if (playersVisible) playersVisible = false
        else if (installVisible) installVisible = false
        else if (setupVisible) setupVisible = false
        else if (artIndex >= 0) artIndex = -1
        else if (savesIndex >= 0) savesIndex = -1
        else if (optionsVisible) optionsVisible = false
        else if (helpVisible) helpVisible = false
        else if (addVisible) addVisible = false
        else if (aboutIndex >= 0) aboutIndex = -1
        else if (themed && lookView.item && !backend.busy && lookView.item.leave()) return
        else if (selectedIndex >= 0) putBack()
        else if (mayExit) askExit()
    }
    // the bare shelf (no case, panel or controller menu open): Yes / No, the ring on Yes so Enter or A answers at once.
    // Not while a game runs, as Q
    function askExit() {
        if (backend.busy || panelOpen) return
        exitVisible = true
        const yes = navDefault(navTargets())
        if (yes) { navItem = yes; navShown = true }
    }
    function openSaves() { if (!backend.busy && !optionsVisible && currentGame >= 0 && currentGame < count) savesIndex = currentGame }
    function openPictures() { if (!backend.busy && !optionsVisible && currentGame >= 0 && currentGame < count) artIndex = currentGame }
    // C: in an open case, that game's own controls (b8); else the shelf's
    // kind (2026-12-28): "keys" / "pad" opens that page; left out, the one a connected controller or its absence suggests
    function openControls(forCase, kind) {
        if (backend.busy || exitVisible || swapping) return
        if (controlsVisible) { controlsPanel.requestClose(); return }
        controlsPanel.tab = kind === "pad" || (kind !== "keys" && (controls.seats || []).some(x => !x.empty)) ? 1 : 0
        controlsGame = forCase && currentGame >= 0 && currentGame < count ? currentGame : -1
        optionsVisible = false
        controlsVisible = true
    }

    // ---- Controller and keyboard navigation (b14, 2026-12-06) ----
    // Whatever is open on top (a panel, the open case, the welcome) is the scope; everything clickable in it (a MouseArea with
    // the hand cursor, shown and enabled) can take the focus ring. The d-pad / stick / arrow keys move the ring to the nearest
    // one that way, A / Enter presses it. On the bare shelf left / right walk the cases as before. A click area can opt out
    // (padIgnore: true) or ask to be where the ring starts (padDefault: true; a primary button also counts).
    readonly property Item navScope: exitVisible ? exitDialog : installVisible ? installDialog : setupVisible ? setupPanel : langVisible ? langPanel : tuneVisible ? tunePanel : controlsVisible ? controlsPanel
        : pairVisible ? pairPanel : playersVisible ? playersPanel : artIndex >= 0 ? artPanel : savesIndex >= 0 ? savesPanel : optionsVisible ? optionsPanel : helpVisible ? helpPanel
        : addVisible ? addPanel : aboutIndex >= 0 ? aboutPanel
        : selectedIndex === count ? adderCase : selectedIndex >= 0 ? cases.itemAt(selectedIndex) : welcomeKeys ? welcome : null
    property Item navItem: null
    property bool navShown: false     // the ring is on screen (hidden again when the mouse moves)
    property bool padUsed: false      // a controller was used this session: hints say its buttons
    onNavScopeChanged: navItem = null

    function navTargets() {
        const out = []
        const walk = (it) => {
            for (const c of it.children) {
                if (!c.visible || c.opacity < 0.05) continue
                if (c.cursorShape === Qt.PointingHandCursor && c.pressAndHoldInterval !== undefined && c.enabled
                        && c.padIgnore !== true && c.width > 0 && c.height > 0)
                    out.push(c)
                walk(c)
            }
        }
        if (navScope) walk(navScope)
        return out
    }
    function navShape(it) {   // what the ring goes round: the click area, or what it belongs to when it covers that
        const p = it.parent
        return p && p !== navScope && it.width >= p.width - 0.5 && it.height >= p.height - 0.5 && p.width > 0 ? p : it
    }
    function navRect(it) { const t = navShape(it); return t.mapToItem(win.contentItem, 0, 0, t.width, t.height) }
    function navFlick(it) {
        for (let p = it.parent; p; p = p.parent)
            if (p.contentY !== undefined && p.contentHeight !== undefined && p.flickableDirection !== undefined) return p
        return null
    }
    function navInView(it) {
        const f = navFlick(it)
        if (!f) return true
        const r = it.mapToItem(f, 0, 0, it.width, it.height)
        return r.y + r.height > 0 && r.y < f.height
    }
    function navDefault(list) {
        const seen = list.filter(t => navInView(t))
        const d = seen.find(t => t.padDefault === true) || seen.find(t => t.parent && t.parent.primary === true)
        if (d) return d
        const sorted = seen.slice().sort((a, b) => { const ra = navRect(a), rb = navRect(b)
                                                     return Math.abs(ra.y - rb.y) > 8 ? ra.y - rb.y : ra.x - rb.x })
        return sorted.length ? sorted[0] : null
    }
    function navReveal() {
        const it = navItem, f = it ? navFlick(it) : null
        if (!f) return
        const r = it.mapToItem(f, 0, 0, it.width, it.height), m = 24
        if (r.y < m) f.contentY = Math.max(0, f.contentY + r.y - m)
        else if (r.y + r.height > f.height - m) f.contentY = Math.min(Math.max(0, f.contentHeight - f.height), f.contentY + r.y + r.height - f.height + m)
    }
    // one step: false when nothing is that way (the caller may scroll instead)
    function navMove(dir) {
        const list = navTargets()
        if (!list.length) return false
        if (!navItem || list.indexOf(navItem) < 0 || !navShown) {   // the first press shows where the ring is
            const d = navDefault(list)
            if (!d) return false
            navItem = d; navShown = true; navReveal(); return true
        }
        const c = navRect(navItem), cx = c.x + c.width / 2, cy = c.y + c.height / 2
        const vert = dir === "up" || dir === "down", sign = dir === "down" || dir === "right" ? 1 : -1
        let best = null, bestScore = 1e12
        for (const t of list) {
            if (t === navItem) continue
            const r = navRect(t), tx = r.x + r.width / 2, ty = r.y + r.height / 2
            const ahead = vert ? (ty - cy) * sign : (tx - cx) * sign
            if (ahead <= 2) continue
            // the gap between the edges that way, and how far off to the side (0 when they overlap sideways)
            const gap = Math.max(0, vert ? (sign > 0 ? r.y - (c.y + c.height) : c.y - (r.y + r.height))
                                         : (sign > 0 ? r.x - (c.x + c.width) : c.x - (r.x + r.width)))
            const side = vert ? Math.max(0, Math.max(r.x, c.x) - Math.min(r.x + r.width, c.x + c.width))
                              : Math.max(0, Math.max(r.y, c.y) - Math.min(r.y + r.height, c.y + c.height))
            const score = gap + side * 3 + Math.abs(vert ? tx - cx : ty - cy) * 0.05
            if (score < bestScore) { bestScore = score; best = t }
        }
        if (!best) return false
        navItem = best; navShown = true; navReveal(); return true
    }
    function navPress() {
        if (swapping) { lookSwap.finish(); return true }
        const list = navTargets()
        if (!navItem || list.indexOf(navItem) < 0) navItem = navDefault(list)
        if (!navItem) return false
        navItem.clicked(null)   // no handler here reads the mouse event
        return true
    }
    function navGo(dir) {
        if (swapping) { lookSwap.finish(); return }
        if (navScope) {
            if (navMove(dir)) return
            if ((dir === "up" || dir === "down") && navScope.scroll) navScope.scroll(dir === "up" ? -120 : 120)   // long text: scroll
            return
        }
        if (themed) { if (lookView.item && !panelOpen) lookView.item.go(dir); return }
        if (dir === "left" || dir === "right") step(dir === "left" ? -1 : 1)
    }
    // the controller: buttons through the person's own bindings, so A is A here as in the game
    readonly property var padAction: { const m = {}; for (const r of (backend.controlMap.pad || [])) m[r.physical] = r.action; return m }
    function padButton(a) {
        if (swapping) { lookSwap.finish(); return }
        if (a === "a" && pointer.shown) { pointer.press(); return }   // the stick's pointer is out: A presses where it is (let go = a click; held = a drag)
        if (a === "a") { if (crashBar.visible && !navScope) backend.startAgain(); else if (navScope) navPress(); else activate() }
        else if (a === "b") { if (crashBar.visible && !navScope) backend.clearCrash(); else back(true) }
        else if (a === "plus") { if (!backend.busy && !controlsVisible && !tuneVisible && !langVisible && !exitVisible) optionsVisible = !optionsVisible }
        else if (a === "minus") { if (!exitVisible) helpVisible = !helpVisible }
        else if ((a === "l" || a === "r") && navScope && navScope.tabs && navScope.tabs.length && (!helpVisible || navScope === helpPanel)) navScope.nextTab(a === "r" ? 1 : -1)   // Options' tabs, when it is on top
        else if (a === "x") openSaves()
        else if (a === "y") openPictures()
    }
    readonly property bool navOn: active && visible && !backend.playing
    onNavOnChanged: controls.navigate(navOn)
    Connections {
        target: controls
        function onNavMove(dir) { win.padUsed = true; pointer.shown = false; win.navGo(dir) }
        function onNavStick(x, y) { win.padUsed = true; pointer.drive(x, y) }
        // the real mouse moved: the ring and the drawn pointer step aside (Controls.watchMouse leaves the stick's own moves out)
        function onMouseMoved() { win.navShown = false; pointer.shown = false }
        function onNavScroll(y) { win.padUsed = true; pointer.scroll(y) }
        function onNavButton(physical) { win.padUsed = true; win.padButton(win.padAction[physical] || "") }
        function onNavButtonUp(physical) { pointer.release() }
    }

    // The game takes the screen while it runs; the shelf comes back after.
    Timer { id: leave; interval: 600; onTriggered: if (backend.playing) win.hide() }
    Connections {
        target: backend
        function onStateChanged() {
            if (backend.playing && win.visible) {
                win.wasFullScreen = win.visibility === Window.FullScreen
                if (win.themed) leave.restart()   // a look shows its way into the game first (the game is already starting)
                else win.hide()
            } else if (!backend.playing && !win.visible) {
                if (win.wasFullScreen)
                    win.showFullScreen()
                else
                    win.show()
                win.raise()
                win.requestActivate()
            }
        }
    }

    // the welcome steps on screen (and nothing over them): Left / Right / Enter page through them, Backspace goes back
    readonly property bool welcomeKeys: welcome.opacity === 1 && !panelOpen
    // Left / Right: the welcome's pages, else the ring (in a panel or an open case), else the cases on the shelf
    Shortcut { sequence: "Left"; context: Qt.ApplicationShortcut; onActivated: win.welcomeKeys && !win.navShown ? welcome.back() : win.navGo("left") }
    Shortcut { sequence: "Right"; context: Qt.ApplicationShortcut; onActivated: win.welcomeKeys && !win.navShown ? welcome.next() : win.navGo("right") }
    // Enter: what the ring is on when it shows, else as before (the welcome's Next, open / play the case)
    Shortcut { sequences: ["Return", "Enter", "Space"]; context: Qt.ApplicationShortcut
               onActivated: win.navShown && win.navScope ? win.navPress() : win.welcomeKeys ? welcome.next() : win.activate() }
    Shortcut { sequence: "Escape"; context: Qt.ApplicationShortcut; onActivated: win.back(true) }
    Shortcut { sequence: "Backspace"; context: Qt.ApplicationShortcut; onActivated: win.back(false) }
    Shortcut { sequence: "P"; context: Qt.ApplicationShortcut; onActivated: win.openPictures() }
    Shortcut { sequence: "S"; context: Qt.ApplicationShortcut; onActivated: win.openSaves() }
    Shortcut { sequence: "O"; context: Qt.ApplicationShortcut; onActivated: if (!win.swapping && !backend.busy && !win.controlsVisible && !win.tuneVisible && !win.langVisible && !win.exitVisible) win.optionsVisible = !win.optionsVisible }
    Shortcut { sequence: "C"; context: Qt.ApplicationShortcut
               onActivated: win.openControls(!win.optionsVisible) }
    Shortcut { sequence: "Up"; context: Qt.ApplicationShortcut; enabled: !!win.navScope || win.themed; onActivated: win.navGo("up") }
    Shortcut { sequence: "Down"; context: Qt.ApplicationShortcut; enabled: !!win.navScope || win.themed; onActivated: win.navGo("down") }
    // Options' tabs: Tab / Shift+Tab (the controller's L / R, padButton)
    Shortcut { sequence: "Tab"; context: Qt.ApplicationShortcut; enabled: !!win.navScope && !!win.navScope.tabs && win.navScope.tabs.length > 0 && (!win.helpVisible || win.navScope === helpPanel); onActivated: win.navScope.nextTab(1) }
    Shortcut { sequence: "Shift+Tab"; context: Qt.ApplicationShortcut; enabled: !!win.navScope && !!win.navScope.tabs && win.navScope.tabs.length > 0 && (!win.helpVisible || win.navScope === helpPanel); onActivated: win.navScope.nextTab(-1) }
    Shortcut { sequence: "PgUp"; context: Qt.ApplicationShortcut; enabled: win.helpVisible || win.controlsVisible || win.setupVisible; onActivated: (win.setupVisible ? setupPanel : win.controlsVisible ? controlsPanel : helpPanel).scroll(-500) }
    Shortcut { sequence: "PgDown"; context: Qt.ApplicationShortcut; enabled: win.helpVisible || win.controlsVisible || win.setupVisible; onActivated: (win.setupVisible ? setupPanel : win.controlsVisible ? controlsPanel : helpPanel).scroll(500) }
    Shortcut { sequences: ["?", "H", "F1"]; context: Qt.ApplicationShortcut; onActivated: if (!win.swapping && !win.exitVisible) win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; onActivated: if (!backend.busy) Qt.quit() }
    Shortcut { sequence: "F11"; context: Qt.ApplicationShortcut
               onActivated: win.visibility === Window.FullScreen ? win.showNormal() : win.showFullScreen() }

    Item {   // the home screen, without its panels: LookSwap takes a picture of it
    id: home
    anchors.fill: parent
    // Everything is laid out on a 1920x1080 stage, scaled to fit the window.
    Item {
        id: stage
        width: 1920
        height: 1080
        anchors.centerIn: parent
        scale: win.k
        visible: !win.themed

        // ---- The shelf: black, the shown game's screenshot above one red-lit line that the cases stand on ----
        readonly property real shelfK: 0.85                // size of the shelf row (cases, name, + button); 1 = the original size
        readonly property real lineY: 935
        readonly property real caseH: 330 * shelfK         // a case's height on the line, in stage pixels
        readonly property real restTurn: 0.5               // how far the cases rest turned to the right (0 = spine only, 1 = cover only)
        readonly property real pitch: 158 * shelfK         // from one case to the next
        readonly property real rowRight: 1920 - 250 * shelfK   // the right edge of the row; the + button lives past it
        readonly property real rowLeft: rowRight - Math.max(win.count, 1) * pitch
        // the game whose picture and name are shown: the one pointed at or open, else the last one shown
        property int bgIndex: win.at(0)   // (the leftmost until one is pointed at)
        Connections {
            target: win
            function onShownIndexChanged() { if (win.shownIndex >= 0 && win.shownIndex < win.count) stage.bgIndex = win.shownIndex }
        }
        readonly property var bgGame: win.count > 0 ? backend.games[Math.min(bgIndex, win.count - 1)] : null

        Rectangle { z: 0; x: -2000; y: -2000; width: stage.width + 4000; height: stage.height + 4000; color: Theme.c("black") }

        // The screenshot fills everything above the line, fading to black at the line and behind the name.
        Item {
            id: backdrop
            z: 1
            width: stage.width
            height: stage.lineY
            clip: true
            Repeater {
                model: win.themed ? [] : backend.games
                Image {
                    required property var modelData
                    required property int index
                    anchors.fill: parent
                    source: backend.arts[index] ? backend.arts[index].screenshot : ""
                    fillMode: Image.PreserveAspectCrop
                    sourceSize.width: 1920
                    asynchronous: true
                    smooth: true
                    opacity: index === stage.bgIndex ? 0.9 : 0
                    Behavior on opacity { NumberAnimation { duration: 450; easing.type: Easing.InOutQuad } }
                }
            }
            Rectangle {   // down to black at the line
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Theme.c("#00000000") }
                    GradientStop { position: 0.55; color: Theme.c("#33000000") }
                    GradientStop { position: 1.0; color: Theme.c("#ff000000") }
                }
            }
            Rectangle {   // a little shade at the top, behind the time and the buttons
                width: parent.width; height: 170
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Theme.c("#73000000") }
                    GradientStop { position: 1.0; color: Theme.c("#00000000") }
                }
            }
            Rectangle {   // and darker on the left, behind the name
                anchors.fill: parent
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: Theme.c("#cc000000") }
                    GradientStop { position: 0.5; color: Theme.c("#33000000") }
                    GradientStop { position: 1.0; color: Theme.c("#00000000") }
                }
            }
        }

        // The floor under the line is polished: what stands on the line shows in it, fading out (gone while a case is off the shelf)
        ShaderEffectSource {
            id: floorMirror
            z: 2
            x: Math.max(0, stage.rowLeft - 30)
            y: stage.lineY + 2
            width: stage.width - x; height: 132
            sourceItem: stage
            sourceRect: Qt.rect(x, stage.lineY - height, width, height)
            textureSize: Qt.size(Math.max(64, Math.round(width * Math.min(win.k, 1.5))), Math.max(8, Math.round(height * Math.min(win.k, 1.5))))
            transform: Scale { yScale: -1; origin.y: floorMirror.height / 2 }
            opacity: win.selectedIndex >= 0 ? 0 : 1
            visible: opacity > 0 && !win.themed
            Behavior on opacity { NumberAnimation { duration: 300 } }
        }
        Rectangle {
            z: 2
            y: stage.lineY + 2
            width: stage.width; height: floorMirror.height + 1
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.c("#a6000000") }
                GradientStop { position: 0.45; color: Theme.c("#e6000000") }
                GradientStop { position: 1.0; color: Theme.c("#ff000000") }
            }
        }
        // The line, and a faint red glow from it downwards.
        Rectangle {
            z: 2
            y: stage.lineY + 2
            width: stage.width
            height: 1080 - stage.lineY
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.c("#24dc1f26") }
                GradientStop { position: 0.3; color: Theme.c("#0adc1f26") }
                GradientStop { position: 1.0; color: Theme.c("#00dc1f26") }
            }
        }
        Rectangle {   // the line's light on what is just above it
            z: 2
            y: stage.lineY - height
            width: stage.width; height: 26
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.c("#00dc1f26") }
                GradientStop { position: 1.0; color: Theme.c("#30dc1f26") }
            }
        }
        // Brighter under the case that is pointed at (or under Add Game): it slides along the line
        Item {
            id: spot
            z: 3
            readonly property bool on: win.hoverIndex >= 0 && win.selectedIndex < 0
            property real at: stage.rowLeft + 0.5 * stage.pitch
            readonly property real want: win.hoverIndex === win.count ? addButton.x + addButton.width / 2
                                       : stage.rowLeft + (win.slot(Math.max(0, win.hoverIndex)) + 0.5) * stage.pitch
            onWantChanged: if (win.hoverIndex >= 0) { if (opacity < 0.05) { slide.enabled = false; at = want; slide.enabled = true } else at = want }
            Behavior on at { id: slide; NumberAnimation { duration: 240; easing.type: Easing.OutCubic } }
            x: at; y: stage.lineY
            opacity: on ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 200 } }
            Rectangle { id: poolShape; width: stage.pitch * 0.9; height: 12; radius: 6; color: Theme.c("#ff2a37"); visible: false }
            MultiEffect {   // its glow on the floor
                source: poolShape
                x: -poolShape.width / 2; y: 3; width: poolShape.width; height: poolShape.height
                blurEnabled: true; blurMax: 48; blur: 1
                opacity: 0.85
            }
            Rectangle {   // the line itself, lit
                x: -stage.pitch * 0.5; y: -1; width: stage.pitch; height: 4; radius: 2
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: Theme.light ? Theme.a("#00b8141b") : "#00ffd9dc" }
                    GradientStop { position: 0.5; color: Theme.light ? Theme.a("#ffb8141b") : "#ffffd9dc" }
                    GradientStop { position: 1.0; color: Theme.light ? Theme.a("#00b8141b") : "#00ffd9dc" }
                }
            }
        }
        Rectangle {
            z: 3
            y: stage.lineY
            width: stage.width
            height: 2
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: Theme.c("#00ff2a37") }
                GradientStop { position: 0.12; color: Theme.c("#ffff2a37") }
                GradientStop { position: 0.88; color: Theme.c("#ffff2a37") }
                GradientStop { position: 1.0; color: Theme.c("#00ff2a37") }
            }
        }

        // The shown game's name, big, standing on the line to the left of the cases.
        Text {
            id: bigTitle
            z: 4
            x: 90
            width: stage.rowLeft - 90 - 70 * stage.shelfK
            height: 330 * stage.shelfK
            y: stage.lineY - 26 - height
            verticalAlignment: Text.AlignBottom
            text: stage.bgGame ? stage.bgGame.title : win.welcoming ? (win.welcomeDone ? qsTr("Welcome to Game Shelf") : welcome.title) : ""
            color: Theme.c("white")
            wrapMode: Text.WordWrap
            fontSizeMode: Text.Fit          // long names get smaller, never cut
            minimumPixelSize: 34
            lineHeight: 0.96
            font.family: "Noto Sans"
            font.pixelSize: Math.round(78 * stage.shelfK)
            font.weight: Font.Bold
            font.letterSpacing: -1.4
            opacity: win.selectedIndex >= 0 ? 0 : 1
            Behavior on opacity { NumberAnimation { duration: 300 } }
        }
        // Above the name: a dot in the game's own colour, and when it was last played
        Row {
            id: titleNote
            z: 4
            x: bigTitle.x + 3
            y: bigTitle.y + bigTitle.height - bigTitle.contentHeight - height - 12
            spacing: 12
            visible: !!stage.bgGame && opacity > 0
            opacity: bigTitle.opacity
            function words() {
                const s = backend.stats[stage.bgIndex]
                if (!s || !s.lastPlayed || !/\d/.test(s.lastPlayed)) return qsTr("Not played yet")
                const when = /^(Today|Yesterday),/.test(s.lastPlayed) ? s.lastPlayed.charAt(0).toLowerCase() + s.lastPlayed.slice(1) : s.lastPlayed
                return /\d/.test(s.playTime || "") ? qsTr("%1 played  ·  last %2").arg(s.playTime).arg(when) : qsTr("Last played %1").arg(when)
            }
            Rectangle {
                width: 10; height: 10; radius: 5; y: Math.round(21 * stage.shelfK * 0.72) - 5
                color: stage.bgGame ? stage.bgGame.accent : "transparent"
                Behavior on color { ColorAnimation { duration: 300 } }
            }
            Text {
                width: Math.max(60, bigTitle.width - 25); wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight; lineHeight: 1.15
                text: stage.bgGame ? titleNote.words() : ""
                color: Theme.c("#d0ffffff")
                font.family: "Noto Sans"; font.pixelSize: Math.round(21 * stage.shelfK); font.weight: Font.Bold
                font.capitalization: Font.AllUppercase; font.letterSpacing: 1.8
            }
        }

        // Games being got ready (an add's last step, or the catch-up): playable, but better after. Shown under the case on the
        // shelf and under the cartridge in the open case, where Play is (2026-12-03 re-test)
        property var prepAll: []
        Timer {
            interval: 2000; repeat: true; triggeredOnStart: true
            running: win.count > 0
            onTriggered: {
                const all = []
                for (let i = 0; i < win.count; i++) all.push(backend.preparing(i))
                stage.prepAll = all
            }
        }
        Repeater {
            model: win.count
            Column {
                required property int index
                readonly property var prep: stage.prepAll[index] || ({})
                z: 4
                visible: prep.percent !== undefined
                opacity: win.selectedIndex >= 0 ? 0 : 1
                Behavior on opacity { NumberAnimation { duration: 300 } }
                width: Math.max(stage.pitch, 150 * stage.shelfK)
                x: stage.rowLeft + (win.slot(index) + 0.5) * stage.pitch - width / 2
                y: stage.lineY + 14 * stage.shelfK
                spacing: 6 * stage.shelfK
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: qsTr("Getting ready %1%").arg(Math.floor(parent.prep.percent || 0))
                    color: Theme.c("white")
                    font.family: "Noto Sans"; font.pixelSize: Math.round(17 * stage.shelfK); font.weight: Font.Bold
                }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(parent.width, 120 * stage.shelfK); height: 4; radius: 2; color: Theme.c("#33ffffff")
                    Rectangle {
                        width: parent.width * Math.max(0, Math.min(1, (parent.parent.prep.percent || 0) / 100))
                        height: parent.height; radius: 2; color: Theme.c("#ff2a37")
                        Behavior on width { NumberAnimation { duration: 400 } }
                    }
                }
            }
        }

        // The welcome (an empty shelf): guided steps above the title (WelcomeSteps, 2026-12-03)
        WelcomeSteps {
            id: welcome
            z: 4
            visible: opacity > 0
            opacity: win.welcoming && !win.welcomeDone && win.selectedIndex < 0 ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 300 } }
            x: 90; y: 96
            // the last step's game covers use the stage up to the + (all of them in a row); the others read better narrow
            width: step === 5 ? Math.max(1000, addButton.x - x - 60) : 1000
            height: bigTitle.y + bigTitle.height - bigTitle.contentHeight - 36 - y
            canInstall: win.canInstall
            folderNote: win.folderNote
            folderNoteFailed: win.folderNoteFailed
            onOpenInstall: win.installVisible = true
            onChangeFolder: win.pickBuildsFolder()
            onChangeShelfFolder: win.pickShelfFolder(false)
            onChangeGameFiles: win.pickGameFiles()
            onAddFile: path => { win.pick(win.count); backend.identifyPackage(path) }
            onFinished: win.welcomeDone = true
        }

        Repeater {
            id: cases
            model: win.themed ? [] : backend.games
            GameCase {
                required property var modelData
                required property int index
                game: modelData
                gameIndex: index
                art: backend.arts[index] || ({})
                prep: stage.prepAll[index] || ({})
                onSavesRequested: if (!backend.busy) win.savesIndex = index
                onPicturesRequested: if (!backend.busy) win.artIndex = index
                onControlsRequested: win.openControls(true)
                onLanguageRequested: if (!backend.busy) { win.langGame = index; win.langVisible = true }
                stat: backend.stats[index]
                shelfScale: stage.caseH / caseH
                restTurn: stage.restTurn
                shelfX: stage.rowLeft + (win.slot(index) + 0.5) * stage.pitch
                shelfY: stage.lineY - stage.caseH / 2
                hovered: win.hoverIndex === index
                selected: win.selectedIndex === index
                busy: backend.busy && win.selectedIndex === index
                status: backend.status
                onHoverEntered: if (win.selectedIndex < 0 && !win.panelOpen) win.hoverIndex = index
                onHoverExited: if (win.selectedIndex < 0 && !win.panelOpen && win.hoverIndex === index) win.hoverIndex = -1
                onPicked: win.pick(index)
                onPlay: win.startGame(index)
                onSound: name => win.sound(name)
            }
        }

        // Add Game: a + past the rightmost case. The Add Game case itself only appears once picked: it comes up
        // from the button and opens like a game's case, with the add in its tray.
        Item {
            id: addButton
            z: 5
            readonly property bool lit: addMouse.containsMouse || win.hoverIndex === win.count
            x: stage.rowRight + 44 * stage.shelfK
            width: Math.round(132 * stage.shelfK)
            height: Math.round(stage.caseH * 0.82)
            y: stage.lineY - height - 3 - (lit ? 6 : 0)
            Behavior on y { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
            opacity: win.selectedIndex >= 0 ? 0 : 1
            Behavior on opacity { NumberAnimation { duration: 300 } }
            Rectangle {   // the empty place
                anchors.fill: parent
                radius: 9
                color: addButton.lit ? Theme.c("#38dc1f26") : Theme.c("#12ffffff")
                border.color: addButton.lit || beckonRing.on ? Theme.c("#ff5a63") : Theme.c("#59ffffff")
                border.width: 2
                Behavior on color { ColorAnimation { duration: 160 } }
                Behavior on border.color { ColorAnimation { duration: 160 } }
            }
            // first run, PC ready: a ring pulses out of the + (the next step)
            Rectangle {
                id: beckonRing
                readonly property bool on: win.welcoming && backend.setup.can_add === true && !addButton.lit && (win.welcomeDone || welcome.step === 5)
                anchors.centerIn: plus
                width: 76; height: 76; radius: 38
                color: "transparent"; border.color: Theme.c("#ff2a37"); border.width: 3
                opacity: 0
                SequentialAnimation on scale {
                    running: beckonRing.on; loops: Animation.Infinite
                    NumberAnimation { from: 1; to: 1.55; duration: 1500; easing.type: Easing.OutCubic }
                    PauseAnimation { duration: 500 }
                }
                SequentialAnimation on opacity {
                    running: beckonRing.on; loops: Animation.Infinite
                    NumberAnimation { from: 0.85; to: 0; duration: 1500; easing.type: Easing.OutCubic }
                    PauseAnimation { duration: 500 }
                }
                onOnChanged: if (!on) { opacity = 0; scale = 1 }
            }
            Item {
                id: plus
                anchors.horizontalCenter: parent.horizontalCenter
                y: parent.height * 0.5 - height / 2 - 16
                width: 40; height: 40
                scale: addButton.lit ? 1.1 : 1
                Behavior on scale { NumberAnimation { duration: 160 } }
                Rectangle { anchors.centerIn: parent; width: 34; height: 4; radius: 2; color: addButton.lit ? Theme.c("white") : Theme.c("#d0d0d4") }
                Rectangle { anchors.centerIn: parent; width: 4; height: 34; radius: 2; color: addButton.lit ? Theme.c("white") : Theme.c("#d0d0d4") }
            }
            Text {
                anchors.top: plus.bottom
                anchors.topMargin: 10
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Add Game")
                color: addButton.lit ? Theme.c("white") : Theme.c("#c4c4c8")
                font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.Bold
            }
            MouseArea {
                id: addMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered: if (win.selectedIndex < 0 && !win.panelOpen) win.hoverIndex = win.count
                onExited: if (win.selectedIndex < 0 && !win.panelOpen && win.hoverIndex === win.count) win.hoverIndex = -1
                onClicked: win.pick(win.count)
            }
        }
        GameCase {
            id: adderCase
            adder: true
            game: win.adderGame
            stat: null
            visible: lift > 0.001 || selected
            shelfScale: 0.18
            restTurn: 1
            shelfX: addButton.x + addButton.width / 2
            shelfY: stage.lineY - addButton.height / 2 - 3
            hovered: false
            selected: win.selectedIndex === win.count
            onPicked: win.pick(win.count)
            onAddFinished: win.putBack()
            onSound: name => win.sound(name)
        }

        // The room dims behind a case that is off the shelf.
        Rectangle {
            z: 90
            x: -2000; y: -2000
            width: stage.width + 4000
            height: stage.height + 4000
            color: Theme.c("#140d08")
            opacity: win.selectedIndex >= 0 ? 0.62 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 520; easing.type: Easing.InOutQuad } }
            MouseArea {
                anchors.fill: parent
                enabled: win.selectedIndex >= 0
                onClicked: win.putBack()
            }
        }
    }

    // A look in the shelf's place
    Component { id: layersLook; LookLayers { shell: win } }
    Component { id: dialLook; LookDial { shell: win } }
    Component { id: cleanLook; LookClean { shell: win } }
    Component { id: cinemaLook; LookCinema { shell: win } }
    Component { id: glassLook; LookGlass { shell: win } }
    Loader {
        id: lookView
        anchors.fill: parent
        sourceComponent: !win.themed ? null : win.look === "layers" ? layersLook : win.look === "dial" ? dialLook : win.look === "cinema" ? cinemaLook : win.look === "glass" ? glassLook : cleanLook
    }

    // Options, in the top right corner: how games are run (OptionsPanel).
    Rectangle {
        id: optionsButton
        z: 150
        anchors.top: parent.top; anchors.right: parent.right; anchors.margins: 22
        width: optRow.implicitWidth + 38; height: 44; radius: 22
        visible: !win.optionsVisible && !win.themed
        color: optMouse.containsMouse ? Theme.c("#26262a") : Theme.c("#141416")
        opacity: optMouse.containsMouse ? 0.97 : 0.85
        border.color: optMouse.containsMouse ? Theme.c("#3a3a40") : Theme.c("#2a2a2e"); border.width: 1
        Behavior on color { ColorAnimation { duration: 120 } }
        Row {
            id: optRow
            anchors.centerIn: parent
            spacing: 10
            LookIcon { name: "gear"; size: 21; color: Theme.c("#c8c8cc"); anchors.verticalCenter: parent.verticalCenter }
            Text { text: qsTr("Options"); color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold
                   anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { id: optMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: if (!backend.busy) win.optionsVisible = true }
    }
    // Something the games need to run has gone missing since the first run (a driver update, a removed package): said
    // left of Help, and opens This PC (SetupPanel). The first run shows the same checks on the stage instead.
    Rectangle {
        id: setupNotice
        z: 150
        anchors.top: parent.top; anchors.topMargin: win.themed ? 100 * win.k : 22   // (a look has its time and controllers up there)
        anchors.right: win.themed ? parent.right : shelfClock.visible ? shelfClock.left : helpButton.visible ? helpButton.left : optionsButton.left; anchors.rightMargin: win.themed ? 44 * win.k : shelfClock.visible ? 20 : 12
        visible: win.setupBroken && !win.panelOpen
        width: noticeRow.implicitWidth + 36; height: 48; radius: 24
        color: noticeMouse.containsMouse ? Theme.warn("#3a1418") : Theme.warn("#2a1014")
        border.color: Theme.c("#dc1f26"); border.width: 1
        Behavior on color { ColorAnimation { duration: 120 } }
        Row {
            id: noticeRow
            anchors.centerIn: parent
            spacing: 10
            Rectangle { width: 10; height: 10; radius: 5; color: Theme.warn("#ff4d58"); anchors.verticalCenter: parent.verticalCenter }
            Text { text: qsTr("Something the games need is missing"); color: Theme.c("#ffe8e3"); font.family: "Noto Sans"; font.pixelSize: 17
                   font.weight: Font.DemiBold; anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { id: noticeMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: win.setupVisible = true }
    }
    // Help, left of Options: for a first-time user (HelpPanel).
    Rectangle {
        id: helpButton
        z: 150
        anchors.top: parent.top; anchors.right: optionsButton.right; anchors.topMargin: 22
        anchors.rightMargin: optionsButton.visible ? optionsButton.width + 12 : 0
        width: helpRow.implicitWidth + 38; height: 44; radius: 22
        visible: !win.helpVisible && !win.optionsVisible && !win.themed
        color: helpMouse.containsMouse ? Theme.c("#26262a") : Theme.c("#141416")
        opacity: helpMouse.containsMouse ? 0.97 : 0.85
        border.color: helpMouse.containsMouse ? Theme.c("#3a3a40") : Theme.c("#2a2a2e"); border.width: 1
        Behavior on color { ColorAnimation { duration: 120 } }
        Row {
            id: helpRow
            anchors.centerIn: parent
            spacing: 10
            LookIcon { name: "help"; size: 21; color: Theme.c("#c8c8cc"); anchors.verticalCenter: parent.verticalCenter }
            Text { text: qsTr("Help"); color: Theme.c("#ececee"); font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold
                   anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { id: helpMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: win.helpVisible = true }
    }
    // The time, left of Help (Classic; a look has its own)
    LookStat {
        id: shelfClock
        z: 150
        base: QtObject { readonly property string family: "Noto Sans" }
        size: 17
        ink: Theme.c("#ececee")
        anchors.right: helpButton.left; anchors.rightMargin: 20
        anchors.verticalCenter: helpButton.verticalCenter
        visible: helpButton.visible && !win.welcoming
    }
    // What the buttons do, bottom right (Classic, on the bare shelf): each is a button too
    LookHints {
        id: shelfHints
        z: 150
        base: QtObject {
            readonly property string family: "Noto Sans"
            readonly property bool onAdd: win.hoverIndex === win.count
            readonly property var hints: [
                { cap: "<>", text: qsTr("Choose"), run: () => win.step(1) },
                { cap: win.padUsed ? "A" : "Enter", text: onAdd ? qsTr("Add a game") : qsTr("Open"), run: () => win.activate() },
                { cap: win.padUsed ? "+" : "O", text: qsTr("Options"), run: () => { if (!backend.busy) win.optionsVisible = true } },
                { cap: win.padUsed ? "−" : "H", text: qsTr("Help"), run: () => { win.helpVisible = true } }]
        }
        size: 20
        ink: Theme.c("white"); muted: Theme.c("#b9b9be")
        plate: Theme.c("#2c2c31"); plateInk: Theme.c("#f0f0f2")
        transformOrigin: Item.BottomRight
        scale: 0.8
        anchors.right: parent.right; anchors.rightMargin: 30
        anchors.bottom: parent.bottom; anchors.bottomMargin: 28
        visible: controllerBar.visible && !win.themed && parent.width - controllerBar.width - width * scale > 110
    }
    // The controllers, bottom left: who plays as which player, and Add controller (Bluetooth pairing).
    ControllerBar {
        id: controllerBar
        z: 150
        // Classic: bottom left. A look: in its top corner, beside the time
        onTop: win.themed
        readonly property real edge: win.look === "layers" || win.look === "cinema" || win.look === "glass" ? 66 : win.look === "dial" ? 56 : 64
        x: !win.themed ? 22 : win.look === "clean" ? edge * win.k : parent.width - edge * win.k - width
        y: !win.themed ? parent.height - 22 - height : (win.look === "clean" ? 70 : 56) * win.k - height / 2
        visible: !win.panelOpen && !win.welcoming && win.selectedIndex < 0 && !(win.themed && backend.busy)
        onAddClicked: if (!backend.busy) win.pairVisible = true
        onPlayersClicked: if (!backend.busy) win.playersVisible = true
        onTuneClicked: (seat) => { if (backend.busy) return; win.tuneGame = -1; win.tuneVisible = true; tunePanel.seat = seat }
        onBindsClicked: (seat) => win.openControls(false, "pad")
    }
    }   // home
    Connections {   // a controller took a new seat: the shelf keeps it, and every game gets it at launch (players=)
        target: controls
        function onSeatIdsChanged() { if (controls.seatIds !== (backend.options.players || "")) backend.setPlayers(controls.seatIds) }
        // a controller's battery got low: a note that goes away by itself (once per controller, until it was charged)
        function onBatteryLow(player, name, percent) {
            batteryNote.text = percent >= 0 ? qsTr("Player %1: %2 battery is low (%3%)").arg(player).arg(name).arg(percent)
                                            : qsTr("Player %1: %2 battery is low").arg(player).arg(name)
            batteryNote.shown = true
            batteryNoteTimer.restart()
        }
    }
    Rectangle {
        id: batteryNote
        property string text: ""
        property bool shown: false
        z: 400
        // Classic: top left, clear of the cases and the line (2027-01-01); a look: bottom middle, as before
        anchors.horizontalCenter: win.themed ? parent.horizontalCenter : undefined
        anchors.bottom: win.themed ? parent.bottom : undefined; anchors.bottomMargin: 96
        anchors.left: win.themed ? undefined : parent.left; anchors.leftMargin: 22
        anchors.top: win.themed ? undefined : parent.top; anchors.topMargin: 22
        width: batteryNoteRow.implicitWidth + 44; height: 46; radius: 23
        color: Theme.c("#141416"); border.color: Theme.c("#2a2a2e"); border.width: 1
        opacity: shown ? 0.97 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 180 } }
        Row {
            id: batteryNoteRow
            anchors.centerIn: parent
            spacing: 10
            BatteryIcon { level: 12; low: true; anchors.verticalCenter: parent.verticalCenter }
            Text { text: batteryNote.text; color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: 16
                   anchors.verticalCenter: parent.verticalCenter }
        }
        Timer { id: batteryNoteTimer; interval: 6000; onTriggered: batteryNote.shown = false }
    }
    Connections {   // the pause menu's Players page moved one (adopted at the game's exit)
        target: backend
        function onOptionsChanged() { controls.seatIds = backend.options.players || "" }
    }
    PairPanel {
        id: pairPanel
        z: 294
        anchors.fill: parent
        visible: win.pairVisible
        onClosed: win.pairVisible = false
    }
    PlayersPanel {
        id: playersPanel
        z: 293
        anchors.fill: parent
        visible: win.playersVisible
        onClosed: win.playersVisible = false
        onOpenPairing: { win.playersVisible = false; win.pairVisible = true }
    }
    AddPanel {
        id: addPanel
        z: 288
        anchors.fill: parent
        visible: win.addVisible
        onClosed: win.addVisible = false
    }
    AboutPanel {
        id: aboutPanel
        z: 288
        anchors.fill: parent
        visible: win.aboutIndex >= 0
        gameIndex: win.aboutIndex
        onClosed: win.aboutIndex = -1
    }
    ArtPanel {
        id: artPanel
        z: 292
        anchors.fill: parent
        visible: win.artIndex >= 0
        gameIndex: win.artIndex
        gameTitle: win.artIndex >= 0 && win.artIndex < backend.games.length ? backend.games[win.artIndex].title : ""
        onClosed: win.artIndex = -1
    }
    SavesPanel {
        id: savesPanel
        z: 291
        anchors.fill: parent
        visible: win.savesIndex >= 0
        gameIndex: win.savesIndex
        gameTitle: win.savesIndex >= 0 && win.savesIndex < backend.games.length ? backend.games[win.savesIndex].title : ""
        onClosed: win.savesIndex = -1
    }
    OptionsPanel {
        id: optionsPanel
        z: 290
        anchors.fill: parent
        visible: win.optionsVisible
        opacity: 1 - lookSwap.away; layer.enabled: lookSwap.away > 0
        lookComing: lookSwap.to
        onPickLook: (look) => { pointer.shown = false; lookSwap.change(look) }
        onClosed: win.optionsVisible = false
        onOpenControls: (kind) => win.openControls(false, kind)
        onOpenPairing: { win.optionsVisible = false; win.pairVisible = true }
        onOpenPlayers: { win.optionsVisible = false; win.playersVisible = true }
        onOpenTuning: { win.optionsVisible = false; win.tuneGame = -1; win.tuneVisible = true }
        onOpenLanguage: { win.optionsVisible = false; win.langGame = -1; win.langVisible = true }
        folderNote: win.folderNote
        folderNoteFailed: win.folderNoteFailed
        onChangeFolder: win.pickBuildsFolder()
        onMoveShelfFolder: win.pickShelfFolder(true)
        onChangeGameFiles: win.pickGameFiles()
    }
    LookSwap { id: lookSwap; z: 299; anchors.fill: parent; shell: win; home: home; view: lookView }
    ControlsPanel {
        id: controlsPanel
        z: 293
        anchors.fill: parent
        visible: win.controlsVisible
        gameIndex: win.controlsGame
        navTarget: win.navShown ? win.navItem : null
        onDone: win.controlsVisible = false
        onOpenTuning: { win.tuneGame = win.controlsGame; win.tuneVisible = true }
    }
    LanguagePanel {
        id: langPanel
        z: 295
        anchors.fill: parent
        visible: win.langVisible
        gameIndex: win.langGame
        onClosed: win.langVisible = false
    }
    TuningPanel {
        id: tunePanel
        z: 295
        anchors.fill: parent
        visible: win.tuneVisible
        gameIndex: win.tuneGame
        onClosed: win.tuneVisible = false
    }

    // A game that closed with an error: said quietly, with a way straight back in.
    Rectangle {
        id: crashBar
        z: 201
        visible: backend.crash && backend.crash.title !== undefined && !backend.busy
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 28
        width: Math.min(parent.width - 60, 760)
        height: crashCol.implicitHeight + 36
        radius: 12
        color: Theme.warn("#2a1712")
        border.color: Theme.warn("#dc1f26")
        border.width: 2
        Column {
            id: crashCol
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 18
            spacing: 8
            Text {
                width: parent.width; wrapMode: Text.WordWrap
                text: backend.crash.message || ""
                color: Theme.warn("#ffe8e3"); font.family: Theme.family; font.pixelSize: 19; font.weight: Font.Bold
            }
            Text {
                width: parent.width; wrapMode: Text.WordWrap
                text: (backend.crash.detail || "") + (backend.crash.saves ? "  " + qsTr("Your saves from before it started are kept.") : "")
                color: Theme.warn("#e8c9c2"); font.family: Theme.family; font.pixelSize: 15
            }
            Text {   // b17: what to try, for this kind of end
                visible: text !== ""
                width: parent.width; wrapMode: Text.WordWrap
                text: backend.crash.advice || ""
                color: Theme.warn("#ffe8e3"); font.family: Theme.family; font.pixelSize: 15; font.weight: Font.DemiBold
            }
            Text {
                width: parent.width; wrapMode: Text.WrapAnywhere
                text: backend.crash.log ? qsTr("Log: %1").arg(backend.crash.log) : ""
                color: Theme.warn("#a88f88"); font.family: Theme.family; font.pixelSize: 13
            }
            Row {
                spacing: 12
                Button { text: qsTr("Start again"); highlighted: true; onClicked: backend.startAgain() }
                // b17: the run's report as plain text (home folder, user and host names taken out), for a bug report
                Button {
                    id: copyDiag
                    property string note: ""
                    text: note !== "" ? note : qsTr("Copy diagnostics")
                    flat: true; Material.foreground: Theme.warn("#ffe8e3")
                    onClicked: { const why = backend.copyDiagnostics(); note = why !== "" ? why : qsTr("Copied: paste it into your report on GitHub") }
                    Connections { target: backend; function onStateChanged() { if (backend.busy) copyDiag.note = "" } }
                }
                Button { text: qsTr("Close"); flat: true; Material.foreground: Theme.warn("#ffe8e3"); onClicked: backend.clearCrash() }
            }
        }
    }

    // Problems are said in the window, not swallowed.
    Rectangle {
        id: errorBar
        z: 200
        visible: backend.error !== ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 28
        width: Math.min(parent.width - 60, errorText.implicitWidth + 120)
        height: errorText.implicitHeight + 32
        radius: 10
        color: Theme.warn("#2a1712")
        border.color: Theme.warn("#dc1f26")
        border.width: 2
        Text {
            id: errorText
            anchors.left: parent.left
            anchors.right: closeError.left
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 22
            anchors.rightMargin: 10
            text: backend.error
            color: Theme.warn("#ffe8e3")
            wrapMode: Text.WordWrap
            font.family: Theme.family
            font.pixelSize: 16
        }
        ToolButton {
            id: closeError
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: "✕"
            Material.foreground: Theme.warn("#ffe8e3")
            onClicked: backend.clearError()
        }
    }

    // Help: first steps and every shortcut (the ? Help button, or ?, H, F1).
    HelpPanel {
        id: helpPanel
        z: 300
        anchors.fill: parent
        visible: win.helpVisible
        onClosed: win.helpVisible = false
        onOpenSetup: { win.helpVisible = false; win.setupVisible = true }
        onOpenPair: { win.helpVisible = false; win.pairVisible = true }
        onOpenControls: { win.helpVisible = false; win.openControls(false) }
        onOpenOptions: { win.helpVisible = false; if (!backend.busy) win.optionsVisible = true }
    }
    SetupPanel {
        id: setupPanel
        z: 301
        anchors.fill: parent
        visible: win.setupVisible
        onClosed: win.setupVisible = false
        canInstall: win.canInstall
        folderNote: win.folderNote
        folderNoteFailed: win.folderNoteFailed
        onChangeFolder: win.pickBuildsFolder()
        onChangeGameFiles: win.pickGameFiles()
        onOpenInstall: win.installVisible = true
    }
    InstallDialog {
        id: installDialog
        z: 310
        anchors.fill: parent
        visible: win.installVisible
        onClosed: win.installVisible = false
    }
    // Exit Game Shelf? Esc or the controller's B with nothing open (win.askExit). Yes quits; No, Esc / B again, the round
    // close button or a click outside go back to the shelf
    PanelFrame {
        id: exitDialog
        z: 320
        anchors.fill: parent
        visible: win.exitVisible
        title: qsTr("Exit Game Shelf?")
        maxWidth: 520
        onClosed: win.exitVisible = false
        Text {
            width: parent ? parent.width : 0; wrapMode: Text.WordWrap
            text: qsTr("A game that is being added keeps building after you exit.")
            color: Theme.c("#9a9aa2"); font.family: "Noto Sans"; font.pixelSize: 15
        }
        footer: [
            PanelButton { label: qsTr("Yes"); primary: true; onClicked: Qt.quit() },
            PanelButton { label: qsTr("No"); onClicked: win.exitVisible = false }
        ]
    }

    // The focus ring (b14): round what the controller or the arrow keys are on; the mouse moving hides it.
    Item {
        anchors.fill: parent
        z: 1000
        // The left stick's pointer (2026-12-06): Wayland lets no app move the real one, so this is drawn here and the window
        // gets the mouse moves and clicks a real mouse would make (Controls.pointerMove / pointerClick / pointerScroll).
        // Faster the further the stick is pushed; it hides after 4 s still, on the d-pad, or when the real mouse moves.
        Item {
            id: pointer
            property bool shown: false
            property real vx: 0
            property real vy: 0
            width: 0; height: 0   // a point: what is drawn sits round it
            x: win.width / 2; y: win.height / 2
            z: 2
            opacity: shown ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 160 } }
            function drive(sx, sy) {
                vx = sx; vy = sy
                if (sx !== 0 || sy !== 0) {
                    if (!shown) { shown = true; win.navShown = false; controls.pointerMove(win, x, y) }
                    if (!held) idle.restart()
                }
            }
            function click() { idle.restart(); pulse.restart(); controls.pointerClick(win, x, y) }
            // press and hold: A down presses where the pointer is, the stick then drags (a scroll bar's handle, a long page), A up lets go
            property bool held: false
            function press() { idle.stop(); pulse.restart(); held = true; controls.pointerPress(win, x, y) }
            function release() { if (!held) return; held = false; controls.pointerRelease(win, x, y); if (shown) idle.restart() }
            onShownChanged: if (!shown) release()
            function scroll(sy) {   // the right stick: the wheel, where the pointer is (else mid-window)
                const px = shown ? x : win.width / 2, py = shown ? y : win.height / 2
                controls.pointerScroll(win, px, py, -Math.round(sy * 36))
            }
            Timer { id: idle; interval: 4000; onTriggered: pointer.shown = false }
            FrameAnimation {
                running: pointer.vx !== 0 || pointer.vy !== 0
                onTriggered: {
                    const m = Math.min(1, Math.hypot(pointer.vx, pointer.vy))
                    if (m <= 0) return
                    // a curve: fine near the centre, across the window in about a second at full tilt
                    const speed = Math.pow(m, 1.8) * Math.max(800, win.width * 1.1) / m
                    pointer.x = Math.max(0, Math.min(win.width - 1, pointer.x + pointer.vx * speed * frameTime))
                    pointer.y = Math.max(0, Math.min(win.height - 1, pointer.y + pointer.vy * speed * frameTime))
                    controls.pointerMove(win, pointer.x, pointer.y)
                }
            }
            // a ring in the shelf's look: white with a dark edge (shows on dark panels and the cream page alike) round a red
            // dot; its centre is the pointer's point (0, 0). A click pulses it.
            Item {
                id: dot
                Rectangle { x: -15; y: -15; width: 30; height: 30; radius: 15; color: Theme.c("#40000000") }   // a soft shadow
                Rectangle { x: -13; y: -13; width: 26; height: 26; radius: 13; color: Theme.c("#26ffffff")
                            border.color: Theme.c("#e0101012"); border.width: 1.5 }
                Rectangle { x: -11.5; y: -11.5; width: 23; height: 23; radius: 11.5; color: "transparent"
                            border.color: Theme.c("white"); border.width: 2.5 }
                Rectangle { x: -3.5; y: -3.5; width: 7; height: 7; radius: 3.5; color: Theme.c("#dc1f26")
                            border.color: Theme.c("#80101012"); border.width: 1 }
                SequentialAnimation on scale {
                    id: pulse
                    running: false
                    NumberAnimation { to: 0.78; duration: 70; easing.type: Easing.OutQuad }
                    NumberAnimation { to: 1.0; duration: 160; easing.type: Easing.OutBack }
                }
            }
        }
        Rectangle {
            id: ring
            antialiasing: true
            readonly property Item shape: win.navItem ? win.navShape(win.navItem) : null
            visible: win.navShown && !win.swapping && !!win.navItem && win.navItem.visible && win.navItem.enabled
            color: "transparent"
            // white between two dark lines: shows on the dark panels and on the case's cream page alike
            // (the shelf's red already means "chosen")
            border.color: Theme.c("white"); border.width: 3
            Rectangle { anchors.fill: parent; anchors.margins: -2.5; radius: parent.radius + 2.5; color: "transparent"
                        border.color: Theme.c("#e0101012"); border.width: 2.5 }
            Rectangle { anchors.fill: parent; anchors.margins: 3; radius: Math.max(0, parent.radius - 3); color: "transparent"
                        border.color: Theme.c("#b0101012"); border.width: 1.5 }
            FrameAnimation {
                running: ring.visible
                onTriggered: {
                    const r = win.navRect(win.navItem), k = ring.shape && ring.shape.width > 0 && !(win.navItem && win.navItem.padTilt) ? r.width / ring.shape.width : 1
                    const tilt = (win.navItem && win.navItem.padTilt) || 0, t = ring.shape   // on a slant (the Layers menu): the ring too
                    ring.rotation = tilt
                    if (tilt && t) { const c = t.mapToItem(win.contentItem, t.width / 2, t.height / 2); r.x = c.x - t.width / 2; r.y = c.y - t.height / 2; r.width = t.width; r.height = t.height }
                    ring.x = r.x - 5; ring.y = r.y - 5; ring.width = r.width + 10; ring.height = r.height + 10
                    ring.radius = ((ring.shape && ring.shape.radius) || 6) * k + 5
                }
            }
        }
    }
}
