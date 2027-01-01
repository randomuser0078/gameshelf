import QtQuick

// This PC: the setup checks in a panel (Help's "Check this PC", or the red notice when something the games need to run
// has gone missing since). On an empty shelf the same list is the welcome on the stage instead (Main.qml).
PanelFrame {
    id: panel
    title: qsTr("This PC")
    subtitle: qsTr("What Game Shelf needs to run and add games, and what this PC has. Nothing is changed or downloaded here.")
    maxWidth: 860
    icon: "check"
    signal openInstall()
    signal changeFolder()
    signal changeGameFiles()
    property string folderNote: ""
    property bool folderNoteFailed: false
    property bool canInstall: false   // Main.qml: something installable is missing and the system can ask for the password

    readonly property var setup: backend.setup
    readonly property int missing: (setup.checks || []).filter(c => c.state === "missing").length + (setup.error !== undefined ? 1 : 0)

    onVisibleChanged: if (visible) {
        if (!backend.checkingSetup) backend.checkSetup()
        if (backend.packageFolder !== "") backend.scanPackages()
    }

    SetupList { id: list; width: parent.width; onChangeFolder: panel.changeFolder(); onChangeGameFiles: panel.changeGameFiles() }
    PanelNote { visible: panel.folderNote !== ""; text: panel.folderNote; failed: panel.folderNoteFailed }

    PanelNote {
        text: !list.done ? "" : panel.setup.ok ? (panel.setup.can_add ? qsTr("Everything the games need is here.")
                                                                        : qsTr("Your games can run. Adding a new game needs what is marked above."))
                                                : qsTr("Your games can't run until what is marked with a cross is fixed. Then press Check again.")
        failed: !panel.setup.ok
    }

    footer: [
        PanelButton { visible: panel.canInstall && list.done; label: qsTr("Install what's missing…"); primary: true
                      onClicked: panel.openInstall() },
        PanelButton { label: backend.checkingSetup ? qsTr("Checking…") : qsTr("Check again"); enabled_: !backend.checkingSetup
                      onClicked: backend.checkSetup() },
        PanelButton { label: qsTr("Close"); primary: !panel.canInstall; onClicked: panel.closed() }
    ]
}
