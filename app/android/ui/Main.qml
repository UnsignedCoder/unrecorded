// Placeholder page for the Android platform layer (ROADMAP 14.2). The mobile shell (14.6)
// replaces it; this page only shows that Qt runs on top of EngineHost.
import QtQuick
import QtQuick.Window

Window {
    visible: true
    color: "#101014"
    title: "Unrecorded"

    Column {
        anchors.centerIn: parent
        spacing: 16
        width: parent.width * 0.9

        Text {
            text: "Unrecorded"
            color: "white"
            font.pixelSize: 32
            anchors.horizontalCenter: parent.horizontalCenter
        }
        Text {
            objectName: "runLabel"
            text: "Qt main() run " + hostStatus.run
            color: "#c0c0c8"
            font.pixelSize: 20
            anchors.horizontalCenter: parent.horizontalCenter
        }
        Text {
            text: hostStatus.line
            color: "#80808a"
            font.pixelSize: 14
            wrapMode: Text.WrapAnywhere
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
        }
    }
}
