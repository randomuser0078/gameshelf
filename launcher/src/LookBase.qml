import QtQuick
import GameShelfTheme

// What every look of the home screen shares (2026-12-31): the list of games and Add a game, which one is chosen, what can be done with
// it, the names, colours and moving. The other Look*.qml files only draw it. shell is Main.qml's window.
// Things are placed on the 1920 x 1080 stage, in the window's middle; a window of another shape sees more of it (eL, eR, eT, eB are its edges).
Item {
    id: base
    property var shell
    property string family: "Noto Sans"
    property bool actionsInRow: false      // Layers: left and right walk the actions at once; the others open them first (inside)
    property bool actionsAcross: false     // Cinema: once open (inside), they stand side by side: left and right walk them, up and down go on
    default property alias content: stage.data
    anchors.fill: parent

    readonly property real k: shell.k
    readonly property real vw: width / k
    readonly property real vh: height / k
    readonly property real eL: 960 - vw / 2
    readonly property real eR: 960 + vw / 2
    readonly property real eT: 540 - vh / 2
    readonly property real eB: 540 + vh / 2
    readonly property bool light: Theme.light
    readonly property real padW: shell.padBarW / k + 26      // the room the controllers take in the corner, beside the time

    // ---- the list: the games in the shelf's order, then Add a game (its number is the number of games). From nine on it goes round
    readonly property int games: backend.games.length
    readonly property int count: games + 1
    readonly property bool wraps: count >= 9
    property var entries: []
    property int turn: 0            // the chosen place; goes on past the ends when the list goes round
    property real pos: turn         // where the list is on its way there
    property bool still: true
    Behavior on pos { enabled: !base.still; NumberAnimation { duration: base.posTime; easing.type: Easing.OutCubic } }
    property int posTime: 420
    // the look was just chosen (LookSwap): the list rolls in from the next place; ready: the chosen game's picture is loaded
    property bool rolls: !fades      // (Cinema and Glass stand still: the whole screen would roll)
    function arrive() {
        wake()
        if (!rolls) return
        still = true; pos = turn + (wraps || turn + 1 < count ? 1 : -1)
        posTime = 1000; still = false
        pos = Qt.binding(() => base.turn)
        arrived.start()
    }
    Timer { id: arrived; interval: 1000; onTriggered: base.posTime = 420 }
    property size shotSize: Qt.size(1920, 0)      // as the look asks for its pictures
    readonly property bool ready: first.status !== Image.Loading
    Image { id: first; visible: false; asynchronous: true; sourceSize: base.shotSize; fillMode: Image.PreserveAspectCrop; source: base.shell.swapping ? base.shot(base.sel) : "" }
    readonly property int sel: entries.length === count ? entries[mod(turn)] : 0
    readonly property bool onAdd: sel >= games
    function mod(i) { return ((i % count) + count) % count }
    function order() {   // (Main.qml's order: it changes only while no game runs) the chosen game stays chosen
        const o = []
        for (let s = 0; s < games; s++) o.push(shell.at(s))
        o.push(games)
        still = true
        entries = o
        const at = shell.lookGame < 0 ? 0 : Math.max(0, o.indexOf(Math.min(shell.lookGame, games)))
        turn = at
        pos = Qt.binding(() => base.turn)
        still = false
        shell.lookGame = entries[mod(turn)]   // (the first game is chosen without a move)
    }
    Component.onCompleted: order()
    Connections { target: shell; function onOrderChanged() { base.order() } }
    onGamesChanged: Qt.callLater(order)
    onSelChanged: { if (entries.length === count) shell.lookGame = sel; act = 0; inside = false }
    // how far from the chosen place a game stands (0 = there)
    function off(i) {
        const s = entries.indexOf(i)
        if (s < 0) return 99
        let o = s - pos
        if (wraps) o -= Math.round(o / count) * count
        return o
    }

    // ---- what can be done with the chosen game
    property bool inside: false
    property int act: 0
    readonly property var actions: actionsFor(sel)
    function shelfMode() {   // what Options' display mode comes to, in words
        const m = backend.options.mode
        return m === "docked" ? qsTr("Docked") : m === "handheld" ? qsTr("Handheld") : qsTr("Automatic")
    }
    function actionsFor(i) {
        if (i >= games) return [{ id: "add", icon: "add", label: backend.adding ? qsTr("See how far it is") : qsTr("Choose a game file"), note: qsTr("Game Shelf does the rest") }]
        const forced = backend.gameForcedModes[i] || "", mine = backend.gameModes[i] || ""
        const own = backend.gameLanguage(i)
        return [
            { id: "play", icon: "play", label: qsTr("Play"), note: meta(i) },
            { id: "saves", icon: "save", label: qsTr("Earlier saves"), note: qsTr("Go back to an older save") },
            { id: "controls", icon: "pad", label: qsTr("Controls"), note: backend.gameOwnControls[i] ? qsTr("This game has its own") : qsTr("The same as every game's") },
            { id: "pictures", icon: "pic", label: qsTr("Pictures"), note: qsTr("Cover, background and label") },
            { id: "language", icon: "globe", label: qsTr("Language"), note: own !== "" ? qsTr("This game has its own") : qsTr("The same as every game's") },
            { id: "display", icon: (forced || mine) === "handheld" ? "hand" : "tv",
              label: forced === "docked" || (!forced && mine === "docked") ? qsTr("Docked mode") : (forced || mine) === "handheld" ? qsTr("Handheld mode") : qsTr("Display mode"),
              note: forced !== "" ? qsTr("This game must run this way") : mine === "docked" ? qsTr("Sharpest picture, the most work for the graphics chip")
                  : mine === "handheld" ? qsTr("Lighter, for when docked runs slowly") : qsTr("As in Options: %1").arg(shelfMode()) },
            { id: "about", icon: "info", label: qsTr("About this game"), note: qsTr("What it is, its test run, the app launcher") }
        ]
    }
    function perform(id) {
        if (backend.busy) return
        if (id === "add") shell.addVisible = true
        else if (id === "play") shell.startGame(sel)
        else if (id === "saves") shell.openSaves()
        else if (id === "controls") shell.openControls(true)
        else if (id === "pictures") shell.openPictures()
        else if (id === "language") { shell.langGame = sel; shell.langVisible = true }
        else if (id === "about") shell.aboutIndex = sel
        else if (id === "display" && !(backend.gameForcedModes[sel] || "")) {
            const m = backend.gameModes[sel] || ""
            shell.sound("hover")
            backend.setGameMode(sel, m === "" ? "docked" : m === "docked" ? "handheld" : "")
        }
    }

    // Cinema and Glass: awake is 1 while someone is choosing and goes to 0 a little after the last move
    property bool fades: false
    property real awake: !fades || resting.running ? 1 : 0
    Behavior on awake { enabled: base.fades; NumberAnimation { duration: base.awake > 0.5 ? 600 : 180; easing.type: Easing.InOutQuad } }
    Timer { id: resting; interval: 2600; running: base.fades }
    function wake() { if (fades) resting.restart() }
    HoverHandler { enabled: base.fades; onPointChanged: base.wake() }

    // ---- moving (the arrow keys, the controller, the wheel; Main.qml's navGo, activate and back)
    function move(d) {
        if (backend.busy) return
        wake()
        if (inside) { const a = Math.max(0, Math.min(actions.length - 1, act + d)); if (a !== act) { act = a; shell.sound("hover") } return }
        const t = wraps ? turn + d : Math.max(0, Math.min(count - 1, turn + d))
        if (t !== turn) { turn = t; shell.sound("hover") }
    }
    function go(dir) {
        if (backend.busy) return
        wake()
        if (inside && actionsAcross) {
            const a = act + (dir === "left" ? -1 : 1)
            if (dir === "up" || dir === "down") { inside = false; move(dir === "up" ? -1 : 1) }
            else if (a < 0) leave()
            else if (a < actions.length) { act = a; shell.sound("hover") }
            return
        }
        if (dir === "up" || dir === "down") move(dir === "up" ? -1 : 1)
        else if (actionsInRow) { const a = Math.max(0, Math.min(actions.length - 1, act + (dir === "left" ? -1 : 1))); if (a !== act) { act = a; shell.sound("hover") } }
        else if (dir === "right" && !inside && !onAdd) { act = 0; inside = true; shell.sound("open") }
        else if (dir === "left" && inside) { inside = false; shell.sound("close") }
    }
    function enter() { perform(inside || actionsInRow ? actions[act].id : actions[0].id) }
    function leave() {   // Esc / B: false when there is nothing to step back from
        if (inside) { inside = false; shell.sound("close"); return true }
        if (actionsInRow && act > 0) { act = 0; return true }
        return false
    }
    function choose(i) {   // a click on a game: the nearest way round
        if (backend.busy) return
        inside = false
        wake()
        turn = turn + Math.round(off(i) + pos - turn)
        shell.sound("hover")
    }
    function show(i) { const s = entries.indexOf(i); if (s >= 0) turn = s }
    WheelHandler {
        property real sum: 0
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: (e) => {
            sum += e.angleDelta.y
            while (Math.abs(sum) >= 120) { base.move(sum > 0 ? -1 : 1); sum -= sum > 0 ? 120 : -120 }
        }
    }

    // ---- words
    function part(i, which) {   // a piece of the title as the title writes it (games.json has the pieces in capitals)
        const g = backend.games[i], p = g[which] || ""
        const at = g.title.toLowerCase().indexOf(p.toLowerCase())
        return at >= 0 ? g.title.substr(at, p.length) : p
    }
    function name(i) {
        if (i >= games) return qsTr("Add a game")
        const t = backend.games[i].title
        return t.length > 24 && backend.games[i].spineTitle ? part(i, "spineTitle") : t
    }
    function percent(i) { const p = i < games ? (shell.prepAll[i] || {}).percent : undefined; return p === undefined ? -1 : Math.floor(p) }
    function meta(i) {
        if (i >= games) {
            const st = backend.addStatus
            return backend.adding ? qsTr("Building %1, %2%").arg(st && st.title ? st.title : qsTr("a game")).arg(Math.floor(st && st.percent ? st.percent : 0))
                                  : qsTr("From your own game file")
        }
        const s = backend.stats[i], pc = percent(i)
        if (pc >= 0) return qsTr("Getting ready, %1%. You can play, but waiting is best.").arg(pc)
        if (!s || !s.lastPlayed || !/\d/.test(s.lastPlayed)) return qsTr("Not played yet")   // ("Never")
        const when = /^(Today|Yesterday),/.test(s.lastPlayed) ? s.lastPlayed.charAt(0).toLowerCase() + s.lastPlayed.slice(1) : s.lastPlayed
        return /\d/.test(s.playTime || "") ? qsTr("%1 played, last %2").arg(s.playTime).arg(when) : qsTr("Last played %1").arg(when)
    }
    function shot(i) { const a = i < games ? backend.arts[i] : null; return a ? a.screenshot || a.cover || "" : "" }

    // ---- colours: the game's own and its deep one (library.cpp deepColour)
    function accentOf(i) { return i < games ? backend.games[i].accent : "#d9dbe0" }
    function deepOf(i) { return i < games ? backend.games[i].deep : "#2b2e36" }
    function lum(x) { const c = Qt.color(x); return 0.3 * c.r + 0.59 * c.g + 0.11 * c.b }
    function mix(a, b, t) { const p = Qt.color(a), q = Qt.color(b); return Qt.rgba(p.r + (q.r - p.r) * t, p.g + (q.g - p.g) * t, p.b + (q.b - p.b) * t, p.a + (q.a - p.a) * t) }
    function fade(c, a) { const p = Qt.color(c); return Qt.rgba(p.r, p.g, p.b, a) }
    property color accent: accentOf(sel)
    property color deep: deepOf(sel)
    Behavior on accent { ColorAnimation { duration: 380 } }
    Behavior on deep { ColorAnimation { duration: 380 } }
    readonly property color accentInk: Theme.over(accent)

    // ---- a game starts: the look opens onto its picture, until the game's own window takes the screen
    property real launch: backend.busy ? 1 : 0
    Behavior on launch { NumberAnimation { duration: 520; easing.type: Easing.InOutCubic } }

    // the button hints, and what a click on one does
    readonly property bool pad: shell.padUsed
    readonly property var hints: inside
        ? [{ cap: pad ? "A" : "Enter", text: qsTr("Choose"), run: () => enter() }, { cap: pad ? "B" : "Esc", text: qsTr("Back"), run: () => leave() }]
        : [{ cap: pad ? "A" : "Enter", text: onAdd ? qsTr("Open") : actionsInRow && act > 0 ? qsTr("Choose") : qsTr("Play"), run: () => enter() }]
          .concat(onAdd ? [] : [actionsInRow ? { cap: "<>", text: qsTr("More for this game"), run: () => go("right") } : { cap: ">", text: qsTr("This game's options"), run: () => go("right") }])
          .concat([{ cap: pad ? "+" : "O", text: qsTr("Options"), run: () => { if (!backend.busy) shell.optionsVisible = true } },
                   { cap: pad ? "−" : "H", text: qsTr("Help"), run: () => { shell.helpVisible = true } }])

    // (a click beside everything stays here)
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onClicked: (e) => { if (e.button === Qt.RightButton) base.leave() } }
    Item {
        id: stage
        width: 1920; height: 1080
        anchors.centerIn: parent
        scale: base.k
    }
    Column {   // while a game starts
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 90 * base.k
        opacity: Math.max(0, base.launch * 2 - 1)
        visible: opacity > 0
        Rectangle {
            width: startText.implicitWidth + 64 * base.k; height: 70 * base.k; radius: height / 2
            color: "#d90b0c0f"
            Text {
                id: startText
                anchors.centerIn: parent
                text: backend.status || qsTr("Starting…")
                color: "white"; font.family: base.family; font.pixelSize: Math.round(28 * base.k); font.weight: Font.Medium
            }
        }
    }
}
