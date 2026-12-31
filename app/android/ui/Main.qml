// Placeholder page for the Android platform layer (ROADMAP 14.2). The mobile shell (14.6)
// replaces it; this page only shows that Qt runs on top of EngineHost, what the last link or
// shared text became (14.2.4, the shell's MLinkIntake acts on it instead) and the crash reports
// with a "Share diagnostic bundle" button (14.2.5).
import QtQuick
import QtQuick.Window

Window {
    visible: true
    color: "#101014"
    title: "Unrecorded"

    Component.onCompleted: linkInbox.ready()

    // The exit-info reader writes its reports on its own thread just after start.
    Timer {
        interval: 2000
        repeat: true
        running: true
        onTriggered: diagnostics.refresh()
    }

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
        Text {
            objectName: "linkLabel"
            // Kind and target only: what MLinkIntake would ask about. Nothing acts from here.
            text: {
                const a = linkInbox.last
                if (!a || !a.kind) return "No link yet"
                const detail = a.page || a.videoId || a.text || a.reason || (a.kind === "jam" ? "a Jam" : "")
                return "Link " + linkInbox.delivered + ": " + a.kind + (detail ? " — " + detail : "")
            }
            color: "#c0c0c8"
            font.pixelSize: 16
            wrapMode: Text.WrapAnywhere
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
        }
        Rectangle {
            objectName: "shareDiagnostics"
            width: label.implicitWidth + 32
            height: 48
            radius: 24
            color: tap.pressed ? "#3a3a46" : "#2a2a34"
            anchors.horizontalCenter: parent.horizontalCenter
            Text {
                id: label
                anchors.centerIn: parent
                text: "Share diagnostic bundle"
                color: "white"
                font.pixelSize: 16
            }
            MouseArea {
                id: tap
                anchors.fill: parent
                onClicked: diagnostics.shareBundle()
            }
        }
        Text {
            objectName: "reportsLabel"
            text: diagnostics.reports.length ? "Crash reports:\n" + diagnostics.reports : "No crash reports"
            color: "#80808a"
            font.pixelSize: 13
            wrapMode: Text.WrapAnywhere
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
        }
    }
}
