import QtQuick
import YtmDesktop

// Charts (7.5) with a country picker. The options (name + ISO code) come from YTM's own
// picker on the charts page; "Global" is one of them.
ShelfPage {
    id: chartsPage
    property string country: ""
    heading: qsTr("Charts")
    source: ChartsPageModel { id: charts; country: chartsPage.country }
    lead: Row {
        spacing: Theme.spacing.m
        Label { anchors.verticalCenter: parent.verticalCenter; secondary: true; text: qsTr("Country") }
        Button {
            variant: "tonal"
            iconName: "chevron-down"
            text: charts.countryName !== "" ? charts.countryName : qsTr("Choose")
            enabled: charts.countries.length > 0
            Accessible.name: qsTr("Country: %1").arg(text)
            onClicked: picker.open()
        }
        Dialog {
            id: picker
            title: qsTr("Charts for")
            acceptText: qsTr("Close")
            rejectText: ""
            ListView {
                id: list
                implicitWidth: 360
                width: parent ? parent.width : 360
                implicitHeight: 420
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: charts.countries
                currentIndex: -1
                keyNavigationEnabled: true
                delegate: MenuItem {
                    required property var modelData
                    width: list.width
                    text: modelData.name
                    iconName: modelData.code === charts.country ? "check" : ""
                    highlighted: hovered
                    onClicked: { charts.country = modelData.code; picker.close() }
                }
            }
        }
    }
}
