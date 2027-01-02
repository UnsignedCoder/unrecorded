import QtQuick
import QtQuick.Shapes
import YtmDesktop

// Where a song's download stands (14.7.2, MOBILE_UX.md "Library"): an empty ring while it waits,
// a filling ring with the percentage while it loads, the downloaded mark, or a red retry mark.
// The row speaks for it (MListRow), so TalkBack doesn't stop here; only "failed" takes taps, with
// a 48 dp target.
Item {
    id: ring
    /** "queued", "downloading", "downloaded", "failed" or "" (nothing shown). */
    property string status: ""
    /** 0..1 while downloading. */
    property real progress: 0

    signal retryRequested()

    readonly property bool failed: status === "failed"
    readonly property bool circle: status === "queued" || status === "downloading"
    readonly property int percent: Math.floor(Math.min(1, Math.max(0, progress)) * 100)
    /** What the row adds to its description. */
    readonly property string spoken: describe(status, percent)
    function describe(state, percent) {
        switch (state) {
        case "queued": return qsTr("Waiting to download")
        case "downloading": return qsTr("Downloading, %1 %").arg(percent)
        case "downloaded": return qsTr("Downloaded")
        case "failed": return qsTr("Download failed")
        default: return ""
        }
    }

    visible: status !== ""
    implicitWidth: !visible ? 0 : failed ? MTokens.touchTarget : 28
    implicitHeight: failed ? MTokens.touchTarget : 28
    Accessible.ignored: true

    Shape {
        anchors.centerIn: parent
        width: 24
        height: 24
        visible: ring.circle
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: Theme.divider
            strokeWidth: 2
            fillColor: "transparent"
            PathAngleArc { centerX: 12; centerY: 12; radiusX: 11; radiusY: 11; startAngle: 0; sweepAngle: 360 }
        }
        ShapePath {
            strokeColor: ring.status === "downloading" ? Theme.accent : "transparent"
            strokeWidth: 2
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            PathAngleArc { centerX: 12; centerY: 12; radiusX: 11; radiusY: 11; startAngle: -90; sweepAngle: 360 * Math.min(1, Math.max(0.02, ring.progress)) }
        }
    }
    // The number fits the ring at every font scale, so it doesn't follow it; the row says it too.
    Text {
        objectName: "ringPercent"
        anchors.centerIn: parent
        visible: ring.status === "downloading"
        textFormat: Text.PlainText
        text: String(ring.percent)
        color: Theme.textSecondary
        font.family: Theme.fontFamily
        font.pixelSize: 9
    }
    Icon {
        anchors.centerIn: parent
        visible: !ring.circle
        name: ring.failed ? "warning" : ring.status === "downloaded" ? "downloaded" : "download"
        size: ring.failed ? 20 : 16
        color: ring.failed ? Theme.danger : Theme.textSecondary
    }
    TapHandler {
        enabled: ring.failed
        gesturePolicy: TapHandler.WithinBounds
        onTapped: ring.retryRequested()
    }
}
