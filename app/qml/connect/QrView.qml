import QtQuick
import YtmDesktop

// The pairing QR code (ADR-0202): rows of "1"/"0" from Connect.pairing.qrRows, drawn on a light
// square with the standard 4-module quiet zone. Dark on light whatever the theme: phone cameras
// need that contrast, so these two colours are the only literals in the Connect UI.
Item {
    id: root
    /** Rows of the symbol ("1" = dark). */
    property var rows: []
    implicitWidth: 176
    implicitHeight: 176
    Accessible.role: Accessible.Graphic
    Accessible.name: qsTr("QR code for pairing a phone")

    Rectangle {
        anchors.fill: parent
        radius: Theme.radius.s
        color: "#ffffff" // scanner contrast, not a theme colour
    }
    Canvas {
        id: canvas
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const n = root.rows.length
            if (n === 0)
                return
            const cell = Math.floor(Math.min(width, height) / (n + 8))
            const offset = Math.floor((Math.min(width, height) - cell * n) / 2)
            ctx.fillStyle = "#000000" // scanner contrast, not a theme colour
            for (let y = 0; y < n; ++y) {
                const row = root.rows[y]
                for (let x = 0; x < row.length; ++x)
                    if (row.charAt(x) === "1")
                        ctx.fillRect(offset + x * cell, offset + y * cell, cell, cell)
            }
        }
    }
    onRowsChanged: canvas.requestPaint()
}
