import QtQuick
import QtQuick.Effects
import YtmDesktop

// One glyph from design/icons (our own set, ADR-0019), recoloured to `color`.
// Icons are white SVGs; colorization makes them any theme colour at any DPI.
Item {
    id: root
    /** Icon name: a file in design/icons without ".svg" (e.g. "play", "thumb-up"). */
    property string name
    property color color: Theme.textPrimary
    property real size: 20

    implicitWidth: size
    implicitHeight: size
    Accessible.ignored: true

    Image {
        id: glyph
        anchors.fill: parent
        // A relative url resolves against this file (the module's qrc folder). Avoid the Qt
        // global here: in this static, compiled module it fails at runtime ("Qt was a singleton
        // at compile time...").
        source: root.name !== "" ? "icons/" + root.name + ".svg" : ""
        sourceSize.width: Math.ceil(root.size * 2) // crisp at 200% scaling
        sourceSize.height: Math.ceil(root.size * 2)
        fillMode: Image.PreserveAspectFit
        visible: false
    }
    MultiEffect {
        anchors.fill: glyph
        source: glyph
        colorization: 1.0
        colorizationColor: root.color
        brightness: 1.0 // white glyphs: full brightness keeps the tint exact
    }
}
