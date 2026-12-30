import QtQuick
import YtmDesktop

// Settings (14.6.6, ADR-0318): Android's grouped settings. This root lists the categories, each
// with a one-line summary of what is set; a row opens the category as its own full-screen page
// (MSettingsSectionPage) on the same tab's stack, so Back returns here. What only the desktop
// has (AI and MCP, the visualizer, Windows integration, shortcuts, Discord, the output device,
// migration, the logs folder; ADR-0262) isn't listed at all: hidden, not shown disabled.
MPage {
    id: page
    title: qsTr("Settings")
    flickable: list

    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }
    function open(section, title) { page.nav.go("settingsSection", { section: section, title: title }) }
    function qualityLabel(v) {
        return ({ low: qsTr("Low"), normal: qsTr("Normal"), high: qsTr("High"), auto: qsTr("Automatic") })[v] || qsTr("Normal")
    }
    readonly property string themeName: {
        const t = ThemeManager.themes.find(x => x.id === ThemeManager.currentId)
        return t ? t.name : qsTr("Edited theme")
    }
    readonly property string jamServerLabel: {
        const choice = AppSettings.revision >= 0 ? AppSettings.jamServerChoice() : "auto"
        const builtin = AppSettings.jamServers().find(x => x.id === choice)
        return choice === "auto" ? qsTr("Automatic") : choice === "custom" ? qsTr("Your own") : builtin ? builtin.label : choice
    }
    readonly property var categories: [
        { key: "account", icon: "person", title: qsTr("Account"),
          summary: EngineBridge.signedIn ? (EngineBridge.accountName || qsTr("Signed in")) : qsTr("Not signed in") },
        { key: "playback", icon: "play", title: qsTr("Playback"),
          summary: [page.setting("playback.normalize") === true ? qsTr("Volume levelled") : "",
                    page.setting("playback.crossfade_seconds") > 0 ? qsTr("crossfade %1 s").arg(page.setting("playback.crossfade_seconds")) : "",
                    page.setting("lyrics.lrclib") === true ? qsTr("synced lyrics") : ""]
                   .filter(s => s !== "").join(", ") || qsTr("Volume, gaps, crossfade, lyrics") },
        { key: "data", icon: "download", title: qsTr("Data and downloads"),
          summary: (page.setting("downloads.wifi_only") === true ? qsTr("Downloads on Wi-Fi only") : qsTr("Downloads on any network"))
                   + ", " + qsTr("mobile data: %1").arg(page.qualityLabel(page.setting("network.mobile_quality"))) },
        { key: "appearance", icon: "palette", title: qsTr("Appearance"),
          summary: ThemeManager.followSystem ? qsTr("%1, follows the system").arg(page.themeName) : page.themeName },
        { key: "haptics", icon: "phone", title: qsTr("Haptics"),
          summary: MobilePlatform.hapticsEnabled ? qsTr("On") : qsTr("Off") },
        { key: "jam", icon: "jam", title: qsTr("Jam"),
          summary: qsTr("Server: %1").arg(page.jamServerLabel) },
    ]

    Flickable {
        id: list
        objectName: "settingsList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: column
            width: list.width
            Repeater {
                model: page.categories
                delegate: Entry {
                    required property var modelData
                    objectName: "settings_" + modelData.key
                    iconName: modelData.icon
                    title: modelData.title
                    subtitle: modelData.summary
                    onClicked: page.open(modelData.key, modelData.title)
                }
            }
            MSettingsHeader { text: qsTr("Your listening"); sideMargin: page.sideMargin }
            Entry {
                objectName: "settings_history"
                iconName: "history"
                title: qsTr("History and stats")
                subtitle: qsTr("What you played, kept on this phone")
                onClicked: page.nav.go("history", { title: qsTr("History") })
            }
            Entry {
                objectName: "settings_liner"
                iconName: "liner-notes"
                title: qsTr("Liner Notes")
                subtitle: qsTr("Your year in music")
                onClicked: page.nav.go("liner", { title: qsTr("Liner Notes") })
            }
            Entry {
                objectName: "settings_about"
                iconName: "info"
                title: qsTr("About")
                subtitle: qsTr("Unrecorded %1").arg(AppSettings.appVersion)
                onClicked: page.nav.go("about", { title: qsTr("About") })
            }
        }
    }

    component Entry: MListRow {
        width: column.width
        size: "twoLine"
        leading: "icon"
        showMore: false
        leftPadding: page.sideMargin
        rightPadding: page.sideMargin
    }
}
