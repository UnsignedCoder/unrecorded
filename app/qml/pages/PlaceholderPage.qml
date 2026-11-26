import QtQuick
import YtmDesktop

// A route that exists but whose page is a later roadmap item (artist page: 7.8).
Item {
    id: page
    property string title
    property string note
    Column {
        anchors.centerIn: parent
        spacing: Theme.spacing.m
        Label { anchors.horizontalCenter: parent.horizontalCenter; role: "headline"; text: page.title }
        Label { anchors.horizontalCenter: parent.horizontalCenter; secondary: true; text: page.note }
    }
}
