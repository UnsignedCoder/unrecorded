import QtQuick

// The whole UI of the toolchain smoke test: a coloured window naming the platform.
Window {
    visible: true
    color: "#14161a"
    title: "Unrecorded Hello"

    Text {
        anchors.centerIn: parent
        color: "#f2f2f2"
        font.pixelSize: 28
        horizontalAlignment: Text.AlignHCenter
        text: "Unrecorded\nQt Quick on " + Qt.platform.os
    }
}
