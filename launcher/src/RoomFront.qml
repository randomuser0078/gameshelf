import QtQuick

// The shelf's front rail and the drawers, drawn over the bottom of the cases
// so they stand inside the shelf. Drawn by tools/room.py.
Image {
    width: 1920
    height: 1080
    source: "qrc:/generated/room-front.png"
    sourceSize: Qt.size(3840, 2160)
    smooth: true
    mipmap: true
}
