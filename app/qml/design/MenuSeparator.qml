import QtQuick
import QtQuick.Templates as T
import YtmDesktop

T.MenuSeparator {
    // Padding keeps the line 1 px: the content item is sized to the space inside the padding.
    topPadding: 4
    bottomPadding: 4
    leftPadding: Theme.spacing.s
    rightPadding: Theme.spacing.s
    implicitHeight: topPadding + bottomPadding + 1
    contentItem: Rectangle {
        implicitWidth: 200
        implicitHeight: 1
        color: Theme.divider
    }
}
