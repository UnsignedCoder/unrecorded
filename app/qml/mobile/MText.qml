import QtQuick
import YtmDesktop

// Phone text (14.5.1): a role from MTokens.type (display, headline, headlineSmall, title,
// titleSmall, body, caption, label, navLabel) at the user's font scale, with the role's line
// height. Plain text only: titles and names come from YouTube (untrusted, never rich text).
Text {
    property string role: "body"
    property bool secondary: false

    textFormat: Text.PlainText
    color: secondary ? Theme.textSecondary : Theme.textPrimary
    font.family: Theme.fontFamily
    font.pixelSize: MTokens.fontSize(role)
    font.weight: MTokens.weight(role)
    font.letterSpacing: role === "display" || role === "headline" ? -0.25 : 0
    lineHeightMode: Text.FixedHeight
    lineHeight: MTokens.lineHeight(role)
    elide: Text.ElideRight
    verticalAlignment: Text.AlignVCenter
    Accessible.ignored: true // the control that holds it carries the name
}
