import QtQuick

import GameShelfTheme
// The mark in front of a setup check (SetupList): a tinted disc with a drawn tick (ok), cross (missing), ! (warn),
// dash (info) or three dots (still checking). Drawn, not typed: symbol characters can come out as colour emoji.
Rectangle {
    id: m
    property string state_: "checking"   // ok | missing | warn | info | checking
    readonly property color tone: state_ === "ok" ? Theme.c("#3ccf7a") : state_ === "missing" ? Theme.warn("#ff4d58")
                                : state_ === "warn" ? Theme.c("#f0b429") : Theme.c("#6e6e76")
    width: 24; height: 24; radius: 12
    color: Qt.rgba(tone.r, tone.g, tone.b, state_ === "checking" ? 0.0 : 0.16)
    border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.55); border.width: 1
    Behavior on color { ColorAnimation { duration: 180 } }
    onState_Changed: mark.requestPaint()

    Canvas {
        id: mark
        anchors.fill: parent
        onPaint: {
            const c = getContext("2d")
            c.reset()
            c.strokeStyle = m.tone; c.fillStyle = m.tone
            c.lineWidth = 2.2; c.lineCap = "round"; c.lineJoin = "round"
            c.beginPath()
            if (m.state_ === "ok") {
                c.moveTo(7, 12.5); c.lineTo(10.5, 16); c.lineTo(17, 8.5); c.stroke()
            } else if (m.state_ === "missing") {
                c.moveTo(8, 8); c.lineTo(16, 16); c.moveTo(16, 8); c.lineTo(8, 16); c.stroke()
            } else if (m.state_ === "warn") {
                c.moveTo(12, 6.5); c.lineTo(12, 13.5); c.stroke()
                c.beginPath(); c.arc(12, 17.3, 1.4, 0, Math.PI * 2); c.fill()
            } else if (m.state_ === "info") {
                c.moveTo(8, 12); c.lineTo(16, 12); c.stroke()
            } else {
                for (let i = 0; i < 3; ++i) { c.beginPath(); c.arc(7 + i * 5, 12, 1.4, 0, Math.PI * 2); c.fill() }
            }
        }
    }
}
