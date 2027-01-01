import QtQuick

import "LookIcons.js" as Icons
// One of the looks' line icons (LookIcons.js), drawn at twice its size so it stays sharp when the stage is scaled up.
Item {
    id: icon
    property string name
    property color color: "white"
    property real size: 40
    width: size; height: size
    Canvas {
        id: c
        width: Math.ceil(icon.size * 2); height: width
        scale: 0.5
        transformOrigin: Item.TopLeft
        smooth: true
        property string key: icon.name + icon.color + width
        onKeyChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const p = Icons.paths[icon.name]
            if (!p) return
            ctx.scale(width / 24, width / 24)
            ctx.lineWidth = 1.9; ctx.lineCap = "round"; ctx.lineJoin = "round"
            ctx.strokeStyle = icon.color; ctx.fillStyle = icon.color
            ctx.path = p
            if (icon.name === "play") ctx.fill()
            else ctx.stroke()
        }
    }
}
