import QtQuick
import QtQuick.Window
import YtmDesktop

// Phase 0 "Hello Qt" window: proves the CMake + Qt + engine linkage end to end.
// Replaced by the real shell in Phase 6 (docs/ui/QT_UI.md).
Window {
    id: root
    width: 1100
    height: 720
    visible: true
    color: "#0f0f0f"
    title: qsTr("YTM Desktop")

    Column {
        anchors.centerIn: parent
        spacing: 12

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("YTM Desktop")
            color: "#ffffff"
            font.pixelSize: 40
            font.weight: Font.Bold
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Engine %1 is linked and running").arg(EngineBridge.engineVersion)
            color: "#3fb950"
            font.pixelSize: 16
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Logs: %1").arg(EngineBridge.logsDirectory)
            color: "#8b949e"
            font.pixelSize: 12
        }
    }
}
