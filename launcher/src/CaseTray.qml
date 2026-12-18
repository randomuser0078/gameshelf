import QtQuick
import GameShelfTheme
import QtQuick.Effects

// The right half of the open case: the red tray, with the game card in its
// slot; the card is the Play button.
Rectangle {
    id: tray
    property var game
    property var art: ({})
    property var prep: ({})      // {percent, detail} while the game is being got ready (shaders, textures)
    property bool busy: false
    property string status: ""
    property real reveal: 1
    property bool adder: false   // the Add Game case: its panel instead of the card
    property int gameIndex: -1   // b29: for its app launcher entry
    signal languageRequested()   // b31: the Language pill
    signal play()
    signal addFinished()
    function chooseFile() { if (adder) addPanel.choose() }

    width: 507
    height: 820
    color: "transparent"

    // The moulded tray: rim, hinge ridge, and the recess with the two teeth
    // that hold the card (rendered, tools/case-skin.py).
    Image {
        anchors.fill: parent
        source: "generated/case-tray.png"
        smooth: true
        mipmap: true
    }

    // Where the recess is in that picture; the card sits in it.
    Item {
        id: recess
        anchors.horizontalCenter: parent.horizontalCenter
        y: 120
        width: 340; height: 450
    }

    // The card, which is the Play button.
    AddGameTray {
        id: addPanel
        visible: tray.adder
        x: 30; y: 40
        width: parent.width - 60; height: parent.height - 120
        reveal: tray.reveal
        onFinished: tray.addFinished()
    }

    Item {
        id: card
        visible: !tray.adder
        width: 286; height: 410
        anchors.horizontalCenter: recess.horizontalCenter
        anchors.verticalCenter: recess.verticalCenter
        opacity: tray.reveal
        scale: mouse.pressed ? 0.96 : mouse.containsMouse ? 1.06 : 1.0
        Behavior on scale { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }

        // The card's shadow in the recess.
        Rectangle { id: cardShadowSource; anchors.fill: parent; radius: 26; color: "black"; visible: false }
        MultiEffect {
            source: cardShadowSource
            anchors.fill: cardShadowSource
            shadowEnabled: true
            shadowColor: "#c0000000"
            shadowBlur: 0.8
            shadowVerticalOffset: 10
            opacity: 0.6
        }

        // Glow under the card while the pointer is on it.
        Rectangle {
            id: glowSource
            anchors.fill: parent
            radius: 28
            color: "#ffffff"
            visible: false
        }
        MultiEffect {
            source: glowSource
            anchors.fill: glowSource
            blurEnabled: true
            blurMax: 48
            blur: 1.0
            opacity: mouse.containsMouse ? 0.35 : (pulse.value * 0.14)
            Behavior on opacity { NumberAnimation { duration: 160 } }
        }
        // A slow breathing glow, so the button invites a press.
        QtObject {
            id: pulse
            property real value: 0
            SequentialAnimation on value {
                loops: Animation.Infinite
                running: tray.reveal > 0.99 && !tray.busy
                NumberAnimation { from: 0.2; to: 1; duration: 1300; easing.type: Easing.InOutSine }
                NumberAnimation { from: 1; to: 0.2; duration: 1300; easing.type: Easing.InOutSine }
            }
        }

        // The game card (2026-12-02, after the official "Game Card" front views): a rounded body with a raised rim,
        // a small tab on the top edge, the label recessed in it (red header band with PLAY, the art, a black code
        // strip), and an arrow moulded below. Red body; grey for an original Switch title (switch1 below).
        // Grey only for a game marked "console": "switch1" in games.json. Not from the title ID: a Switch 2 Edition
        // keeps its Switch 1 ID (Pokemon Legends: Z-A, 0100F43008C44000) and is a Switch 2 game (2026-12-02)
        readonly property bool switch1: tray.game ? tray.game.console === "switch1" : false
        readonly property color bodyTop: switch1 ? "#55555a" : "#f2333b"
        readonly property color bodyBottom: switch1 ? "#3c3c40" : "#d81a24"
        readonly property color moulding: switch1 ? "#2a2a2d" : "#b3121b"   // the tab, the arrow, the label's edge

        Rectangle {
            id: body
            anchors.fill: parent
            radius: 26
            gradient: Gradient {
                GradientStop { position: 0.0; color: card.bodyTop }
                GradientStop { position: 1.0; color: card.bodyBottom }
            }
            border.color: Qt.darker(card.bodyBottom, 1.35)
            border.width: 2
            // The raised rim catches the light along its top.
            Rectangle {
                anchors.fill: parent; anchors.margins: 3; radius: 23
                color: "transparent"
                border.width: 2
                border.color: "#30ffffff"
            }
            Rectangle {
                anchors.fill: parent; anchors.margins: 4; radius: 22
                gradient: Gradient {
                    GradientStop { position: 0.0; color: "#26ffffff" }
                    GradientStop { position: 0.3; color: "#00ffffff" }
                }
            }

            // The tab on the top edge.
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                y: 12
                width: parent.width * 0.33; height: 9; radius: 4
                color: card.moulding
                Rectangle { anchors.fill: parent; anchors.topMargin: 5; radius: 4; color: "#18ffffff" }
            }

            // The recess the label sits in: a darker edge, as if the rim stood above it.
            Rectangle {
                id: well
                x: 17; y: 25
                width: parent.width - 34
                height: parent.height - 25 - 52
                radius: 12
                color: card.moulding
            }

            // The label.
            Rectangle {
                id: label
                x: well.x + 3; y: well.y + 3
                width: well.width - 6
                height: well.height - 5
                radius: 10
                color: "#efefef"
                clip: true

                // Red header band: PLAY in white (in place of a logo), or what it's doing while the game starts.
                Rectangle {
                    id: header
                    width: parent.width
                    height: Math.round(parent.height * 0.22)
                    color: Theme.a("#dc1f26")
                    Rectangle {   // the band's top edge, a touch lighter
                        width: parent.width; height: parent.height / 2
                        gradient: Gradient {
                            GradientStop { position: 0.0; color: "#22ffffff" }
                            GradientStop { position: 1.0; color: "#00ffffff" }
                        }
                    }
                    Row {
                        visible: !tray.busy
                        anchors.centerIn: parent
                        spacing: 9
                        Canvas {
                            width: 17; height: 20
                            anchors.verticalCenter: parent.verticalCenter
                            onPaint: {
                                const ctx = getContext("2d")
                                ctx.reset()
                                ctx.fillStyle = "#ffffff"
                                ctx.beginPath()
                                ctx.moveTo(1, 1); ctx.lineTo(16, 10); ctx.lineTo(1, 19)
                                ctx.closePath()
                                ctx.fill()
                            }
                        }
                        Text {
                            text: qsTr("PLAY")
                            color: "#ffffff"
                            font.family: "Noto Sans"
                            font.pixelSize: 30
                            font.weight: Font.Black
                            font.letterSpacing: 2
                        }
                    }
                    Text {   // while starting: what it's doing, in place of PLAY
                        visible: tray.busy
                        anchors.centerIn: parent
                        width: parent.width - 20
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: tray.status || qsTr("Starting…")
                        color: "#ffffff"
                        font.family: "Noto Sans"
                        font.pixelSize: 15
                        font.weight: Font.Bold
                    }
                }

                // The art: the label picture, else the box cover without its own red band at the top (14.8% of
                // every known-art cover; it carries the console's logo, and the card has its own band) or side frame.
                Item {
                    id: artArea
                    y: header.height
                    width: parent.width
                    height: parent.height - header.height
                    clip: true
                    Image {
                        id: labelArt
                        readonly property bool isCover: !(art && art.label)
                        source: art ? art.label || art.cover || "" : ""
                        sourceSize.width: 400
                        // a cover is also framed: about 1% light on its left and 5% red on its right; cut both off
                        width: isCover ? Math.ceil(parent.width / 0.94) : parent.width
                        x: isCover ? -Math.round(width * 0.011) : 0
                        // the cover at its own shape, moved up past the band; a label picture fills the area
                        height: isCover && implicitWidth > 0 ? Math.max(parent.height / 0.852, width * implicitHeight / implicitWidth) : parent.height
                        y: isCover ? -Math.round(height * 0.148) : 0
                        fillMode: Image.PreserveAspectCrop
                        verticalAlignment: Image.AlignTop
                        smooth: true
                        mipmap: true
                    }
                }
                Rectangle {   // the game's colour when it has no picture
                    anchors.fill: artArea
                    visible: labelArt.status !== Image.Ready
                    color: tray.game && tray.game.accent ? tray.game.accent : "#5b6b8c"
                    Text {
                        anchors.fill: parent; anchors.margins: 18
                        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                        wrapMode: Text.WordWrap; fontSizeMode: Text.Fit; minimumPixelSize: 14
                        text: tray.game ? tray.game.title : ""
                        color: "white"; font.family: "Noto Sans"; font.pixelSize: 30; font.weight: Font.Black
                    }
                }

            }

            // The arrow moulded below the label (which way the card goes in).
            Canvas {
                anchors.horizontalCenter: parent.horizontalCenter
                y: well.y + well.height + 13
                width: 46; height: 20
                property color fill: card.moulding
                onFillChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.reset()
                    ctx.fillStyle = fill
                    ctx.beginPath()
                    ctx.moveTo(0, 0); ctx.lineTo(46, 0); ctx.lineTo(23, 20)
                    ctx.closePath()
                    ctx.fill()
                }
            }
        }

        MouseArea {
            id: mouse
            property bool padDefault: true   // the ring starts on Play
            anchors.fill: parent
            hoverEnabled: true
            enabled: tray.reveal > 0.99 && !tray.busy
            cursorShape: Qt.PointingHandCursor
            onClicked: tray.play()
        }
    }

    // What stands under the cartridge is on the dark inside of the case, a drawn object that looks the same in both
    // appearances: its colours are the on-dark ones as written, never Theme.c (b49, 12-17: Light Mode made this text
    // dark on dark). Only the bar's fill follows the accent (Theme.a).
    // Under the cartridge, where Play is: the game is still being got ready (2026-12-03: "underneath the game cartridge").
    Column {
        id: prepNote
        readonly property bool on: !tray.adder && tray.prep && tray.prep.percent !== undefined
        visible: on
        anchors.horizontalCenter: parent.horizontalCenter
        // Just under the cartridge, but never into the Language / app launcher pills below
        // (12-12: the note ran behind them); the lower tooth ends near y 580.
        y: langPill.visible ? Math.max(recess.y + recess.height + 12, Math.min(recess.y + recess.height + 34, langPill.y - 14 - height))
                            : recess.y + recess.height + 34
        width: 420
        spacing: 5
        opacity: tray.reveal
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Getting ready · %1%").arg(Math.floor(tray.prep && tray.prep.percent ? tray.prep.percent : 0))
            color: "white"
            font.family: "Noto Sans"; font.pixelSize: 19; font.weight: Font.Bold
        }
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 260; height: 5; radius: 2.5; color: "#33ffffff"
            Rectangle {
                width: parent.width * Math.max(0, Math.min(1, (tray.prep && tray.prep.percent ? tray.prep.percent : 0) / 100))
                height: parent.height; radius: 2.5; color: Theme.a("#ff2a37")
                Behavior on width { NumberAnimation { duration: 400 } }
            }
        }
        // What it is doing, kept to one line (the pipelines line with its count and time left wrapped, 12-12)
        Text {
            visible: text !== ""
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: tray.prep && tray.prep.detail ? tray.prep.detail : ""
            color: "#c8c8cc"
            font.family: "Noto Sans"; font.pixelSize: 13
        }
        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: qsTr("You can play now, but until this is done the game can pause to load when you reach a new place. Waiting is best.")
            color: "#c8c8cc"
            font.family: "Noto Sans"; font.pixelSize: 14; lineHeight: 1.05
        }
    }

    // Key hints under the recess; while the note above shows there is no room for them
    // above the pills (Enter and Esc still work).
    Row {
        visible: !tray.adder && !(prepNote.on && langPill.visible)
        anchors.horizontalCenter: parent.horizontalCenter
        y: prepNote.on ? prepNote.y + prepNote.height + 22 : recess.y + recess.height + 50
        spacing: 22
        opacity: 0.9 * tray.reveal
        Repeater {
            model: [["Enter", qsTr("Play")], ["Esc", qsTr("Back to the shelf")]]
            Row {
                spacing: 8
                Rectangle {
                    width: Math.max(30, hk.implicitWidth + 14); height: 26; radius: 6
                    color: "#14ffffff"; border.color: "#55ffffff"; border.width: 1
                    anchors.verticalCenter: parent.verticalCenter
                    Text { id: hk; anchors.centerIn: parent; text: modelData[0]; color: "#d8d8dc"
                           font.family: "Noto Sans"; font.pixelSize: 12; font.weight: Font.Bold }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData[1]; color: "#b8b8bd"
                    font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.DemiBold
                }
            }
        }
    }

    // b31: the system language this game is told (its own, or the shelf's), opening LanguagePanel
    Rectangle {
        id: langPill
        visible: !tray.adder && tray.gameIndex >= 0
        readonly property var names: ({"ja": "日本語", "en-US": "English (US)", "en-GB": "English (UK)", "fr": "Français", "fr-CA": "Français (Canada)",
            "de": "Deutsch", "it": "Italiano", "es": "Español (España)", "es-419": "Español (Latinoamérica)", "nl": "Nederlands",
            "pt": "Português", "pt-BR": "Português (Brasil)", "ru": "Русский", "ko": "한국어", "zh-Hans": "简体中文", "zh-Hant": "繁體中文"})
        readonly property string own: tray.gameIndex >= 0 ? (backend.options, backend.gameLanguage(tray.gameIndex)) : ""
        readonly property string shelf: backend.options.language === "auto" || !backend.options.language ? (backend.options.desktopLanguage || "en-US") : backend.options.language
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: launcherToggle.top; anchors.bottomMargin: 12
        width: lpRow.implicitWidth + 28; height: 36; radius: 18
        opacity: 0.9 * tray.reveal
        color: lpMouse.containsMouse ? "#26ffffff" : "#14ffffff"
        border.color: lpMouse.containsMouse ? "#88ffffff" : "#44ffffff"; border.width: 1
        Row {
            id: lpRow
            anchors.centerIn: parent
            spacing: 8
            Text { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Language"); color: "#8a8a92"
                   font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.DemiBold }
            Text { anchors.verticalCenter: parent.verticalCenter
                   text: (langPill.names[langPill.own !== "" ? langPill.own : langPill.shelf] || "") + (langPill.own !== "" ? "" : qsTr(" (the shelf's)"))
                   color: "#d8d8dc"; font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.DemiBold }
        }
        MouseArea { id: lpMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: tray.languageRequested() }
    }

    // b29: this game in the desktop's app launcher (its own entry, starting it through Game Shelf), or out of it again
    Rectangle {
        id: launcherToggle
        visible: !tray.adder && tray.gameIndex >= 0
        property bool on: false
        function refresh() { on = tray.gameIndex >= 0 && backend.hasLauncher(tray.gameIndex) }
        Component.onCompleted: refresh()
        onVisibleChanged: if (visible) refresh()
        Connections { target: backend; function onLaunchersChanged() { launcherToggle.refresh() } }
        property string failed: ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 46
        width: ltRow.implicitWidth + 28; height: 36; radius: 18
        opacity: 0.9 * tray.reveal
        color: ltMouse.containsMouse ? "#26ffffff" : "#14ffffff"
        border.color: failed !== "" ? "#ff5a63" : ltMouse.containsMouse ? "#88ffffff" : "#44ffffff"; border.width: 1
        Row {
            id: ltRow
            anchors.centerIn: parent
            spacing: 8
            Text { anchors.verticalCenter: parent.verticalCenter; text: launcherToggle.on ? "✓" : "+"; color: launcherToggle.on ? "#3ccf7a" : "#d8d8dc"
                   font.family: "Noto Sans"; font.pixelSize: 16; font.weight: Font.Bold }
            Text { anchors.verticalCenter: parent.verticalCenter
                   text: launcherToggle.failed !== "" ? launcherToggle.failed
                         : launcherToggle.on ? qsTr("In your app launcher · remove") : qsTr("Add to app launcher")
                   color: "#c8c8cc"; font.family: "Noto Sans"; font.pixelSize: 14; font.weight: Font.DemiBold }
        }
        MouseArea {
            id: ltMouse
            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
            onClicked: {
                launcherToggle.failed = backend.setLauncher(tray.gameIndex, !launcherToggle.on)
                launcherToggle.refresh()
            }
        }
    }
}
