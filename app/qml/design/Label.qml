import QtQuick
import YtmDesktop

// Themed text. `role`: "display", "headline", "title", "body" (default), "caption";
// `secondary` for the dimmer text colour.
Text {
    textFormat: Text.PlainText // untrusted strings: never rich text (an <img> could fetch a UNC path)
    property string role: "body"
    property bool secondary: false
    color: secondary ? Theme.textSecondary : Theme.textPrimary
    font.family: Theme.fontFamily
    font.pixelSize: Theme.font[role] || Theme.font.body
    font.weight: role === "display" || role === "headline" ? Font.Bold : role === "title" ? Font.DemiBold : Font.Normal
    // Typographic hierarchy (ADR-0151): big titles slightly tighter, captions slightly looser.
    font.letterSpacing: role === "display" ? -0.6 : role === "headline" ? -0.3 : role === "caption" ? 0.1 : 0
    elide: Text.ElideRight
}
