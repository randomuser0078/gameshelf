import QtQuick
import GameShelfTheme
import QtQuick.Effects

// One game case. On the shelf only its spine shows; hovered, it slides out a
// little; picked, it comes off the shelf to the middle of the room, turns to
// show its cover and opens like a book.
//
// The case is built at full size (cover 507x820, spine 144 deep) around the
// item's origin and scaled down to sit on the shelf. Four numbers drive every
// animation:
//   pull 0..1   slid out of the shelf (hover)
//   lift 0..1   on the shelf .. in the middle of the room
//   turn 0..1   spine facing us .. cover facing us
//   open 0..1   closed .. open flat
// The box is two faces hinged at a shared edge: the spine swings away as the
// cover swings in, so it reads as a box turning in perspective.
Item {
    id: box
    property var game
    property var stat
    property var art: ({})       // backend.arts[index]: {cover, screenshot, label}
    property var prep: ({})      // backend.preparing(index): {percent, detail} while it is being got ready
    property int gameIndex: -1   // its place on the shelf (backend.gameModes, setGameMode)
    signal savesRequested()
    signal picturesRequested()
    signal controlsRequested()
    signal languageRequested()   // b31: the tray's Language pill
    property real shelfX
    property real shelfY
    property real shelfScale: 0.4
    property point centre: Qt.point(960, 540)
    property bool hovered: false
    property bool selected: false
    property bool busy: false
    property string status: ""
    property bool adder: false
    function chooseFile() { tray.chooseFile() }

    signal hoverEntered()
    signal hoverExited()
    // the spine and the cover each have a hover area; as the case turns the pointer passes from one to the other, and one's
    // "exited" can come after the other's "entered": report the case's hover once, from both, a moment later
    property bool hoverWas: false
    function hoverCheck() { hoverSettle.restart() }
    function hoverAreas() { return [spineHover, coverHover] }
    Timer {
        id: hoverSettle
        interval: 0
        onTriggered: {
            const now = box.hoverAreas().some(m => m.containsMouse)
            if (now === box.hoverWas) return
            box.hoverWas = now
            if (now) box.hoverEntered(); else box.hoverExited()
        }
    }
    signal picked()
    signal sound(string name)   // hover is the shelf's; lift, open and close come from here, in step with the case
    signal play()
    signal addFinished()

    readonly property real coverW: 507
    readonly property real spineW: 100       // the box's depth: thinner than the 144 the spine artwork is drawn at (CaseSpine), like a real case
    readonly property real caseH: 820

    // On the shelf the case rests turned a little to the right, its spine and its cover both showing (0 = spine only)
    property real restTurn: 0
    property real pull: 0
    property real lift: 0
    property real turn: restTurn
    property real open: 0
    readonly property bool isOpen: open > 0.999
    readonly property bool onShelf: lift === 0 && !openSeq.running && !closeSeq.running

    // The way each face swings. Qt's y-axis rotation turns the right edge
    // away from us for positive angles.
    readonly property real th: turn * Math.PI / 2
    readonly property real restScale: shelfScale * (1 + 0.06 * Math.min(pull, 1) + 0.04 * Math.max(pull - 1, 0))
    readonly property real s: restScale + (1 - restScale) * lift

    width: 0
    height: 0
    x: shelfX + (centre.x - shelfX) * lift
    y: shelfY - pull * 14 * (1 - lift) + (centre.y - shelfY) * lift
    z: lift > 0 ? 100 : pull > 0.01 ? 30 : 20

    NumberAnimation {
        id: pullAnim
        target: box; property: "pull"
        duration: 220; easing.type: Easing.OutCubic
    }
    onHoveredChanged: {
        if (!onShelf)
            return
        pullAnim.to = hovered ? 1 : 0
        pullAnim.restart()
    }
    onSelectedChanged: {
        pullAnim.stop()
        if (selected) {
            closeSeq.stop()
            openSeq.restart()
        } else {
            openSeq.stop()
            closeSeq.restart()
        }
    }

    SequentialAnimation {
        id: openSeq
        ScriptAction { script: box.sound("lift") }
        // Pulled out a bit further, as a hand takes it off the shelf...
        NumberAnimation { target: box; property: "pull"; to: 1.6; duration: 180; easing.type: Easing.OutCubic }
        // ...brought up to the middle while it turns to show the cover...
        ParallelAnimation {
            NumberAnimation { target: box; property: "lift"; to: 1; duration: 760; easing.type: Easing.InOutCubic }
            SequentialAnimation {
                PauseAnimation { duration: 140 }
                NumberAnimation { target: box; property: "turn"; to: 1; duration: 620; easing.type: Easing.InOutCubic }
            }
        }
        PauseAnimation { duration: 140 }
        // ...and opened.
        ScriptAction { script: box.sound("open") }
        NumberAnimation { target: box; property: "open"; to: 1; duration: 820; easing.type: Easing.OutBack; easing.overshoot: 0.6 }
    }
    SequentialAnimation {
        id: closeSeq
        ScriptAction { script: if (box.open > 0.05) box.sound("close") }
        NumberAnimation { target: box; property: "open"; to: 0; duration: 480; easing.type: Easing.InOutCubic }
        ParallelAnimation {
            NumberAnimation { target: box; property: "lift"; to: 0; duration: 700; easing.type: Easing.InOutCubic }
            NumberAnimation { target: box; property: "turn"; to: box.restTurn; duration: 560; easing.type: Easing.InOutCubic }
        }
        NumberAnimation { target: box; property: "pull"; to: box.hovered ? 1 : 0; duration: 240; easing.type: Easing.OutCubic }
    }

    Item {
        id: rig
        scale: box.s
        transformOrigin: Item.TopLeft

        // Where the spine meets the cover, chosen so the box (and later the
        // open book) stays centred on the origin.
        readonly property real hinge: -(box.coverW * Math.sin(box.th) - box.spineW * Math.cos(box.th)) / 2
                                      + Math.min(box.open, 1) * box.coverW / 2
        readonly property real visibleW: box.spineW * Math.cos(box.th) + box.coverW * Math.sin(box.th)
                                         + Math.min(box.open, 1) * box.coverW

        // Shadow on whatever is behind: tight on the shelf, wide and soft
        // once the case is held up in the room.
        Rectangle {
            id: shadowSource
            x: rig.hinge - box.spineW * Math.cos(box.th) - Math.min(box.open, 1) * box.coverW
            y: -box.caseH / 2
            width: Math.max(rig.visibleW, 1)
            height: box.caseH
            radius: 14
            color: "black"
            visible: false
        }
        MultiEffect {
            source: shadowSource
            x: shadowSource.x + 10 + 30 * box.lift
            y: shadowSource.y + 8 + 14 * Math.min(box.pull, 1) * (1 - box.lift) + 40 * box.lift
            width: shadowSource.width
            height: shadowSource.height
            blurEnabled: true
            blurMax: 64
            blur: 0.35 + 0.65 * Math.max(box.lift, Math.min(box.pull, 1) * 0.5)
            opacity: Theme.light ? 0.04 + 0.26 * box.lift : 0.35 + 0.25 * box.lift   // on a white stage the cases' shadows ran into one grey band
        }

        // The spine face: turns about its edge with the cover; the artwork inside is narrowed to the box's depth
        Item {
            x: rig.hinge - box.spineW
            y: -box.caseH / 2
            width: box.spineW
            height: box.caseH
            visible: box.turn < 0.999
            transform: Rotation {
                origin.x: box.spineW
                origin.y: box.caseH / 2
                axis { x: 0; y: 1; z: 0 }
                angle: -90 * box.turn
            }
            CaseSpine {
                id: spine
                game: box.game
                adder: box.adder
                width: 144
                transform: Scale { xScale: box.spineW / 144 }
                // The room is lit by one lamp at night: on the shelf the cases sit
                // in its dim light, and they brighten as one is taken out.
                layer.enabled: true
                layer.mipmap: true
                layer.smooth: true
                layer.effect: MultiEffect {
                    brightness: -0.10 * (1 - box.lift)
                    saturation: -0.05 * (1 - box.lift)
                }
                // The rounded front edge catches the light, and the foot the red glow of the line it stands on
                Rectangle {
                    width: 18; height: parent.height; radius: 9
                    opacity: 0.22
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0.0; color: "#00ffffff" }
                        GradientStop { position: 0.5; color: "#ffffffff" }
                        GradientStop { position: 1.0; color: "#00ffffff" }
                    }
                }
                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width; height: parent.height * 0.3
                    opacity: 0.5 * (1 - box.lift)
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: Theme.a("#00ff2a37") }
                        GradientStop { position: 1.0; color: Theme.a("#99ff2a37") }
                    }
                }
                MouseArea {
                    id: spineHover
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: box.lift === 0
                    cursorShape: Qt.PointingHandCursor
                    onContainsMouseChanged: box.hoverCheck()
                    onClicked: box.picked()
                }
            }
        }

        CaseTray {
            id: tray
            game: box.game
            art: box.art
            prep: box.prep
            adder: box.adder
            gameIndex: box.gameIndex
            onLanguageRequested: box.languageRequested()
            onAddFinished: box.addFinished()
            busy: box.busy
            status: box.status
            x: rig.hinge
            y: -box.caseH / 2
            visible: box.open > 0.001
            reveal: Math.max(0, Math.min(1, (box.open - 0.75) / 0.25))
            onPlay: box.play()
        }

        // The front cover. During the turn it swings in from the side; when
        // the case opens it swings toward us and over to the left, where the
        // inside of the cover takes over once it passes edge-on.
        Rectangle {
            id: cover
            x: rig.hinge
            y: -box.caseH / 2
            width: box.coverW
            height: box.caseH
            radius: 9
            color: "#c8000f"
            visible: box.turn > 0.001 && box.open < 0.5
            transform: Rotation {
                origin.x: 0
                origin.y: box.caseH / 2
                axis { x: 0; y: 1; z: 0 }
                angle: 90 * (1 - box.turn) - 180 * Math.min(box.open, 0.5)
            }
            // No cover picture (a game Add Game put on the shelf, or the Add Game case): its name, printed
            Rectangle {
                anchors.fill: parent
                anchors.margins: 4
                radius: 6
                visible: coverImage.status !== Image.Ready
                color: box.game ? box.game.accent : "#444"
                clip: true
                Image {
                    anchors.fill: parent
                    visible: !box.adder && status === Image.Ready
                    source: !box.adder && box.art ? box.art.screenshot || "" : ""
                    fillMode: Image.PreserveAspectCrop
                    sourceSize.height: 820
                    smooth: true
                }
                Rectangle {
                    anchors.fill: parent
                    visible: !box.adder
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: "#00000000" }
                        GradientStop { position: 0.55; color: "#22000000" }
                        GradientStop { position: 1.0; color: "#dd000000" }
                    }
                }
                Text {
                    x: 30
                    y: box.adder ? (parent.height - height) / 2 : parent.height - height - 50
                    width: parent.width - 60
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: box.adder ? "+" : (box.game ? box.game.title : "")
                    color: "white"
                    font.family: "Noto Sans"
                    font.pixelSize: box.adder ? 300 : 64
                    font.weight: Font.Black
                    style: Text.Raised
                    styleColor: "#55000000"
                }
            }
            Image {
                id: coverImage
                anchors.fill: parent
                anchors.margins: 4
                source: !box.adder && box.art ? box.art.cover || "" : ""
                sourceSize.width: 1000
                fillMode: Image.PreserveAspectCrop   // a picture of another shape is cropped, never squeezed
                smooth: true
                mipmap: true
            }
            // The clear sleeve catches the daylight.
            Rectangle {
                anchors.fill: parent
                radius: 8
                opacity: 0.16
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: "white" }
                    GradientStop { position: 0.45; color: "#00ffffff" }
                    GradientStop { position: 1.0; color: "#00ffffff" }
                }
            }
            // Light falls off as the cover turns away from us: at rest on the shelf it is half in shade
            Rectangle {
                anchors.fill: parent
                radius: 8
                color: "black"
                opacity: 0.3 * (1 - box.turn) * (1 - box.lift)
            }
            Rectangle {   // the line's red glow on the foot of the cover
                anchors.bottom: parent.bottom
                width: parent.width; height: parent.height * 0.25
                radius: 8
                opacity: 0.35 * (1 - box.lift)
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Theme.a("#00ff2a37") }
                    GradientStop { position: 1.0; color: Theme.a("#99ff2a37") }
                }
            }
            MouseArea {
                id: coverHover
                anchors.fill: parent
                hoverEnabled: true
                enabled: box.lift === 0
                cursorShape: Qt.PointingHandCursor
                onContainsMouseChanged: box.hoverCheck()
                onClicked: box.picked()
            }
            // The case's rim around the clear window (rendered, tools/case-skin.py).
            Image {
                anchors.fill: parent
                source: "generated/case-cover.png"
                smooth: true
                mipmap: true
            }
        }

        CaseInsideCover {
            game: box.game
            adder: box.adder
            stat: box.stat
            art: box.art
            gameIndex: box.gameIndex
            onSavesRequested: box.savesRequested()
            onPicturesRequested: box.picturesRequested()
            onControlsRequested: box.controlsRequested()
            x: rig.hinge - box.coverW
            y: -box.caseH / 2
            visible: box.open >= 0.5
            reveal: Math.max(0, Math.min(1, (box.open - 0.8) / 0.2))
            transform: Rotation {
                origin.x: box.coverW
                origin.y: box.caseH / 2
                axis { x: 0; y: 1; z: 0 }
                angle: 180 * (1 - Math.max(Math.min(box.open, 1.2), 0.5))
            }
        }
    }
}
