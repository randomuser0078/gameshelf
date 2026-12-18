import QtQuick
import GameShelfTheme
import QtQuick.Effects

// The inside of the front cover once the case is open: a printed insert held by two clips. A picture header with the
// title, the description, play stats, this game's display mode and the Earlier saves / Pictures buttons.
Rectangle {
    id: inside
    property var game
    property var stat
    property int gameIndex: -1
    property var art: ({})
    signal savesRequested()
    signal picturesRequested()
    signal controlsRequested()
    property bool adder: false
    property real reveal: 1   // 0..1, fades the printing in as the cover lands
    width: 507
    height: 820
    color: "transparent"

    readonly property color ink: "#1f1b17"
    readonly property color inkSoft: "#5a5147"
    readonly property color inkFaint: "#968b7d"
    readonly property color line: "#e4dccd"
    readonly property color tile: "#f3eee5"
    readonly property color red: Theme.a("#dc1f26")
    readonly property color accent: game && game.accent ? game.accent : "#5b6b8c"
    readonly property bool isGame: !adder && gameIndex >= 0

    component Caption: Text {
        color: inside.inkFaint; font.family: "Noto Sans"; font.pixelSize: 12; font.weight: Font.Bold; font.letterSpacing: 2
    }
    // A small key cap, for the shortcut that does the same thing.
    component KeyCap: Rectangle {
        property alias label: capText.text
        width: Math.max(22, capText.implicitWidth + 12); height: 22; radius: 5
        color: "transparent"; border.color: "#cfc4b2"; border.width: 1.5
        Text { id: capText; anchors.centerIn: parent; color: inside.inkFaint
               font.family: "Noto Sans"; font.pixelSize: 11; font.weight: Font.Bold }
    }
    component ActionButton: Rectangle {
        id: ab
        property string text
        property string key
        signal clicked()
        height: 46; radius: 10
        color: abMouse.pressed ? "#ebe3d5" : abMouse.containsMouse ? "#f5f0e7" : "white"
        border.color: abMouse.containsMouse ? "#bfb29d" : "#ddd3c3"; border.width: 1.5
        Behavior on color { ColorAnimation { duration: 120 } }
        Text {
            anchors.left: parent.left; anchors.leftMargin: 16; anchors.verticalCenter: parent.verticalCenter
            anchors.right: abKey.left; anchors.rightMargin: 8
            elide: Text.ElideRight
            text: ab.text; color: inside.ink
            font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold
        }
        KeyCap { id: abKey; label: ab.key; anchors.right: parent.right; anchors.rightMargin: 12; anchors.verticalCenter: parent.verticalCenter }
        MouseArea { id: abMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: ab.clicked() }
    }

    // The moulded inside of the cover (rendered, tools/case-skin.py), turned
    // round so its hinge ridge is on the right, against the spine.
    Image {
        anchors.fill: parent
        source: "generated/case-inside.png"
        mirror: true
        smooth: true
        mipmap: true
    }

    // The insert's soft shadow on the plastic.
    Rectangle {
        id: paperShadowSource
        anchors.fill: paper
        radius: paper.radius
        color: "black"
        visible: false
    }
    MultiEffect {
        source: paperShadowSource
        anchors.fill: paperShadowSource
        shadowEnabled: true
        shadowColor: "#90000000"
        shadowBlur: 0.6
        shadowVerticalOffset: 4
        shadowHorizontalOffset: 0
        opacity: 0.55
    }

    Rectangle {
        id: paper
        anchors.fill: parent
        anchors.margins: 34
        radius: 8
        color: "#fdfbf7"
        clip: true

        // ---- Header: the game's picture (or its colour), darkened at the bottom under the title ----
        Item {
            id: hero
            width: parent.width
            height: 232
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.lighter(inside.accent, 1.15) }
                    GradientStop { position: 1.0; color: Qt.darker(inside.accent, 1.6) }
                }
            }
            Image {
                anchors.fill: parent
                source: inside.art && inside.art.screenshot ? inside.art.screenshot : ""
                sourceSize.width: 900
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                smooth: true
                mipmap: true
            }
            Item {   // Add Game: a big + where a game would have its picture
                visible: inside.adder
                anchors.right: parent.right; anchors.top: parent.top; anchors.rightMargin: 40; anchors.topMargin: 44
                width: 96; height: 96
                opacity: 0.35
                layer.enabled: true   // fade the + as one shape (no brighter square where the bars cross)
                Rectangle { anchors.centerIn: parent; width: 96; height: 16; radius: 8; color: "white" }
                Rectangle { anchors.centerIn: parent; width: 16; height: 96; radius: 8; color: "white" }
            }
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: "#00000000" }
                    GradientStop { position: 0.45; color: "#14000000" }
                    GradientStop { position: 1.0; color: "#d0000000" }
                }
            }
            Text {
                id: titleText
                anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                anchors.leftMargin: 24; anchors.rightMargin: 24; anchors.bottomMargin: 18
                height: 92
                verticalAlignment: Text.AlignBottom
                text: game ? game.title : ""
                color: "white"
                wrapMode: Text.WordWrap
                fontSizeMode: Text.Fit
                minimumPixelSize: 20
                font.family: "Noto Sans"
                font.pixelSize: 32
                font.weight: Font.Black
                lineHeight: 1.0
                opacity: inside.reveal
            }
        }
        // The game's colour, as a thin rule under the picture.
        Rectangle { id: accentRule; anchors.top: hero.bottom; width: parent.width; height: 5; color: inside.accent }

        Item {
            id: content
            anchors.top: accentRule.bottom
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.leftMargin: 24; anchors.rightMargin: 24; anchors.topMargin: 20; anchors.bottomMargin: 22
            opacity: inside.reveal

            Column {
                id: top
                width: parent.width
                spacing: 16

                // The last Add Game test run's verdict, as a small status pill.
                Rectangle {
                    id: healthPill
                    readonly property var h: game && game.health && game.health.label ? game.health : null
                    readonly property color tone: !h ? inside.inkFaint : h.verdict === "starts" ? "#2f8f4f" : h.verdict === "problems" ? "#b06a00" : "#b3000e"
                    visible: !inside.adder && h !== null
                    width: pillRow.implicitWidth + 22; height: 26; radius: 13
                    color: Qt.rgba(tone.r, tone.g, tone.b, 0.10)
                    Row {
                        id: pillRow
                        anchors.centerIn: parent
                        spacing: 7
                        Rectangle { width: 8; height: 8; radius: 4; color: healthPill.tone; anchors.verticalCenter: parent.verticalCenter }
                        Text {
                            text: healthPill.h ? qsTr("Test run: %1").arg(healthPill.h.label) : ""
                            color: healthPill.tone; font.family: "Noto Sans"; font.pixelSize: 13; font.weight: Font.Bold
                        }
                    }
                }

                Text {
                    id: blurb
                    width: parent.width
                    text: game ? game.description : ""
                    color: inside.inkSoft
                    wrapMode: Text.WordWrap
                    maximumLineCount: inside.adder ? 14 : 6
                    elide: Text.ElideRight
                    font.family: "Noto Sans"
                    font.pixelSize: 16
                    lineHeight: 1.3
                }

                // Play time and last played, as two quiet tiles.
                Row {
                    id: statsRow
                    visible: inside.isGame
                    width: parent.width
                    spacing: 10
                    Repeater {
                        model: [
                            { label: qsTr("PLAY TIME"), value: stat && stat.playTime ? stat.playTime : "—" },
                            { label: qsTr("LAST PLAYED"), value: stat && stat.lastPlayed ? stat.lastPlayed : qsTr("Never") }
                        ]
                        Rectangle {
                            width: (statsRow.width - statsRow.spacing) / 2
                            height: 66; radius: 10
                            color: inside.tile
                            Column {
                                anchors.left: parent.left; anchors.right: parent.right; anchors.leftMargin: 14; anchors.rightMargin: 10
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 3
                                Caption { text: modelData.label; font.pixelSize: 12 }
                                Text {
                                    width: parent.width
                                    text: modelData.value
                                    elide: Text.ElideRight
                                    color: inside.ink
                                    font.family: "Noto Sans"; font.pixelSize: 19; font.weight: Font.Bold
                                }
                            }
                        }
                    }
                }

                // This game's display mode: the shelf's (Options), or always docked / handheld. A segmented switch.
                Column {
                    id: modeRow
                    visible: inside.isGame
                    width: parent.width
                    spacing: 8
                    // a26: a game that must run in one mode (its .env, from the profile): the switch shows that mode, greyed, with a note on it
                    readonly property string forced: inside.gameIndex >= 0 && backend.gameForcedModes.length > inside.gameIndex ? backend.gameForcedModes[inside.gameIndex] : ""
                    readonly property string mine: forced !== "" ? forced : inside.gameIndex >= 0 && backend.gameModes.length > inside.gameIndex ? backend.gameModes[inside.gameIndex] : ""
                    readonly property string shelfMode: backend.options.mode === "docked" ? qsTr("docked") : backend.options.mode === "handheld" ? qsTr("handheld") : qsTr("automatic")
                    readonly property var choices: [{ v: "", t: qsTr("Shelf") }, { v: "docked", t: qsTr("Docked") }, { v: "handheld", t: qsTr("Handheld") }]
                    readonly property int chosenIndex: Math.max(0, choices.findIndex(c => c.v === mine))

                    // a26: a locked mode's note sits on the caption's line, in red (12-12)
                    Row {
                        width: parent.width
                        spacing: 12
                        Caption { id: modeCaption; text: qsTr("DISPLAY MODE") }
                        Text {
                            visible: modeRow.forced !== ""
                            anchors.baseline: modeCaption.baseline
                            width: parent.width - modeCaption.width - parent.spacing
                            elide: Text.ElideRight
                            text: modeRow.forced === "docked" ? qsTr("Must run docked to play")
                                                              : qsTr("Must run handheld to play")
                            color: inside.red
                            font.family: "Noto Sans"; font.pixelSize: 13; font.weight: Font.DemiBold
                        }
                    }
                    Rectangle {
                        id: segments
                        width: parent.width; height: 40; radius: 20
                        color: inside.tile
                        readonly property real segW: (width - 8) / 3
                        readonly property real dim: modeRow.forced !== "" ? 0.35 : 1   // a26: the choices greyed, not the note on them
                        Rectangle {   // the chosen segment, sliding between choices
                            x: 4 + modeRow.chosenIndex * segments.segW
                            y: 4
                            width: segments.segW; height: parent.height - 8; radius: 16
                            color: inside.red
                            opacity: segments.dim
                            Behavior on x { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
                        }
                        Row {
                            x: 4; y: 4
                            opacity: segments.dim
                            Repeater {
                                model: modeRow.choices
                                Item {
                                    required property var modelData
                                    required property int index
                                    width: segments.segW; height: segments.height - 8
                                    Text {
                                        anchors.centerIn: parent
                                        text: modelData.t
                                        color: index === modeRow.chosenIndex ? "white" : (segMouse.containsMouse ? inside.ink : inside.inkSoft)
                                        font.family: "Noto Sans"; font.pixelSize: 15; font.weight: Font.Bold
                                        Behavior on color { ColorAnimation { duration: 160 } }
                                    }
                                    MouseArea { id: segMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                                enabled: modeRow.forced === ""   // locked: no click, and the controller ring skips it
                                                onClicked: backend.setGameMode(inside.gameIndex, modelData.v) }
                                }
                            }
                        }
                    }
                    Text {
                        visible: modeRow.forced === "" && !memNote.short_   // a locked mode's note is on the caption line above; the red memory note takes this line's room
                        width: parent.width; wrapMode: Text.WordWrap
                        text: modeRow.mine === "" ? qsTr("Follows Options (now %1).").arg(modeRow.shelfMode)
                              : modeRow.mine === "docked" ? qsTr("Sharpest picture; the most work for the graphics chip.")
                              : qsTr("Lighter, for when docked runs slowly.")
                        color: inside.inkFaint
                        font.family: "Noto Sans"; font.pixelSize: 13
                    }
                }

                // 2026-12-14: a game that needs more memory than a 16 GB PC has says so (its .env, from the profile); red on a PC with less
                // one line when the PC has enough, two (in the mode hint's place) when it has not: the insert has no room for more (12-15 on-screen check)
                Text {
                    id: memNote
                    readonly property var said: inside.gameIndex >= 0 && backend.gameNeedsGB.length > inside.gameIndex ? backend.gameNeedsGB[inside.gameIndex] : ({})
                    readonly property int need: said.gb || 0
                    readonly property bool chip: said.chip === true   // only on the integrated graphics chip (2026-12-15)
                    readonly property int have: backend.options.memoryGB || 0
                    readonly property bool short_: have > 0 && have < need
                    visible: inside.isGame && need > 0
                    width: parent.width; wrapMode: Text.WordWrap
                    text: (chip ? qsTr("Integrated graphics: needs a %1 GB PC.").arg(need)
                                : qsTr("Needs a PC with at least %1 GB of memory.").arg(need))
                          + (short_ ? " " + qsTr("This PC has %1 GB.").arg(have) : "")
                    color: short_ ? inside.red : inside.inkFaint
                    font.family: "Noto Sans"; font.pixelSize: 13; font.weight: short_ ? Font.DemiBold : Font.Normal
                }

            }

            // This game's controls (b8: the shelf's, or its own set; opens the Controls panel for it), then Earlier saves
            // (SavesPanel) and Pictures (ArtPanel), opened by Main; at the bottom of the insert.
            ActionButton {
                visible: inside.isGame
                anchors.bottom: actions.top; anchors.bottomMargin: 10
                width: parent.width
                readonly property bool own: inside.gameIndex >= 0 && backend.gameOwnControls.length > inside.gameIndex
                                            && backend.gameOwnControls[inside.gameIndex] === true
                text: own ? qsTr("Controls: this game's own") : qsTr("Controls: the shelf's")
                key: "C"
                onClicked: inside.controlsRequested()
            }
            Row {
                id: actions
                visible: inside.isGame
                anchors.bottom: parent.bottom
                width: parent.width
                spacing: 10
                ActionButton { width: (actions.width - actions.spacing) / 2; text: qsTr("Earlier saves"); key: "S"; onClicked: inside.savesRequested() }
                ActionButton { width: (actions.width - actions.spacing) / 2; text: qsTr("Pictures"); key: "P"; onClicked: inside.picturesRequested() }
            }
        }
    }

    // Clips holding the insert, top and bottom.
    Repeater {
        model: [{ y: 22 }, { y: inside.height - 22 - 26 }]
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: modelData.y
            width: 96; height: 26
            radius: 8
            gradient: Gradient {   // graphite, like the inside of the case
                GradientStop { position: 0.0; color: "#4a4a4e" }
                GradientStop { position: 1.0; color: "#2a2a2d" }
            }
            border.color: "#151517"
            border.width: 1.5
            Rectangle {   // a little highlight along the top edge
                x: 8; y: 2; width: parent.width - 16; height: 2; radius: 1; color: "#40ffffff"
            }
        }
    }
}
