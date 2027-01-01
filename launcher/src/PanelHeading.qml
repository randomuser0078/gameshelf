import QtQuick

import GameShelfTheme
// A section heading in a PanelFrame: small spaced capitals, with an optional line of explanation under it.
Column {
    property alias text: head.text
    property string detail
    width: parent ? parent.width : 0
    spacing: 4
    topPadding: 10
    Text {
        id: head
        color: Theme.c("#8a8a92"); font.family: Theme.family; font.pixelSize: Theme.px(12); font.weight: Theme.wt(Font.Bold); font.letterSpacing: 1.8
    }
    Text {
        visible: parent.detail !== ""
        width: parent.width
        text: parent.detail
        wrapMode: Text.WordWrap
        color: Theme.c("#6e6e76"); font.family: Theme.family; font.pixelSize: Theme.px(13)
    }
}
