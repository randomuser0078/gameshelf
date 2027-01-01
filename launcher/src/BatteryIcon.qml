import QtQuick

import GameShelfTheme
// A small battery (2026-12-29): an outline with its cap on the right, filled as far as the controller is charged. Green on a
// charger, red when it is running low, amber at a quarter or less. level: 0..100 (the kernel's percentage, or the step a Joy-Con
// reports); the same drawing as the pause menu's (overlay.c battery_glyph).
Item {
    id: icon
    property int level: 100
    property bool low: false
    property bool charging: false
    readonly property color line: low ? Theme.warn("#ff4d58") : Theme.c("#8a8a92")
    width: 22; height: 11
    Rectangle {
        id: body
        width: parent.width - 3; height: parent.height; radius: 3
        color: "transparent"; border.color: icon.line; border.width: 1
        Rectangle {
            x: 2; y: 2; height: parent.height - 4; radius: 1
            width: Math.max(icon.level > 0 ? 2 : 0, (parent.width - 4) * Math.max(0, Math.min(100, icon.level)) / 100)
            color: icon.charging ? Theme.c("#3ccf7a") : icon.low ? Theme.warn("#ff4d58") : icon.level <= 25 ? Theme.c("#f0b429") : Theme.c("#c8c8cc")
        }
    }
    Rectangle { x: body.width; y: parent.height * 0.3; width: 2; height: parent.height * 0.4; radius: 1; color: icon.line }
}
