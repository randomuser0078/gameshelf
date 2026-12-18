import QtQuick

// The wall, the daylight on it, the TV stand with its open shelf and the
// props: everything behind the TV and the cases. Drawn by tools/room.py.
Image {
    width: 1920
    height: 1080
    source: "qrc:/generated/room-back.png"
    sourceSize: Qt.size(3840, 2160)
    smooth: true
    mipmap: true
}
