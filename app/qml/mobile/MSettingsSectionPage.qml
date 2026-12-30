import QtQuick
import YtmDesktop

// One settings category as a full-screen page (14.6.6, ADR-0318): Account, Playback, Data and
// downloads, Appearance, Haptics, Jam. `route.props.section` picks it. Switches apply at once;
// a choice row shows the current value and opens the shell's choice sheet; destructive actions
// (sign out, clear the cache, remove downloads) ask through the shell's confirm sheet first.
// Every value goes through AppSettings (allowlisted and validated in C++).
MPage {
    id: page
    readonly property var props: route.props || {}
    readonly property string section: props.section || "playback"
    title: props.title || qsTr("Settings")
    flickable: list

    /** Asks the shell for a confirmation sheet ({title, body, acceptText, onAccepted}). */
    signal confirmRequested(var request)
    /** Asks the shell for a choice sheet ({title, options, value, onChosen}). */
    signal choiceRequested(var request)

    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }
    /** Saves a value; a refusal (or "takes effect after a restart") becomes a snackbar. */
    function save(key, value) {
        const problem = AppSettings.setValue(key, value)
        if (problem !== "")
            page.toast(problem, "", null)
        else if (AppSettings.needsRestart(key))
            page.toast(qsTr("Saved. Takes effect after a restart."), "", null)
        return problem === ""
    }
    function formatBytes(bytes) {
        const b = Number(bytes) || 0
        if (b >= 1073741824)
            return qsTr("%1 GB").arg((b / 1073741824).toFixed(1))
        if (b >= 1048576)
            return qsTr("%1 MB").arg(Math.round(b / 1048576))
        return qsTr("%1 KB").arg(Math.round(b / 1024))
    }
    function labelOf(options, value) {
        const o = options.find(x => x.value === value)
        return o ? o.label : ""
    }
    readonly property var wifiQualities: [
        { value: "auto", label: qsTr("Best available"), description: qsTr("The highest quality YouTube offers for the song") },
        { value: "normal", label: qsTr("Normal") },
        { value: "low", label: qsTr("Low"), description: qsTr("Uses the least data") }
    ]
    readonly property var mobileQualities: [
        { value: "low", label: qsTr("Low"), description: qsTr("About 22 MB an hour") },
        { value: "normal", label: qsTr("Normal"), description: qsTr("About 58 MB an hour") },
        { value: "high", label: qsTr("High"), description: qsTr("About 115 MB an hour") },
        { value: "auto", label: qsTr("Same as on Wi-Fi") }
    ]
    readonly property var downloadQualities: [
        { value: "normal", label: qsTr("Normal"), description: qsTr("Smaller files") },
        { value: "high", label: qsTr("High"), description: qsTr("Best quality, about twice the space") }
    ]
    readonly property var crossfades: [0, 3, 6, 9, 12].map(s => ({ value: s, label: s === 0 ? qsTr("Off") : qsTr("%1 seconds").arg(s) }))
    readonly property var cacheSizes: [256, 512, 1024, 2048, 5120, 10240].map(mb => ({ value: mb, label: mb >= 1024 ? qsTr("%1 GB").arg(mb / 1024) : qsTr("%1 MB").arg(mb) }))
    readonly property var motionSpeeds: [
        { value: "fast", label: qsTr("Fast") },
        { value: "normal", label: qsTr("Normal") },
        { value: "relaxed", label: qsTr("Relaxed") }
    ]
    function ask(key, title, options) {
        page.choiceRequested({ title: title, options: options, value: page.setting(key), onChosen: v => page.save(key, v) })
    }

    Flickable {
        id: list
        objectName: "settingsSectionList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: body.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Loader {
            id: body
            width: list.width
            sourceComponent: ({ account: accountSection, playback: playbackSection, data: dataSection, appearance: appearanceSection,
                                haptics: hapticsSection, jam: jamSection })[page.section] || playbackSection
        }
    }

    // --- Pieces ---
    /** A row that shows a choice's current value and opens the choice sheet. */
    component Choice: MListRow {
        property string key: ""
        property var options: []
        width: parent ? parent.width : 360
        size: "twoLine"
        leading: "none"
        showMore: false
        leftPadding: page.sideMargin
        rightPadding: page.sideMargin
        subtitle: page.labelOf(options, page.setting(key))
        onClicked: page.ask(key, title, options)
    }
    /** A switch bound to a boolean setting. */
    component Toggle: MSwitch {
        property string key: ""
        width: parent ? parent.width : 360
        leftPadding: page.sideMargin
        rightPadding: page.sideMargin
        checked: page.setting(key) === true
        onToggled: if (!page.save(key, checked)) checked = Qt.binding(() => page.setting(key) === true)
    }
    /** A secondary note under a group. */
    component Note: MText {
        width: parent ? parent.width : 360
        leftPadding: page.sideMargin
        rightPadding: page.sideMargin
        topPadding: MTokens.space.xs
        bottomPadding: MTokens.space.s
        role: "body"
        secondary: true
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        Accessible.ignored: false
    }
    /** An action row (no ⋮). */
    component Action: MListRow {
        width: parent ? parent.width : 360
        size: subtitle !== "" ? "twoLine" : "oneLine"
        leading: iconName !== "" ? "icon" : "none"
        showMore: false
        leftPadding: page.sideMargin
        rightPadding: page.sideMargin
    }

    // --- Account ---
    Component {
        id: accountSection
        Column {
            objectName: "section_account"
            Component.onCompleted: if (EngineBridge.signedIn) EngineBridge.refreshAccounts()
            Item {
                width: parent.width
                height: Math.max(88, who.implicitHeight + 2 * MTokens.space.l)
                Rectangle {
                    id: avatar
                    x: page.sideMargin
                    anchors.verticalCenter: parent.verticalCenter
                    width: 56
                    height: 56
                    radius: 28
                    color: Theme.accent
                    MText {
                        anchors.centerIn: parent
                        visible: EngineBridge.signedIn && EngineBridge.accountName !== ""
                        role: "title"
                        text: EngineBridge.accountName.charAt(0).toUpperCase()
                        color: Theme.accentText
                    }
                    Icon {
                        anchors.centerIn: parent
                        visible: !EngineBridge.signedIn || EngineBridge.accountName === ""
                        name: "person"
                        size: MTokens.icon
                        color: Theme.accentText
                    }
                }
                Column {
                    id: who
                    anchors.left: avatar.right
                    anchors.leftMargin: MTokens.space.l
                    anchors.right: parent.right
                    anchors.rightMargin: page.sideMargin
                    anchors.verticalCenter: parent.verticalCenter
                    MText {
                        objectName: "accountName"
                        width: parent.width
                        role: "titleSmall"
                        text: EngineBridge.signedIn ? (EngineBridge.accountName || qsTr("Signed in")) : qsTr("Not signed in")
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MText {
                        width: parent.width
                        visible: text !== ""
                        role: "body"
                        secondary: true
                        text: EngineBridge.signedIn ? [EngineBridge.accountHandle, EngineBridge.premium ? qsTr("Premium") : ""].filter(s => s).join(" · ") : ""
                        wrapMode: Text.Wrap
                    }
                }
            }
            Note {
                text: EngineBridge.signedIn
                      ? (EngineBridge.backend === "native" ? qsTr("Playing natively.") : qsTr("Using YouTube's own player: %1").arg(EngineBridge.backendReason))
                      : qsTr("Sign in with your Google account to play full songs, see your library and edit playlists.")
            }
            Item {
                width: parent.width
                height: signButton.height + MTokens.space.s
                MButton {
                    id: signButton
                    objectName: EngineBridge.signedIn ? "signOut" : "signIn"
                    x: page.sideMargin
                    variant: EngineBridge.signedIn ? "tonal" : "filled"
                    iconName: EngineBridge.signedIn ? "" : "person"
                    text: EngineBridge.signedIn ? qsTr("Sign out") : qsTr("Sign in")
                    onClicked: {
                        if (!EngineBridge.signedIn) {
                            EngineBridge.signIn()
                            return
                        }
                        page.confirmRequested({
                            title: qsTr("Sign out?"),
                            body: qsTr("This signs out every account in this session and deletes it from this phone (Google signs them all out together). Downloads stay, but full songs need you to sign in again."),
                            acceptText: qsTr("Sign out"),
                            destructive: true,
                            onAccepted: () => EngineBridge.signOut()
                        })
                    }
                }
            }
            MSettingsHeader {
                visible: EngineBridge.signedIn && EngineBridge.accounts.length > 1
                text: qsTr("Switch account")
                sideMargin: page.sideMargin
            }
            Repeater {
                model: EngineBridge.signedIn ? EngineBridge.accounts.map((a, i) => Object.assign({ row: i }, a)).filter(a => a.removed !== true) : []
                delegate: Action {
                    required property var modelData
                    readonly property int accountIndex: modelData.row
                    objectName: "account_" + accountIndex
                    visible: EngineBridge.accounts.length > 1
                    height: visible ? implicitHeight : 0
                    leading: "avatar"
                    artworkUrl: modelData.photo || ""
                    title: modelData.name
                    subtitle: [modelData.brand ? qsTr("Brand account") : qsTr("Google account"), modelData.handle || ""].filter(s => s).join(" · ")
                    enabled: !modelData.disabled && !EngineBridge.switchingAccount
                    Accessible.name: modelData.selected ? qsTr("%1, current account").arg(modelData.name) : qsTr("Switch to %1").arg(modelData.name)
                    onClicked: if (!modelData.selected) EngineBridge.switchAccount(accountIndex)
                    trailing: Icon {
                        name: "check"
                        size: MTokens.icon
                        color: Theme.accent
                        opacity: modelData.selected ? 1 : 0
                    }
                }
            }
        }
    }

    // --- Playback ---
    Component {
        id: playbackSection
        Column {
            objectName: "section_playback"
            Toggle {
                objectName: "set_normalize"
                key: "playback.normalize"
                text: qsTr("Level the volume")
                description: qsTr("Songs play at about the same loudness")
            }
            Toggle {
                objectName: "set_gapless"
                key: "playback.gapless"
                text: qsTr("Gapless playback")
                description: qsTr("No pause between songs that run into each other")
            }
            Choice {
                objectName: "set_crossfade"
                key: "playback.crossfade_seconds"
                title: qsTr("Crossfade")
                options: page.crossfades
            }
            MSettingsHeader { text: qsTr("Lyrics"); sideMargin: page.sideMargin }
            Toggle {
                objectName: "set_lrclib"
                key: "lyrics.lrclib"
                text: qsTr("Synced lyrics from LRCLIB")
                description: qsTr("Sends the song's title and artist to lrclib.net when YouTube has no timed lyrics")
            }
        }
    }

    // --- Data and downloads ---
    Component {
        id: dataSection
        Column {
            objectName: "section_data"
            Component.onCompleted: AppSettings.refreshCache()
            MSettingsHeader { text: qsTr("Streaming"); sideMargin: page.sideMargin }
            Choice {
                objectName: "set_wifiQuality"
                key: "playback.quality"
                title: qsTr("Audio quality on Wi-Fi")
                options: page.wifiQualities
            }
            Choice {
                objectName: "set_mobileQuality"
                key: "network.mobile_quality"
                title: qsTr("Audio quality on mobile data")
                options: page.mobileQualities
            }
            Toggle {
                objectName: "set_mobilePrefetch"
                key: "network.mobile_prefetch"
                text: qsTr("Load the next song ahead on mobile data")
                description: qsTr("Smoother skips; uses more data")
            }
            MSettingsHeader { text: qsTr("Downloads"); sideMargin: page.sideMargin }
            Toggle {
                objectName: "set_wifiOnly"
                key: "downloads.wifi_only"
                text: qsTr("Download on Wi-Fi only")
                description: qsTr("Downloads wait for Wi-Fi instead of using mobile data")
            }
            Choice {
                objectName: "set_downloadQuality"
                key: "downloads.quality"
                title: qsTr("Download quality")
                options: page.downloadQualities
            }
            Action {
                objectName: "removeDownloads"
                iconName: "remove"
                title: qsTr("Remove all downloads")
                subtitle: Actions.downloads.length === 0 ? qsTr("Nothing downloaded")
                          : qsTr("%n songs", "", Actions.downloads.length) + (AppSettings.cacheInfo.available ? " · " + page.formatBytes(AppSettings.cacheInfo.pinnedBytes) : "")
                enabled: Actions.downloads.length > 0
                onClicked: page.confirmRequested({
                    title: qsTr("Remove all downloads?"),
                    body: qsTr("Downloaded songs are deleted from this phone and won't play offline. Your library and playlists stay."),
                    acceptText: qsTr("Remove"),
                    destructive: true,
                    onAccepted: () => {
                        for (const d of Actions.downloads.slice())
                            Actions.setDownloaded({ videoId: d.videoId, title: d.title }, false)
                    }
                })
            }
            MSettingsHeader { text: qsTr("Storage"); sideMargin: page.sideMargin }
            Choice {
                objectName: "set_cacheSize"
                key: "cache.max_mb"
                title: qsTr("Cache size limit")
                options: page.cacheSizes
            }
            Action {
                objectName: "clearCache"
                iconName: "close"
                title: qsTr("Clear the audio cache")
                subtitle: AppSettings.cacheInfo.available
                          ? qsTr("%1 in %n songs", "", AppSettings.cacheInfo.cacheCount || 0).arg(page.formatBytes(AppSettings.cacheInfo.cacheBytes))
                          : qsTr("The audio cache isn't available")
                enabled: AppSettings.cacheInfo.available === true
                onClicked: page.confirmRequested({
                    title: qsTr("Clear the audio cache?"),
                    body: qsTr("Songs you played are deleted from this phone. Your downloads are kept."),
                    acceptText: qsTr("Clear"),
                    destructive: true,
                    onAccepted: () => AppSettings.clearCache()
                })
            }
            Note {
                text: qsTr("Songs you play are kept encrypted on this phone so replays start instantly and use no data. When the cache is full, the songs played longest ago go first. Downloads never count against it.")
            }
        }
    }

    // --- Appearance ---
    Component {
        id: appearanceSection
        Column {
            objectName: "section_appearance"
            Action {
                objectName: "openThemes"
                iconName: "palette"
                title: qsTr("Themes")
                subtitle: {
                    const t = ThemeManager.themes.find(x => x.id === ThemeManager.currentId)
                    return t ? t.name : qsTr("Edited theme")
                }
                onClicked: page.nav.go("themes", { title: qsTr("Themes") })
            }
            MSwitch {
                objectName: "set_followSystem"
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                text: qsTr("Follow the system's dark theme")
                description: qsTr("A light theme in light mode, your dark theme in dark mode")
                checked: ThemeManager.followSystem
                onToggled: ThemeManager.followSystem = checked
            }
            MSettingsHeader { text: qsTr("Motion"); sideMargin: page.sideMargin }
            Toggle {
                objectName: "set_animations"
                key: "ui.motion.enabled"
                text: qsTr("Animations")
                description: MobilePlatform.animatorScale === 0 ? qsTr("Off: the phone's \"Remove animations\" is on") : qsTr("Page transitions and the player's motion")
                enabled: MobilePlatform.animatorScale !== 0
            }
            Choice {
                objectName: "set_motionSpeed"
                key: "ui.motion.speed"
                title: qsTr("Animation speed")
                options: page.motionSpeeds
                enabled: page.setting("ui.motion.enabled") === true && MobilePlatform.animatorScale !== 0
            }
            Note { text: qsTr("Text size follows the phone's font size setting.") }
        }
    }

    // --- Haptics ---
    Component {
        id: hapticsSection
        Column {
            objectName: "section_haptics"
            Toggle {
                objectName: "set_haptics"
                key: "mobile.haptics"
                text: qsTr("Haptic feedback")
                description: qsTr("A short vibration on long-press, skips, toggles and pull to refresh")
            }
            Note {
                text: MobilePlatform.screenReaderActive
                      ? qsTr("TalkBack is on, so Unrecorded leaves vibration to TalkBack.")
                      : qsTr("The phone's own \"Touch feedback\" setting can turn these off for every app.")
            }
        }
    }

    // --- Jam ---
    Component {
        id: jamSection
        Column {
            objectName: "section_jam"
            readonly property string choice: AppSettings.revision >= 0 ? AppSettings.jamServerChoice() : "auto"
            readonly property var servers: [{ value: "auto", label: qsTr("Automatic"), description: qsTr("Whichever of our servers answers fastest") }]
                .concat(AppSettings.jamServers().map(s => ({ value: s.id, label: s.label })))
                .concat(choice === "custom" ? [{ value: "custom", label: qsTr("Your own server"), description: page.setting("jam.server_url") || "" }] : [])
            Action {
                objectName: "set_jamServer"
                title: qsTr("Jam server")
                subtitle: page.labelOf(parent.servers, parent.choice)
                onClicked: page.choiceRequested({ title: title, options: parent.servers, value: parent.choice, onChosen: v => page.save("jam.server", v) })
            }
            Note {
                text: qsTr("Listen together. Links from friends on another of our servers still work. Your own server is set up in Unrecorded on a computer.")
            }
        }
    }
}
