import QtQuick
import GameShelfTheme

// About a game, in a look (2026-12-31): what the Classic look writes inside the open case.
PanelFrame {
    id: panel
    property int gameIndex: -1
    readonly property bool on: gameIndex >= 0 && gameIndex < backend.games.length
    readonly property var game: on ? backend.games[gameIndex] : null
    readonly property var stat: on ? backend.stats[gameIndex] : null
    readonly property var need: on ? backend.gameNeedsGB[gameIndex] || ({}) : ({})
    readonly property var health: game && game.health && game.health.label ? game.health : null
    title: game ? game.title : ""
    menuName: qsTr("About this game"); menuHead: shortTitle(title)
    maxWidth: 820
    icon: "info"
    component Line: Text {
        width: parent ? parent.width : 0; wrapMode: Text.WordWrap
        color: Theme.c("#c8c8cc"); font.family: Theme.family; font.pixelSize: Theme.px(16); lineHeight: 1.25
    }
    Line { text: panel.game ? panel.game.description : ""; visible: text !== "" }
    PanelHeading { text: qsTr("PLAYED") }
    Line {
        readonly property bool ever: !!panel.stat && /\d/.test(panel.stat.lastPlayed || "")
        text: !ever ? qsTr("Not played yet") : /\d/.test(panel.stat.playTime || "") ? qsTr("%1 in all. Last played: %2.").arg(panel.stat.playTime).arg(panel.stat.lastPlayed)
                                                                                    : qsTr("Last played: %1.").arg(panel.stat.lastPlayed)
    }
    PanelHeading { text: qsTr("THIS PC"); visible: panel.health !== null || (panel.need.gb || 0) > 0 }
    Line { visible: panel.health !== null; text: panel.health ? qsTr("Test run: %1").arg(panel.health.label) : "" }
    Line {
        visible: (panel.need.gb || 0) > 0
        text: panel.need.chip ? qsTr("Integrated graphics: needs a %1 GB PC.").arg(panel.need.gb) : qsTr("Needs a PC with at least %1 GB of memory.").arg(panel.need.gb || 0)
        color: (backend.options.memoryGB || 0) > 0 && backend.options.memoryGB < (panel.need.gb || 0) ? Theme.warn("#ff5a63") : Theme.c("#c8c8cc")
    }
    PanelHeading { text: qsTr("APP LAUNCHER"); detail: qsTr("Its own entry in your desktop's app launcher, which starts it through Game Shelf.") }
    PanelButton {
        id: entry
        property bool there: false
        property string failed: ""
        function refresh() { there = panel.on && backend.hasLauncher(panel.gameIndex) }
        Connections { target: backend; function onLaunchersChanged() { entry.refresh() } }
        Connections { target: panel; function onGameIndexChanged() { entry.failed = ""; entry.refresh() } }
        label: failed !== "" ? failed : there ? qsTr("Remove from the app launcher") : qsTr("Add to the app launcher")
        onClicked: { failed = backend.setLauncher(panel.gameIndex, !there); refresh() }
    }
}
