import QtQuick
import QtQuick.Dialogs
import YtmDesktop

// Settings (plan 7.12). Every control is bound to one AppSettings key (settings.json through the
// engine's Settings store); AppSettings validates, saves and applies it. Keys marked "after a
// restart" are read by main() into EngineOptions at startup.
Flickable {
    id: page
    property var router: null

    clip: true
    contentHeight: column.implicitHeight + Theme.spacing.xxl * 2
    boundsBehavior: Flickable.StopAtBounds

    Component.onCompleted: {
        AppSettings.refreshOutputDevices()
        AppSettings.refreshCache()
        Actions.refreshDownloads()
    }

    /** Saves a value and toasts the reason if it was refused. */
    function save(key, value) {
        const problem = AppSettings.setValue(key, value)
        if (problem !== "")
            EngineBridge.showToast(problem)
        else if (AppSettings.needsRestart(key))
            EngineBridge.showToast(qsTr("Saved. Takes effect after a restart."))
        return problem === ""
    }
    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }
    function formatBytes(bytes) {
        const n = Number(bytes || 0)
        if (n >= 1024 * 1024 * 1024) return qsTr("%1 GB").arg((n / (1024 * 1024 * 1024)).toFixed(1))
        if (n >= 1024 * 1024) return qsTr("%1 MB").arg(Math.round(n / (1024 * 1024)))
        return qsTr("%1 KB").arg(Math.round(n / 1024))
    }

    // One titled section card.
    component Section: Column {
        property string title
        default property alias content: body.data
        width: column.width
        spacing: Theme.spacing.m
        Label { role: "headline"; text: parent.title }
        Rectangle {
            width: parent.width
            height: body.implicitHeight + Theme.spacing.l * 2
            radius: Theme.radius.l
            color: Theme.surface
            Column {
                id: body
                x: Theme.spacing.l
                y: Theme.spacing.l
                width: parent.width - Theme.spacing.l * 2
                spacing: Theme.spacing.m
            }
        }
    }
    // A label + note on the left, a control on the right.
    component Row2: Item {
        id: row2
        property string title
        property string note: ""
        property bool restart: false
        /** Optional explanation behind an "i" next to the title (InfoButton). */
        property string info: ""
        default property alias control: slot.data
        width: parent ? parent.width : 400
        // The row's title names its control for screen readers; the note describes it (9.8).
        Component.onCompleted: {
            // The control itself, or the first named-able control inside a Row (field + Save button).
            let controls = []
            for (let i = 0; i < slot.children.length; ++i) {
                const c = slot.children[i]
                if ("accessibleName" in c)
                    controls.push(c)
                else
                    for (let j = 0; j < c.children.length; ++j)
                        if ("accessibleName" in c.children[j]) { controls.push(c.children[j]); break }
            }
            for (const c of controls) {
                if (c.accessibleName === "")
                    c.accessibleName = row2.title
                if (row2.note !== "" && !c.Accessible.description)
                    c.Accessible.description = row2.note
            }
        }
        height: Math.max(texts.implicitHeight, slot.childrenRect.height)
        Column {
            id: texts
            anchors.left: parent.left
            anchors.right: slot.left
            anchors.rightMargin: Theme.spacing.l
            anchors.verticalCenter: parent.verticalCenter
            Row {
                spacing: Theme.spacing.xs
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, texts.width - (rowInfo.visible ? rowInfo.width + Theme.spacing.xs : 0))
                    text: row2.title
                }
                InfoButton {
                    id: rowInfo
                    anchors.verticalCenter: parent.verticalCenter
                    visible: row2.info !== ""
                    explanation: row2.info
                    topic: row2.title
                }
            }
            Label {
                width: parent.width
                visible: text !== ""
                role: "caption"
                secondary: true
                wrapMode: Text.Wrap
                text: row2.note + (row2.restart ? (row2.note !== "" ? " " : "") + qsTr("Applies after a restart.") : "")
            }
        }
        Item {
            id: slot
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: childrenRect.width
            height: childrenRect.height
        }
    }


    // A global shortcut (9.2): click, press the keys; Esc cancels. Conflicts show as such.
    component HotkeyRow: Row2 {
        id: hotkeyRow
        property string action
        readonly property string status: Desktop.revision >= 0 ? Desktop.hotkeyStatus(action) : "off"
        readonly property string chord: page.setting("hotkeys." + action) || ""
        note: status === "conflict" ? qsTr("Another program already uses this shortcut. Pick a different one.")
              : status === "invalid" ? qsTr("That isn't a valid shortcut.")
              : status === "active" ? qsTr("Works everywhere in Windows.") : ""
        Row {
            spacing: Theme.spacing.s
            Rectangle {
                width: 200
                height: 36
                radius: Theme.radius.s
                color: Theme.surfaceRaised
                border.width: capture.armed || hotkeyRow.status === "conflict" ? 2 : 1
                border.color: capture.armed ? Theme.accent : hotkeyRow.status === "conflict" ? Theme.danger : Theme.divider
                Label {
                    anchors.centerIn: parent
                    secondary: !capture.armed && hotkeyRow.chord === ""
                    text: capture.armed ? qsTr("Press a shortcut…") : (hotkeyRow.chord !== "" ? hotkeyRow.chord : qsTr("Not set"))
                }
                Item {
                    id: capture
                    /**
                     * Listening for a chord. Only after Enter, Space or a click: a focused but idle
                     * field lets Tab through, so it is never a keyboard trap (9.8, WCAG 2.1.2).
                     */
                    property bool armed: false
                    anchors.fill: parent
                    activeFocusOnTab: true
                    onActiveFocusChanged: if (!activeFocus) armed = false
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Shortcut for %1").arg(hotkeyRow.title)
                    Accessible.description: armed ? qsTr("Press the new shortcut, or Esc to cancel") : qsTr("Enter to record a new shortcut")
                    Accessible.onPressAction: armed = true
                    FocusRing { shown: capture.activeFocus && !capture.armed; radius: Theme.radius.s + 2 }
                    Keys.onPressed: (event) => {
                        if (!armed) {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) {
                                armed = true
                                event.accepted = true
                            }
                            return // Tab, arrows and the rest go on as usual
                        }
                        event.accepted = true
                        if (event.key === Qt.Key_Escape) { armed = false; return }
                        if ([Qt.Key_Control, Qt.Key_Shift, Qt.Key_Alt, Qt.Key_Meta, Qt.Key_AltGr].indexOf(event.key) >= 0)
                            return // wait for the actual key
                        const result = Desktop.chordFromKey(event.key, event.modifiers)
                        if (result.error !== "")
                            EngineBridge.showToast(result.error)
                        else
                            page.save("hotkeys." + hotkeyRow.action, result.chord)
                        armed = false
                    }
                }
                MouseArea { anchors.fill: parent; onClicked: { capture.forceActiveFocus(); capture.armed = true } }
            }
            Button {
                variant: "text"
                text: qsTr("Clear")
                enabled: hotkeyRow.chord !== ""
                onClicked: page.save("hotkeys." + hotkeyRow.action, "")
            }
        }
    }

    Column {
        id: column
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: Math.min(page.width - Theme.spacing.xl * 2, 880)
        spacing: Theme.spacing.xl

        Label { role: "display"; text: qsTr("Settings") }

        // --- 13.6 / 13.9 AI and MCP (own page) ---
        Section {
            title: qsTr("AI")
            Row2 {
                title: qsTr("AI and MCP")
                note: Ai.mcpEnabled ? qsTr("AI apps may connect. Every change needs your approval.") : qsTr("Off. Connect Claude or another MCP app to your music.")
                Button {
                    objectName: "openAiSettings"
                    text: qsTr("Open")
                    variant: "tonal"
                    onClicked: page.router.go("ai", {})
                }
            }
        }

        // --- 7.12.1 Account ---
        Section {
            title: qsTr("Account")
            Item {
                width: parent.width
                height: 72
                Artwork {
                    id: avatar
                    width: 64
                    height: 64
                    anchors.verticalCenter: parent.verticalCenter
                    round: true
                    url: EngineBridge.signedIn ? EngineBridge.accountPhoto : ""
                    sizePx: 128
                }
                Column {
                    anchors.left: avatar.right
                    anchors.leftMargin: Theme.spacing.l
                    anchors.right: accountButtons.left
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    Row {
                        spacing: Theme.spacing.s
                        Label {
                            role: "title"
                            text: EngineBridge.signedIn ? (EngineBridge.accountName || qsTr("Signed in")) : qsTr("Not signed in")
                        }
                        Rectangle {
                            visible: EngineBridge.signedIn && EngineBridge.premium
                            anchors.verticalCenter: parent.verticalCenter
                            width: badge.implicitWidth + Theme.spacing.m
                            height: badge.implicitHeight + 4
                            radius: height / 2
                            color: Theme.accent
                            Label { id: badge; anchors.centerIn: parent; role: "caption"; color: Theme.accentText; text: qsTr("Premium") }
                        }
                    }
                    Label { visible: EngineBridge.signedIn && text !== ""; secondary: true; text: EngineBridge.accountHandle }
                    Label {
                        secondary: true
                        role: "caption"
                        width: parent.width
                        wrapMode: Text.Wrap
                        text: EngineBridge.signedIn
                              ? (EngineBridge.backend === "native" ? qsTr("Playing natively.") : qsTr("Using YouTube's own player: %1").arg(EngineBridge.backendReason))
                              : qsTr("Sign in with your Google account to play full songs, see your library and edit playlists.")
                    }
                }
                Row {
                    id: accountButtons
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.spacing.s
                    Button { visible: !EngineBridge.signedIn; text: qsTr("Sign in"); iconName: "person"; onClicked: EngineBridge.signIn() }
                    Button { visible: EngineBridge.signedIn; variant: "tonal"; text: qsTr("Sign out"); onClicked: signOutConfirm.open() }
                }
            }

            // 1.7.3: the session's Google accounts and brand accounts. Each identity keeps its own
            // library, queue and history; the audio cache is shared.
            Column {
                id: accountSwitcher
                visible: EngineBridge.signedIn
                width: parent.width
                spacing: Theme.spacing.xs
                Component.onCompleted: if (EngineBridge.signedIn) EngineBridge.refreshAccounts()
                Item {
                    width: parent.width
                    height: switcherTitle.implicitHeight
                    Label { id: switcherTitle; role: "title"; text: qsTr("Switch account") }
                    Button {
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: EngineBridge.accountsLoading ? qsTr("Loading…") : qsTr("Refresh")
                        enabled: !EngineBridge.accountsLoading
                        onClicked: EngineBridge.refreshAccounts()
                    }
                }
                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    secondary: true
                    text: qsTr("Accounts signed in to the same Google session, and their brand accounts. Each keeps its own library, queue and listening history.")
                }
                // v13: the default account opens at every start while it is signed in; otherwise the last one used does.
                Item {
                    width: parent.width
                    height: Math.max(defaultNote.implicitHeight, clearDefaultButton.implicitHeight)
                    Label {
                        id: defaultNote
                        anchors.left: parent.left
                        anchors.right: clearDefaultButton.left
                        anchors.rightMargin: Theme.spacing.m
                        anchors.verticalCenter: parent.verticalCenter
                        wrapMode: Text.Wrap
                        role: "caption"
                        secondary: true
                        text: !EngineBridge.hasDefaultAccount ? qsTr("No default account: Unrecorded opens the account you used last.")
                              : EngineBridge.defaultAccountName !== "" ? qsTr("Unrecorded opens %1 at every start while it is signed in.").arg(EngineBridge.defaultAccountName)
                              : qsTr("Your default account isn't in this session; Unrecorded opens the account you used last.")
                    }
                    Button {
                        id: clearDefaultButton
                        objectName: "clearDefaultButton"
                        visible: EngineBridge.hasDefaultAccount
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: qsTr("Clear default")
                        Accessible.name: qsTr("Clear the default account")
                        onClicked: EngineBridge.clearDefaultAccount()
                    }
                }
                Repeater {
                    model: EngineBridge.accounts
                    delegate: Item {
                        required property var modelData
                        required property int index
                        width: accountSwitcher.width
                        // v16: removed accounts are listed under "Removed from Unrecorded" below.
                        visible: modelData.removed !== true
                        height: visible ? 52 : 0
                        Artwork {
                            id: rowAvatar
                            x: modelData.brand ? Theme.spacing.xl : 0
                            width: 36
                            height: 36
                            anchors.verticalCenter: parent.verticalCenter
                            round: true
                            url: modelData.photo
                            sizePx: 72
                        }
                        Column {
                            anchors.left: rowAvatar.right
                            anchors.leftMargin: Theme.spacing.m
                            anchors.right: rowAction.left
                            anchors.rightMargin: Theme.spacing.m
                            anchors.verticalCenter: parent.verticalCenter
                            Label { width: parent.width; text: modelData.name }
                            Label {
                                width: parent.width
                                role: "caption"
                                secondary: true
                                text: [modelData.brand ? qsTr("Brand account") : qsTr("Google account %1").arg(modelData.authUser + 1), modelData.handle, modelData.byline]
                                      .filter((s) => s !== "").join(" · ")
                            }
                        }
                        Row {
                            id: rowAction
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: Theme.spacing.s
                            // v13: the account Unrecorded opens whenever it is signed in.
                            Rectangle {
                                objectName: "defaultBadge"
                                visible: modelData.isDefault === true
                                anchors.verticalCenter: parent.verticalCenter
                                width: defaultBadgeText.implicitWidth + Theme.spacing.m
                                height: defaultBadgeText.implicitHeight + 4
                                radius: height / 2
                                color: "transparent"
                                border.width: 1
                                border.color: Theme.accent
                                Accessible.role: Accessible.StaticText
                                Accessible.name: qsTr("%1 is your default account").arg(modelData.name)
                                Label { id: defaultBadgeText; anchors.centerIn: parent; role: "caption"; color: Theme.accent; text: qsTr("Default") }
                            }
                            Button {
                                objectName: "setDefaultButton"
                                visible: modelData.isDefault !== true && modelData.canBeDefault === true
                                anchors.verticalCenter: parent.verticalCenter
                                variant: "text"
                                text: qsTr("Set as default")
                                Accessible.name: qsTr("Make %1 your default account").arg(modelData.name)
                                onClicked: EngineBridge.setDefaultAccount(index)
                            }
                            Row {
                                id: currentMark
                                visible: modelData.selected
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: Theme.spacing.xs
                                Icon { name: "check"; size: 18; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
                                Label { text: qsTr("Current"); secondary: true; anchors.verticalCenter: parent.verticalCenter }
                            }
                            Button {
                                id: switchButton
                                visible: !modelData.selected
                                anchors.verticalCenter: parent.verticalCenter
                                variant: "tonal"
                                text: qsTr("Switch")
                                enabled: !modelData.disabled && !EngineBridge.switchingAccount
                                Accessible.name: qsTr("Switch to %1").arg(modelData.name)
                                onClicked: EngineBridge.switchAccount(index)
                            }
                            // v16: sign out of an account without switching to it first.
                            Button {
                                objectName: "removeAccountButton"
                                visible: modelData.canRemove === true
                                anchors.verticalCenter: parent.verticalCenter
                                variant: "text"
                                text: qsTr("Remove")
                                enabled: !EngineBridge.switchingAccount
                                Accessible.name: qsTr("Remove %1 from Unrecorded").arg(modelData.name)
                                onClicked: {
                                    removeAccountConfirm.row = index
                                    removeAccountConfirm.accountName = modelData.name
                                    removeAccountConfirm.open()
                                }
                            }
                        }
                    }
                }
                // v16: accounts removed from Unrecorded, with "Add back".
                Column {
                    id: removedAccounts
                    objectName: "removedAccounts"
                    width: parent.width
                    spacing: Theme.spacing.xs
                    visible: EngineBridge.accounts.some((a) => a.removed === true)
                    Label { role: "title"; text: qsTr("Removed from Unrecorded"); topPadding: Theme.spacing.s }
                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        role: "caption"
                        secondary: true
                        text: qsTr("Google keeps these signed in to this PC's browser session (it has no way to sign out of only one account). Unrecorded doesn't use them. To end Google's session for them too, sign out above and sign back in with only the accounts you want.")
                    }
                    Repeater {
                        model: EngineBridge.accounts
                        delegate: Item {
                            required property var modelData
                            required property int index
                            width: removedAccounts.width
                            visible: modelData.removed === true
                            height: visible ? 44 : 0
                            Label {
                                anchors.left: parent.left
                                anchors.right: addBack.left
                                anchors.rightMargin: Theme.spacing.m
                                anchors.verticalCenter: parent.verticalCenter
                                elide: Text.ElideRight
                                secondary: true
                                text: modelData.name + (modelData.handle !== "" ? "  " + modelData.handle : "")
                            }
                            Button {
                                id: addBack
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                variant: "text"
                                text: qsTr("Add back")
                                Accessible.name: qsTr("Add %1 back to Unrecorded").arg(modelData.name)
                                onClicked: EngineBridge.restoreAccount(index)
                            }
                        }
                    }
                }
            }
        }

        // --- 7.12.2 Playback ---
        Section {
            title: qsTr("Playback")
            Row2 {
                title: qsTr("Audio quality")
                info: qsTr("Best available streams the highest bitrate your account gets: 256 kbps with Premium. Lower settings use less data at some cost in detail.")
                restart: true
                Select {
                    model: [{ value: "auto", label: qsTr("Best available (256k with Premium)") }, { value: "normal", label: qsTr("Normal (128k)") }, { value: "low", label: qsTr("Data saver (48k)") }]
                    selectedValue: page.setting("playback.quality")
                    onPicked: (v) => page.save("playback.quality", v)
                }
            }
            Row2 {
                title: qsTr("Preferred codec")
                info: qsTr("AAC and Opus are the two formats YouTube Music streams. At the same bitrate they sound alike; Opus is slightly more efficient. Automatic picks the best one the player can decode.")
                note: qsTr("The native player decodes AAC today; Opus is used once supported.")
                restart: true
                Select {
                    model: [{ value: "auto", label: qsTr("Automatic") }, { value: "aac", label: qsTr("AAC") }, { value: "opus", label: qsTr("Opus") }]
                    selectedValue: page.setting("playback.codec")
                    onPicked: (v) => page.save("playback.codec", v)
                }
            }
            Toggle {
                width: parent.width
                text: qsTr("Loudness normalisation (stable volume)")
                info: qsTr("Evens out the volume between songs using the loudness YouTube measures for each track, so a quiet ballad and a loud single play at a similar level. A limiter keeps peaks from clipping.")
                checked: page.setting("playback.normalize") === true
                onToggled: page.save("playback.normalize", checked)
            }
            Toggle {
                width: parent.width
                text: qsTr("Gapless playback")
                info: qsTr("Starts the next song the instant the current one ends, with no silence between them. It matters for live albums and DJ mixes where tracks flow into each other. Built-in player only: a song played through the YouTube web player (signed out, or a song only it can play) switches with a short gap, and during a Jam it is off so every listener changes song together.")
                checked: page.setting("playback.gapless") === true
                onToggled: page.save("playback.gapless", checked)
            }
            Toggle {
                width: parent.width
                text: qsTr("Find synced lyrics on LRCLIB (sends the title and artist to lrclib.net)")
                checked: page.setting("lyrics.lrclib") === true
                onToggled: page.save("lyrics.lrclib", checked)
            }
            Row2 {
                title: qsTr("Crossfade")
                info: qsTr("Fades the end of one song into the start of the next over this many seconds, at most half the length of the shorter song. Off plays them back to back (gapless when that is on). Built-in player only: songs played through the YouTube web player switch without a fade, and during a Jam it is off so every listener changes song together.")
                note: Math.round(crossfadeSlider.liveValue) === 0 ? qsTr("Off") : qsTr("%1 s").arg(Math.round(crossfadeSlider.liveValue))
                Slider {
                    id: crossfadeSlider
                    width: 260
                    from: 0
                    to: 12
                    stepSize: 1
                    value: Number(page.setting("playback.crossfade_seconds") || 0)
                    onValueChanged: if (Math.round(value) !== Number(page.setting("playback.crossfade_seconds") || 0)) page.save("playback.crossfade_seconds", Math.round(value))
                    Accessible.name: qsTr("Crossfade seconds")
                }
            }
            Row2 {
                title: qsTr("Output device")
                restart: true
                Select {
                    width: 320
                    model: AppSettings.outputDevices.map(d => ({ value: d.id, label: d.name }))
                    selectedValue: page.setting("playback.output_device")
                    onPicked: (v) => page.save("playback.output_device", v)
                }
            }
            Toggle {
                width: parent.width
                text: qsTr("Exclusive mode (bypasses the Windows mixer; other apps go silent) · after a restart")
                info: qsTr("Gives Unrecorded sole use of the audio device, so Windows doesn't resample or mix the sound on its way out. Other apps can't play audio while it is on.")
                checked: page.setting("playback.exclusive") === true
                onToggled: page.save("playback.exclusive", checked)
            }
        }

        // --- Visualizer background (UI polish 2026-11-27, ADR-0161) ---
        Section {
            title: qsTr("Visualizer")
            Toggle {
                width: parent.width
                text: qsTr("Show a visualizer behind the app while music plays")
                checked: page.setting("visualizer.enabled") === true
                onToggled: page.save("visualizer.enabled", checked)
            }
            Row2 {
                title: qsTr("Style")
                enabled: page.setting("visualizer.enabled") === true
                Select {
                    model: [{ value: "aurora", label: qsTr("Aurora") }, { value: "bars", label: qsTr("Mirrored bars") },
                            { value: "radial", label: qsTr("Radial") }, { value: "waves", label: qsTr("Waves") }]
                    selectedValue: page.setting("visualizer.style")
                    onPicked: (v) => page.save("visualizer.style", v)
                }
            }
            Row2 {
                title: qsTr("Intensity")
                info: qsTr("How strongly the visualizer reacts to the music: higher values give bigger, brighter movement.")
                note: qsTr("%1 %").arg(Math.round(intensitySlider.liveValue))
                enabled: page.setting("visualizer.enabled") === true
                Slider {
                    id: intensitySlider
                    width: 260
                    from: 0
                    to: 100
                    stepSize: 5
                    value: Number(page.setting("visualizer.intensity") || 0)
                    onValueChanged: if (Math.round(value) !== Number(page.setting("visualizer.intensity") || 0)) page.save("visualizer.intensity", Math.round(value))
                    Accessible.name: qsTr("Visualizer intensity")
                }
            }
            Row2 {
                title: qsTr("Full-screen background")
                note: qsTr("Behind Now Playing and full-screen lyrics.")
                Select {
                    model: [{ value: "visualizer", label: qsTr("Visualizer") }, { value: "cover", label: qsTr("Cover art") }]
                    selectedValue: page.setting("visualizer.fullscreen_background")
                    onPicked: (v) => page.save("visualizer.fullscreen_background", v)
                }
            }
            Label {
                width: parent.width
                role: "caption"
                secondary: true
                wrapMode: Text.Wrap
                text: (PlayerBridge.source === "fallback" ? qsTr("Playing through YouTube's own player right now: ") : "")
                      + qsTr("YouTube's own player (the fallback) gives the app no audio to analyse, so the visualizer shows a gentle idle animation there. With Windows animation effects off it is a still gradient. It stops while the window is minimised.")
            }
        }

        // --- 7.12.3 Cache and downloads ---
        Section {
            title: qsTr("Storage")
            Row2 {
                title: qsTr("Cache size limit")
                info: qsTr("Songs you play are kept encrypted on this PC so replays start instantly and work offline. When the cache is full, the songs played longest ago are removed first. Downloads never count against it.")
                note: AppSettings.cacheInfo.available
                      ? qsTr("Cache: %1 in %2 songs. Downloads: %3 in %4 songs, on top of the limit and never removed.")
                            .arg(page.formatBytes(AppSettings.cacheInfo.cacheBytes)).arg(AppSettings.cacheInfo.cacheCount)
                            .arg(page.formatBytes(AppSettings.cacheInfo.pinnedBytes)).arg(AppSettings.cacheInfo.downloadCount)
                      : qsTr("The audio cache isn't available.")
                Select {
                    model: [256, 512, 1024, 2048, 5120, 10240, 20480, 51200].map(mb => ({ value: mb, label: mb >= 1024 ? qsTr("%1 GB").arg(mb / 1024) : qsTr("%1 MB").arg(mb) }))
                    selectedValue: page.setting("cache.max_mb")
                    onPicked: (v) => page.save("cache.max_mb", v)
                }
            }
            Row2 {
                title: qsTr("Location")
                note: AppSettings.cacheInfo.directory || ""
                Button {
                    variant: "tonal"
                    text: qsTr("Clear cache")
                    enabled: AppSettings.cacheInfo.available === true
                    onClicked: clearConfirm.open()
                }
            }
            Label { role: "title"; text: qsTr("Downloads (%1)").arg(Actions.downloads.length) }
            Label {
                visible: Actions.downloads.length === 0
                secondary: true
                role: "caption"
                text: qsTr("Use “Download” in a song's menu to keep it for offline listening.")
            }
            Repeater {
                model: Actions.downloads
                delegate: Item {
                    required property var modelData
                    width: parent.width
                    height: 48
                    Artwork { id: dlArt; width: 40; height: 40; anchors.verticalCenter: parent.verticalCenter; url: parent.modelData.thumbnail || ""; sizePx: 120; radius: Theme.radius.s }
                    Column {
                        anchors.left: dlArt.right
                        anchors.leftMargin: Theme.spacing.m
                        anchors.right: unpin.left
                        anchors.verticalCenter: parent.verticalCenter
                        Label { width: parent.width; text: parent.parent.modelData.title }
                        Label {
                            width: parent.width
                            role: "caption"
                            secondary: true
                            text: [parent.parent.modelData.artistsText || "", page.formatBytes(parent.parent.modelData.bytes)].filter(s => s !== "").join(" · ")
                        }
                    }
                    Button {
                        id: unpin
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: qsTr("Remove")
                        onClicked: Actions.setDownloaded({ videoId: parent.modelData.videoId, title: parent.modelData.title }, false)
                    }
                }
            }
        }

        // --- 7.12.4 Library, startup, appearance, Jam ---
        Section {
            title: qsTr("General")
            Row2 {
                title: qsTr("Migrate from Spotify")
                note: qsTr("Bring your Spotify songs and playlists over, with no song limit, and optionally keep both in sync.")
                Button {
                    objectName: "openMigrationButton"
                    variant: "tonal"
                    text: qsTr("Migrate & sync")
                    onClicked: if (page.router) page.router.go("migrate", {})
                }
            }
            Row2 {
                title: qsTr("Sync the library")
                note: qsTr("Also when you come back to the app after a few minutes. Signing in and switching accounts always sync. F5 syncs now.")
                Select {
                    model: [{ value: 0, label: qsTr("Manually") }, { value: 15, label: qsTr("Every 15 minutes") }, { value: 30, label: qsTr("Every 30 minutes") },
                            { value: 60, label: qsTr("Every hour") }, { value: 180, label: qsTr("Every 3 hours") }, { value: 360, label: qsTr("Every 6 hours") },
                            { value: 1440, label: qsTr("Once a day") }]
                    selectedValue: page.setting("library.sync_interval_minutes")
                    onPicked: (v) => page.save("library.sync_interval_minutes", v)
                }
            }
            Row2 {
                title: qsTr("Start on")
                Select {
                    model: [{ value: "home", label: qsTr("Home") }, { value: "explore", label: qsTr("Explore") }, { value: "library", label: qsTr("Library") }]
                    selectedValue: page.setting("startup.page")
                    onPicked: (v) => page.save("startup.page", v)
                }
            }
            Row2 {
                title: qsTr("Library opens on")
                info: qsTr("The tab the Library page shows each time you open it.")
                Select {
                    objectName: "libraryDefaultTabSelect"
                    model: [{ value: "playlists", label: qsTr("Playlists") }, { value: "songs", label: qsTr("Songs") }, { value: "albums", label: qsTr("Albums") },
                            { value: "artists", label: qsTr("Artists") }, { value: "subscriptions", label: qsTr("Subscriptions") }]
                    selectedValue: page.setting("library.default_tab")
                    onPicked: (v) => page.save("library.default_tab", v)
                }
            }
            // On a playlist or album page the title-bar search filters that list (ADR-0038).
            Toggle {
                objectName: "playlistFallbackToggle"
                width: parent.width
                text: qsTr("When nothing matches in a playlist, search YouTube Music automatically")
                info: qsTr("On a playlist or album page the search box filters that list. With this on, a search with no matches there searches all of YouTube Music instead.")
                checked: page.setting("search.playlistFallbackToGlobal") === true
                onToggled: page.save("search.playlistFallbackToGlobal", checked)
            }
            Row2 {
                title: qsTr("Themes and skins")
                note: qsTr("Current theme: %1").arg(Theme.name)
                Button { variant: "tonal"; text: qsTr("Open Appearance"); onClicked: if (page.router) page.router.go("themes", {}) }
            }
            Row2 {
                id: jamRow
                // ADR-0186: "auto" measures each built-in server once and uses the faster; joins try
                // every built-in server, so links work across regions. "custom" = jam.server_url.
                readonly property string choice: AppSettings.revision >= 0 ? AppSettings.jamServerChoice() : "auto"
                title: qsTr("Jam server")
                note: jamRow.choice !== "custom" ? qsTr("Listen together. Auto uses whichever of our servers answers fastest; links from friends on the other one still work.")
                      : jamField.error ? AppSettings.validateJamServerUrl(jamField.text.trim())
                      : qsTr("Your own Unrecorded Jam server (https:// or wss://; ws:// only for localhost). Everyone in a Jam must use the same one.")
                Column {
                    spacing: Theme.spacing.s
                    Select {
                        objectName: "jamServerSelect"
                        model: [{ value: "auto", label: qsTr("Auto (lowest latency)") }]
                               .concat(AppSettings.jamServers().map(s => ({ value: s.id, label: s.label })))
                               .concat([{ value: "custom", label: qsTr("Custom server") }])
                        selectedValue: jamRow.choice
                        onPicked: (v) => page.save("jam.server", v)
                    }
                    Row {
                        visible: jamRow.choice === "custom"
                        spacing: Theme.spacing.s
                        TextField {
                            id: jamField
                            width: 300
                            placeholderText: qsTr("wss://jam.example.org")
                            text: page.setting("jam.server_url") || ""
                            error: AppSettings.validateJamServerUrl(text.trim()) !== ""
                            onAccepted: if (!error) page.save("jam.server_url", text.trim())
                        }
                        Button {
                            variant: "tonal"
                            text: qsTr("Save")
                            enabled: !jamField.error && jamField.text.trim() !== (page.setting("jam.server_url") || "")
                            onClicked: if (page.save("jam.server_url", jamField.text.trim())) EngineBridge.showToast(qsTr("Jam server saved"))
                        }
                    }
                    // ADR-0190: a custom server can be verified like ours by pinning its public key(s).
                    Row {
                        visible: jamRow.choice === "custom"
                        spacing: Theme.spacing.s
                        TextField {
                            id: jamKeyField
                            objectName: "jamServerKeyField"
                            width: 300
                            placeholderText: qsTr("Server key (optional)")
                            text: page.setting("jam.server_key") || ""
                            Accessible.name: qsTr("Jam server public key")
                            onAccepted: saveKey.clicked()
                        }
                        Button {
                            id: saveKey
                            variant: "tonal"
                            text: jamKeyField.text.trim() === "" && (page.setting("jam.server_key") || "") !== "" ? qsTr("Remove") : qsTr("Save")
                            enabled: jamKeyField.text.trim() !== (page.setting("jam.server_key") || "")
                            onClicked: if (page.save("jam.server_key", jamKeyField.text.trim()))
                                           EngineBridge.showToast(jamKeyField.text.trim() === "" ? qsTr("Server key removed: the server will show as unverified") : qsTr("Server key saved: the server must prove it before you join"))
                        }
                        InfoButton {
                            anchors.verticalCenter: parent.verticalCenter
                            topic: qsTr("Server key")
                            explanation: qsTr("Ask whoever runs the server for its public key (they get it with setup.sh --print-keys). With a key pinned, Unrecorded checks the server's signature before sending your name or anything else, and refuses a server that can't prove it. Two keys can be given, separated by a comma (current and next).")
                        }
                    }
                }
            }
        }

        // --- Design language and motion (ADR-0150, ADR-0152) ---
        Section {
            objectName: "motionSection"
            title: qsTr("Motion and layout")
            Toggle {
                objectName: "animationsToggle"
                width: parent.width
                text: A11y.reducedMotion ? qsTr("Animations (off: Windows \"Animation effects\" is off)") : qsTr("Animations")
                checked: page.setting("ui.motion.enabled") === true
                onToggled: page.save("ui.motion.enabled", checked)
            }
            Row2 {
                title: qsTr("Animation speed")
                note: qsTr("How quickly pages, panels and lists move. Every animation can be interrupted.")
                SegmentedControl {
                    objectName: "motionSpeed"
                    readonly property var values: ["fast", "normal", "relaxed"]
                    model: [qsTr("Fast"), qsTr("Normal"), qsTr("Relaxed")]
                    enabled: Theme.animationsEnabled
                    opacity: enabled ? 1 : 0.5
                    currentIndex: Math.max(0, values.indexOf(page.setting("ui.motion.speed")))
                    onActivated: (index) => page.save("ui.motion.speed", values[index])
                }
            }
            Toggle {
                objectName: "compactSidebarToggle"
                width: parent.width
                text: qsTr("Compact sidebar (icons only)")
                checked: page.setting("ui.sidebar.compact") === true
                onToggled: page.save("ui.sidebar.compact", checked)
            }
        }

        // --- 9.1 to 9.6 Windows integration ---
        Section {
            title: qsTr("Windows")
            Toggle {
                width: parent.width
                text: qsTr("Closing the window keeps Unrecorded running in the notification area")
                info: qsTr("Music keeps playing after you close the window; the app stays as an icon by the clock. Quit from that icon's menu.")
                checked: page.setting("windows.close_to_tray") === true
                onToggled: page.save("windows.close_to_tray", checked)
            }
            Toggle {
                width: parent.width
                text: qsTr("Start with Windows") + (page.setting("windows.close_to_tray") === true ? qsTr(" (in the notification area)") : qsTr(" (minimised)"))
                checked: page.setting("windows.autostart") === true
                onToggled: page.save("windows.autostart", checked)
            }
            Toggle {
                width: parent.width
                text: qsTr("Keep the PC awake while music plays (the screen can still turn off)")
                checked: page.setting("windows.prevent_sleep") === true
                onToggled: page.save("windows.prevent_sleep", checked)
            }
            Toggle {
                width: parent.width
                text: qsTr("Show a notification when the song changes (while the window isn't in front)")
                checked: page.setting("windows.track_toasts") === true
                onToggled: page.save("windows.track_toasts", checked)
            }
            Row2 {
                title: qsTr("Open unrecorded:// links with this app")
                info: qsTr("Lets links that start with unrecorded://, such as Jam invites, open straight in this app. Only your Windows account is affected, and turning it off removes the registration.")
                note: Desktop.protocolElsewhere ? qsTr("Registered for another copy of Unrecorded.")
                      : Desktop.protocolRegistered ? qsTr("Registered for your Windows account only.")
                      : qsTr("Off. Pasting a music.youtube.com link into the search box always works.")
                Row {
                    spacing: Theme.spacing.s
                    Button {
                        visible: Desktop.protocolRegistered
                        variant: "text"
                        text: qsTr("Remove")
                        onClicked: Desktop.unregisterProtocol()
                    }
                    Toggle {
                        checked: page.setting("windows.link_protocol") === true
                        onToggled: page.save("windows.link_protocol", checked)
                        Accessible.name: qsTr("Open unrecorded:// links with this app")
                    }
                }
            }
            Label { role: "title"; text: qsTr("Global shortcuts") }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                text: qsTr("They work while another program is in front. The keyboard's media keys always work and need no setup.")
            }
            HotkeyRow { action: "play_pause"; title: qsTr("Play / pause") }
            HotkeyRow { action: "next"; title: qsTr("Next song") }
            HotkeyRow { action: "previous"; title: qsTr("Previous song") }
            HotkeyRow { action: "like"; title: qsTr("Like / unlike") }
            HotkeyRow { action: "show_hide"; title: qsTr("Show / hide Unrecorded") }
            Label { role: "title"; text: qsTr("Discord") }
            Toggle {
                width: parent.width
                text: qsTr("Show what I'm listening to on Discord (song, artist, album, cover and time)")
                checked: page.setting("discord.enabled") === true
                onToggled: page.save("discord.enabled", checked)
            }
            Row2 {
                title: qsTr("Discord application id")
                note: {
                    const st = Desktop.revision >= 0 ? Desktop.discordStatus : "off"
                    if (discordField.error) return qsTr("A Discord application id is 17 to 20 digits.")
                    if (st === "connected") return qsTr("Connected to Discord.")
                    if (st === "notRunning") return qsTr("Discord isn't running (or refused the id). Retrying every 15 s.")
                    return qsTr("Leave empty to use Unrecorded's own. To use your own Discord application, paste its id.")
                }
                Row {
                    spacing: Theme.spacing.s
                    TextField {
                        id: discordField
                        width: 220
                        placeholderText: qsTr("Unrecorded (built in)")
                        text: page.setting("discord.client_id") || ""
                        error: text.trim() !== "" && !/^[0-9]{17,20}$/.test(text.trim())
                        onAccepted: if (!error) page.save("discord.client_id", text.trim())
                    }
                    Button {
                        variant: "tonal"
                        text: qsTr("Save")
                        enabled: !discordField.error && discordField.text.trim() !== (page.setting("discord.client_id") || "")
                        onClicked: page.save("discord.client_id", discordField.text.trim())
                    }
                }
            }
        }

        Section {
            title: qsTr("Keyboard shortcuts")
            Repeater {
                model: [
                    { keys: qsTr("Space"), what: qsTr("Play / pause") },
                    { keys: qsTr("Alt+Left, Alt+Right, mouse back/forward"), what: qsTr("Back / forward") },
                    { keys: qsTr("Ctrl+L, Ctrl+F, /"), what: qsTr("Search") },
                    { keys: qsTr("F5"), what: qsTr("Sync the library") },
                    { keys: qsTr("Enter"), what: qsTr("Play the focused song / open the focused item") },
                    { keys: qsTr("Menu key, right-click"), what: qsTr("Song and card actions") },
                    { keys: qsTr("Esc"), what: qsTr("Close a menu or dialog, clear the search") },
                ]
                delegate: Item {
                    required property var modelData
                    width: parent.width
                    height: 28
                    Label { anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter; text: parent.modelData.what }
                    Label { anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; secondary: true; text: parent.modelData.keys }
                }
            }
        }

        // --- Developer (UI polish 2026-11-27) ---
        Section {
            objectName: "developerSection"
            title: qsTr("Developer")
            Row2 {
                title: qsTr("Tooltip delay")
                info: qsTr("How long the pointer has to rest on a button before its tooltip appears. Info buttons like this one show at once when clicked.")
                note: Math.round(tooltipDelaySlider.liveValue) === 0 ? qsTr("Instant") : qsTr("%1 ms").arg(Math.round(tooltipDelaySlider.liveValue))
                Slider {
                    id: tooltipDelaySlider
                    objectName: "tooltipDelaySlider"
                    width: 260
                    from: 0
                    to: 2000
                    stepSize: 50
                    value: Number(page.setting("ui.tooltip_delay_ms") ?? 700)
                    onValueChanged: if (Math.round(value) !== Number(page.setting("ui.tooltip_delay_ms") ?? 700)) page.save("ui.tooltip_delay_ms", Math.round(value))
                    Accessible.name: qsTr("Tooltip delay in milliseconds")
                }
            }
        }

        Section {
            title: qsTr("Logs")
            Row2 {
                title: qsTr("Log folder")
                note: AppSettings.logsDirectory
                Button { variant: "tonal"; iconName: "folder"; text: qsTr("Open"); onClicked: if (!AppSettings.openLogsFolder()) EngineBridge.showToast(qsTr("Couldn't open the logs folder")) }
            }
            // 9.9: a redacted zip for bug reports (ADR-0055). Nothing is uploaded.
            Row2 {
                title: qsTr("Diagnostic bundle")
                note: qsTr("Saves a zip with versions, a settings summary, recent logs and crash reports, redacted again (cookies, tokens, e-mails, your account name and profile folder). Nothing is uploaded; the path goes to the clipboard.")
                Button {
                    variant: "tonal"
                    iconName: "download"
                    text: AppSettings.diagnosticsBusy ? qsTr("Saving…") : qsTr("Save diagnostic bundle")
                    enabled: !AppSettings.diagnosticsBusy
                    Accessible.description: qsTr("Choose a folder for a redacted zip of logs and crash reports")
                    onClicked: bundleFolder.open()
                }
            }
            Label { role: "caption"; secondary: true; text: qsTr("Detail per area. Logs never contain cookies or tokens.") }
            Flow {
                width: parent.width
                spacing: Theme.spacing.m
                Repeater {
                    model: AppSettings.revision >= 0 ? AppSettings.logCategories() : []
                    delegate: Row {
                        required property var modelData
                        spacing: Theme.spacing.s
                        width: 270
                        Label { width: 100; anchors.verticalCenter: parent.verticalCenter; text: String(parent.modelData.name).replace(/^Log/, "") }
                        Select {
                            width: 160
                            model: ["trace", "debug", "info", "warning", "error", "critical"].map(l => ({ value: l, label: l.charAt(0).toUpperCase() + l.slice(1) }))
                            selectedValue: parent.modelData.level
                            onPicked: (v) => {
                                const problem = AppSettings.setLogLevel(parent.modelData.name, v)
                                if (problem !== "") EngineBridge.showToast(problem)
                            }
                        }
                    }
                }
            }
        }

        Section {
            title: qsTr("About")
            Label { text: qsTr("Unrecorded %1 · engine API v%2").arg(AppSettings.appVersion).arg(EngineBridge.apiVersion) }
            Label { secondary: true; text: qsTr("© 2026 Unsigned Hub") }
            // 9.10.3: notify only; nothing is ever downloaded or installed by the app.
            Toggle {
                width: parent.width
                text: qsTr("Check for updates once a day (asks GitHub for the latest release; nothing is downloaded)")
                checked: page.setting("updates.check") === true
                onToggled: page.save("updates.check", checked)
            }
            Row {
                spacing: Theme.spacing.s
                Button { variant: "tonal"; text: qsTr("Check now"); enabled: !Updates.checking; onClicked: Updates.check(true) }
                Button { visible: Updates.available; text: qsTr("View release"); onClicked: Updates.openReleasePage() }
                Label { anchors.verticalCenter: parent.verticalCenter; secondary: true; text: Updates.status }
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("Licensed under the PolyForm Noncommercial License 1.0.0. Not affiliated with or endorsed by YouTube or Google.")
            }
            Label { role: "title"; text: qsTr("Third-party software") }
            // From docs/DEPENDENCIES.md: what ships in the app (test-only and build tools left out).
            Repeater {
                model: [
                    { name: "Qt 6.12.1", license: "LGPL-3.0" },
                    { name: "FFmpeg 9.1 (decoders only)", license: "LGPL-2.1-or-later" },
                    { name: "libcurl 8.23.0", license: "curl" },
                    { name: "nghttp2 1.71.0", license: "MIT" },
                    { name: "brotli 1.2.1", license: "MIT" },
                    { name: "zlib 1.4", license: "Zlib" },
                    { name: "nlohmann/json 3.12.0", license: "MIT" },
                    { name: "valijson 1.1.4", license: "BSD-2-Clause" },
                    { name: "SQLite 3.54.1", license: qsTr("Public domain") },
                    { name: "quickjs-ng 0.18.0+", license: "MIT" },
                    { name: "yt-dlp-ejs 0.8.0 (meriyah, astring)", license: "Unlicense (ISC, MIT)" },
                    { name: "miniaudio 0.11.25", license: qsTr("Public domain / MIT-0") },
                    { name: "Microsoft Edge WebView2 SDK 1.0.4370.26", license: "BSD-3-Clause" },
                    { name: "Windows Implementation Libraries (WIL)", license: "MIT" },
                ]
                delegate: Item {
                    required property var modelData
                    width: parent.width
                    height: 24
                    Label { anchors.left: parent.left; text: parent.modelData.name }
                    Label { anchors.right: parent.right; secondary: true; text: parent.modelData.license }
                }
            }
        }
    }

    Dialog {
        id: removeAccountConfirm
        objectName: "removeAccountConfirm"
        property int row: -1
        property string accountName: ""
        title: qsTr("Remove %1?").arg(accountName)
        acceptText: qsTr("Remove")
        destructive: true
        Label {
            width: 440
            wrapMode: Text.Wrap
            text: qsTr("%1 leaves Unrecorded: it won't be in the account menu, and its library copy, queue and listening history on this PC are deleted. You stay in the account you're using.\n\nGoogle can't sign out of a single account, so it stays signed in to this PC's browser session until you sign out of all accounts. You can add it back any time.").arg(removeAccountConfirm.accountName)
        }
        onAccepted: EngineBridge.removeAccount(row)
    }
    Dialog {
        id: signOutConfirm
        title: qsTr("Sign out?")
        acceptText: qsTr("Sign out")
        destructive: true
        Label { width: 420; wrapMode: Text.Wrap; text: qsTr("This signs out every account in this session and deletes it from this PC (Google signs them all out together). Downloads stay, but full songs need you to sign in again.") }
        onAccepted: EngineBridge.signOut()
    }
    FolderDialog {
        id: bundleFolder
        title: qsTr("Save the diagnostic bundle in")
        onAccepted: AppSettings.saveDiagnosticBundle(selectedFolder)
    }
    Dialog {
        id: clearConfirm
        title: qsTr("Clear the audio cache?")
        acceptText: qsTr("Clear")
        destructive: true
        Label { width: 420; wrapMode: Text.Wrap; text: qsTr("Songs you played are deleted from this PC. Your downloads are kept.") }
        onAccepted: AppSettings.clearCache()
    }
}
