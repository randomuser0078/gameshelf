import QtQuick

import GameShelfTheme
// Installing what this PC is missing, ONLY after the person says yes (2026-12-02). Lists each fixable need with the exact
// packages and the exact command, ticked for what is needed and unticked for nice-to-haves; Install runs it through the
// system's package manager (backend.installPackages: pkexec, so the system asks for the password). Then says how it went,
// with what the package manager printed, and the checks run again. Nothing here installs without the Install button.
PanelFrame {
    id: dlg
    readonly property var setup: backend.setup
    readonly property var inst: setup.installer || ({})
    readonly property string phase: backend.installing ? "installing" : (backend.installResult.message !== undefined ? "done" : "confirm")
    // the needs that installing can fix: one row each
    readonly property var needs: (setup.checks || []).filter(c => c.state !== "ok" && (c.packages || []).length > 0)
    property var picked: ({})   // id -> ticked
    property string refused: ""
    readonly property var chosen: {
        let out = []
        for (const c of needs)
            if (picked[c.id] !== undefined ? picked[c.id] : c.state === "missing")
                for (const p of c.packages)
                    if (out.indexOf(p) < 0) out.push(p)
        return out
    }
    readonly property string managerName: ({ apt: "apt", pacman: "pacman", dnf: "dnf", zypper: "zypper" })[inst.manager] || ""

    title: phase === "confirm" ? qsTr("Install what's missing?") : phase === "installing" ? qsTr("Installing…") : qsTr("Install")
    subtitle: phase === "confirm"
              ? qsTr("Game Shelf can ask your system's package manager (%1) to install these from your distribution. Nothing is installed unless you press Install, and your system will ask for your password.").arg(managerName)
              : phase === "installing" ? qsTr("Your system is asking for your password, then %1 installs the packages. This can take a few minutes.").arg(managerName)
              : ""
    maxWidth: 820
    icon: "bolt"

    onVisibleChanged: if (visible) { picked = ({}); refused = ""; if (!backend.installing) backend.clearInstallResult() }

    // ---- confirm: what, and the exact command ----
    Repeater {
        model: dlg.phase === "confirm" ? dlg.needs : []
        Rectangle {
            id: row
            required property var modelData
            readonly property bool on: dlg.picked[modelData.id] !== undefined ? dlg.picked[modelData.id] : modelData.state === "missing"
            width: parent ? parent.width : 0
            height: rowCol.implicitHeight + 28
            radius: 12
            color: rowMouse.containsMouse ? Theme.c("#1d1d21") : Theme.c("#19191c")
            border.color: on ? Theme.c("#dc1f26") : Theme.c("#2a2a2e"); border.width: on ? 2 : 1
            Rectangle {   // the tick box
                x: 18; y: 16; width: 22; height: 22; radius: 6
                color: row.on ? Theme.c("#dc1f26") : "transparent"
                border.color: row.on ? Theme.c("#dc1f26") : Theme.c("#5e5e66"); border.width: 2
                Canvas {
                    anchors.fill: parent
                    visible: row.on
                    onPaint: { const c = getContext("2d"); c.reset(); c.strokeStyle = "white"; c.lineWidth = 2.4; c.lineCap = "round"
                               c.lineJoin = "round"; c.beginPath(); c.moveTo(6, 11.5); c.lineTo(9.5, 15); c.lineTo(16, 7.5); c.stroke() }
                }
            }
            Column {
                id: rowCol
                x: 56; y: 14; width: parent.width - 74
                spacing: 4
                Text {
                    width: parent.width; wrapMode: Text.WordWrap; textFormat: Text.StyledText
                    text: "<b>" + row.modelData.title + "</b>&nbsp;&nbsp;<font color=\"" + Theme.hex("#8a8a92") + "\">"
                          + (row.modelData.state === "missing" ? qsTr("needed") : qsTr("nice to have")) + "</font>"
                    color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16)
                }
                Text {
                    width: parent.width; wrapMode: Text.WordWrap
                    text: qsTr("Packages: %1").arg(row.modelData.packages.join(", "))
                    color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: Theme.px(14)
                }
            }
            MouseArea {
                id: rowMouse
                anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                onClicked: { let p = Object.assign({}, dlg.picked); p[row.modelData.id] = !row.on; dlg.picked = p }
            }
        }
    }
    PanelHeading {
        visible: dlg.phase === "confirm"
        text: qsTr("THE COMMAND")
        detail: qsTr("This is exactly what will run, as you would type it yourself:")
    }
    Rectangle {
        visible: dlg.phase === "confirm"
        width: parent ? parent.width : 0
        height: cmd.implicitHeight + 24
        radius: 10; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
        TextEdit {
            id: cmd
            x: 16; y: 12; width: parent.width - 32
            readOnly: true; selectByMouse: true; wrapMode: TextEdit.WrapAnywhere
            text: dlg.chosen.length ? (dlg.inst.display || "") + " " + dlg.chosen.join(" ") : qsTr("(nothing ticked)")
            color: dlg.chosen.length ? Theme.c("#ececee") : Theme.c("#6e6e76")
            selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
            font.family: "JetBrains Mono, DejaVu Sans Mono, monospace"; font.pixelSize: 14
        }
    }
    PanelNote { visible: dlg.refused !== ""; text: dlg.refused; failed: true }

    // ---- installing ----
    Row {
        visible: dlg.phase === "installing"
        spacing: 14
        SetupMark { state_: "checking"; anchors.verticalCenter: parent.verticalCenter }
        Text { text: qsTr("Installing %1…").arg(dlg.chosen.join(", ")); color: Theme.c("#ececee"); font.family: Theme.family; font.pixelSize: Theme.px(16)
               anchors.verticalCenter: parent.verticalCenter }
    }

    // ---- done: how it went, and what the package manager said ----
    PanelNote {
        visible: dlg.phase === "done"
        text: backend.installResult.message || ""
        failed: !backend.installResult.ok
    }
    Text {
        visible: dlg.phase === "done" && backend.installResult.ok === true
        width: parent ? parent.width : 0; wrapMode: Text.WordWrap
        text: backend.checkingSetup ? qsTr("Checking this PC again…") : qsTr("This PC was checked again: the list behind this window is up to date.")
        color: Theme.c("#9a9aa2"); font.family: Theme.family; font.pixelSize: Theme.px(14)
    }
    PanelHeading {
        visible: dlg.phase === "done" && (backend.installResult.output || "") !== ""
        text: qsTr("WHAT THE PACKAGE MANAGER SAID")
    }
    Rectangle {
        visible: dlg.phase === "done" && (backend.installResult.output || "") !== ""
        width: parent ? parent.width : 0
        height: Math.min(out.implicitHeight + 24, 260)
        radius: 10; color: Theme.c("#0d0d0f"); border.color: Theme.c("#2a2a2e"); border.width: 1
        clip: true
        Flickable {
            id: outFlick
            anchors.fill: parent; anchors.margins: 12
            contentHeight: out.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            onContentHeightChanged: contentY = Math.max(0, contentHeight - height)   // the end is what matters
            TextEdit {
                id: out
                width: outFlick.width
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.WrapAnywhere
                text: (backend.installResult.output || "").trim()
                color: Theme.c("#b5b5bb"); selectionColor: Theme.c("#dc1f26"); selectedTextColor: Theme.written
                font.family: "JetBrains Mono, DejaVu Sans Mono, monospace"; font.pixelSize: 12
            }
        }
    }

    footer: [
        PanelButton {
            visible: dlg.phase === "confirm"
            label: qsTr("Install"); primary: true; enabled_: dlg.chosen.length > 0
            onClicked: dlg.refused = backend.installPackages(dlg.chosen)
        },
        PanelButton {
            visible: dlg.phase !== "installing"
            label: dlg.phase === "confirm" ? qsTr("Cancel") : qsTr("Close")
            primary: dlg.phase === "done"
            onClicked: dlg.closed()
        },
        Text {
            visible: dlg.phase === "installing"
            text: qsTr("Keep Game Shelf open until it finishes.")
            color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(14)
        }
    ]
}
