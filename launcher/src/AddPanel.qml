import QtQuick

// Add a game in a look (2026-12-31): the Add Game case's tray (AddGameTray) in a panel of its own.
PanelFrame {
    id: panel
    title: qsTr("Add a game")
    subtitle: qsTr("A game you dumped from your own console becomes a native Linux game. The build takes 10 to 60 minutes and goes on if you close Game Shelf.")
    maxWidth: 760
    icon: "add"
    Rectangle {   // the tray is written for the case's dark inside, in both appearances
        width: parent ? parent.width : 0
        height: 700
        radius: 14
        color: "#16161a"
        AddGameTray { anchors.fill: parent; anchors.margins: 28; onFinished: panel.closed() }
    }
}
