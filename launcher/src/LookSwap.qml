import QtQuick
import QtQuick.Effects
import GameShelfTheme

// The look changes (2026-12-31): Options steps aside, the old screen gives way to the new one, Options comes back. How it gives way
// belongs to the look that arrives: Layers' slanted strips slide apart, Dial's opening grows from the instrument, Clean parts at its
// edge, Cinema dissolves, Glass goes out of focus, Classic along the shelf's red line. The old screen is a picture of the window, so the new one loads under it unseen.
// A click or key on the way goes straight to the end. shell: Main.qml's window
Item {
    id: swap
    property var shell
    property Item home                      // what is pictured
    property var view                       // the Loader the look is in
    property string to: ""                  // the look on its way ("" = none)
    readonly property bool running: to !== ""
    property bool set: false                // it is the option now, under the picture
    property real away: 0                   // Options: 0 there, 1 gone
    property real open: 0                   // 0 the old screen, 1 the new one
    property var kept: null                 // (the grab's picture lives as long as this)
    visible: running

    function change(look) {
        if (running || backend.busy || backend.playing || look === shell.look) return
        if (shell.welcoming || shell.visibility === Window.Hidden) { backend.setOption("look", look); return }   // no games: the first steps stay
        set = false; open = 0; to = look
        out.start(); late.start()
        const d = Screen.devicePixelRatio
        home.grabToImage((r) => { if (running && !set) { kept = r; old.source = r.url } }, Qt.size(Math.round(home.width * d), Math.round(home.height * d)))
    }
    function apply(anyway) {   // once Options is gone and the picture is there
        if (set || !running || (!anyway && (away < 1 || old.status === Image.Loading || old.status === Image.Null))) return
        late.stop()
        set = true
        backend.setOption("look", to)
        waited.n = 0; waited.start()
    }
    function finish() {   // a click or a key
        if (!set || back.running) return
        waited.stop(); reveal.stop(); open = 1; back.start()
    }

    NumberAnimation { id: out; target: swap; property: "away"; to: 1; duration: 200; easing.type: Easing.InCubic
        onFinished: swap.apply() }
    Timer { id: late; interval: 900; onTriggered: swap.apply(true) }   // no picture came: the change must not hang on it
    Timer {   // the new look's first picture is there (at most 0.8 s)
        id: waited
        property int n: 0
        interval: 40; repeat: true
        onTriggered: {
            const v = swap.view.item
            if (++n < (v ? 3 : 7) || (n < 20 && v && !v.ready)) return
            stop()
            if (v) v.arrive()
            reveal.start()
        }
    }
    SequentialAnimation {
        id: reveal
        NumberAnimation { target: swap; property: "open"; to: 1; duration: 780; easing.type: Easing.InOutCubic }
        PauseAnimation { duration: 650 }
        onFinished: back.start()
    }
    NumberAnimation { id: back; target: swap; property: "away"; to: 0; duration: 240; easing.type: Easing.OutCubic
        onFinished: { late.stop(); swap.to = ""; old.source = ""; swap.kept = null } }

    // ---- the old screen
    readonly property bool shows: old.status === Image.Ready && open < 1
    Image {
        id: old
        anchors.fill: parent
        cache: false; smooth: true
        visible: swap.shows && swap.open === 0
        onStatusChanged: if (status !== Image.Null) swap.apply()
    }
    component Piece: Image { source: old.source; cache: false; width: swap.width; height: swap.height; smooth: true }

    readonly property bool moving: shows && open > 0
    Loader {
        anchors.fill: parent
        active: swap.shows && swap.set
        visible: swap.moving
        sourceComponent: swap.to === "layers" ? strips : swap.to === "dial" ? iris : swap.to === "cinema" ? dissolve : swap.to === "glass" ? frost : halves
    }

    Component {   // Layers: five strips on its slant, every other one the other way
        id: strips
        Item {
            id: slant
            clip: true
            readonly property real reach: swap.width * 1.12
            readonly property real band: (swap.height + swap.width * 0.0754) / 5   // (0.0754: the 4 degrees over the width, and a little)
            Item {
                anchors.fill: parent
                rotation: -4
                Repeater {
                    model: 5
                    Item {
                        id: band
                        required property int index
                        readonly property real t: Math.max(0, Math.min(1, swap.open * 1.4 - index * 0.1))
                        readonly property real go: (index % 2 ? 1 : -1) * t * slant.reach
                        x: (swap.width - width) / 2 + go; width: slant.reach
                        y: (swap.height - slant.band * 5) / 2 + index * slant.band; height: slant.band + 1
                        clip: true
                        Item {   // the picture stands straight in it, and goes with it
                            x: (slant.reach - swap.width) / 2; y: -band.y
                            width: swap.width; height: swap.height
                            rotation: 4
                            Piece {}
                        }
                    }
                }
            }
        }
    }
    Component {   // Dial: a round opening from the instrument's middle, with a metal rim
        id: iris
        Item {
            id: eye
            readonly property real cx: 300 * swap.shell.k   // (LookDial's cx)
            readonly property real cy: swap.height / 2
            readonly property real r: swap.open * Math.hypot(Math.max(cx, swap.width - cx), cy) * 1.03
            Piece { id: whole; visible: false; layer.enabled: true }
            Item {
                id: hole
                anchors.fill: parent; visible: false; layer.enabled: true
                Rectangle { x: eye.cx - eye.r; y: eye.cy - eye.r; width: 2 * eye.r; height: width; radius: eye.r; antialiasing: true }
            }
            MultiEffect { anchors.fill: parent; source: whole; autoPaddingEnabled: false
                          maskEnabled: true; maskSource: hole; maskInverted: true; maskThresholdMin: 0.5; maskSpreadAtMin: 0.5 }
            Rectangle { x: eye.cx - eye.r - width0; y: eye.cy - eye.r - width0; width: 2 * (eye.r + width0); height: width; radius: width / 2
                        readonly property real width0: 7 * swap.shell.k
                        color: "transparent"; border.width: width0 + 1; border.color: "#c9ccd2"; antialiasing: true }
        }
    }
    Component {   // Cinema: one picture becomes the other, as in a film
        id: dissolve
        Item { clip: true; Piece { opacity: 1 - swap.open; scale: 1 + 0.05 * swap.open } }
    }
    Component {   // Glass: the old screen goes out of focus and is gone
        id: frost
        Item {
            Piece { id: sharp; visible: false; layer.enabled: true }
            MultiEffect { anchors.fill: parent; source: sharp; autoPaddingEnabled: false; blurEnabled: true; blurMax: 64; blur: Math.min(1, swap.open * 2.2); opacity: Math.min(1, 2 - 2 * swap.open) }
        }
    }
    Component {   // Clean: two halves go apart at its edge. Classic: the same along the shelf's line, which glows red
        id: halves
        Item {
            id: two
            readonly property bool flat: swap.to === "classic"
            readonly property real at: flat ? swap.height / 2 + (935 - 540) * swap.shell.k : swap.width / 2
            readonly property real a: at * (1 - swap.open)                                                        // the first half's edge
            readonly property real b: at + ((flat ? swap.height : swap.width) - at) * swap.open     // the second's
            Item {
                width: two.flat ? swap.width : two.a; height: two.flat ? two.a : swap.height
                clip: true
                Piece { x: two.flat ? 0 : two.a - two.at; y: two.flat ? two.a - two.at : 0 }
            }
            Item {
                x: two.flat ? 0 : two.b; y: two.flat ? two.b : 0
                width: swap.width - x; height: swap.height - y
                clip: true
                Piece { x: two.flat ? 0 : -two.at; y: two.flat ? -two.at : 0 }
            }
            Repeater {   // the edges' lines
                model: [two.a, two.b]
                Rectangle {
                    required property var modelData
                    readonly property real w: Math.max(1, (two.flat ? 3 : 1.5) * swap.shell.k)
                    x: two.flat ? 0 : modelData - w / 2; y: two.flat ? modelData - w / 2 : 0
                    width: two.flat ? swap.width : w; height: two.flat ? w : swap.height
                    color: two.flat ? Theme.c("#dc1f26") : Theme.light ? "#30000000" : "#50ffffff"
                    opacity: Math.min(1, (1 - swap.open) * 5)
                }
            }
        }
    }

    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true; onClicked: swap.finish(); onWheel: (w) => w.accepted = true }
}
