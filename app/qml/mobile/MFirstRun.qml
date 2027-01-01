pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// The phone's first run (14.5.7, MOBILE_UX.md "Desktop surfaces": onboarding, ADR-0329): three
// steps before the shell, shown once. 1. sign in (or not now), 2. data choices (the same keys as
// Settings > Data and downloads), 3. what keeps playback alive: the battery restriction and the
// notification permission, each with the system page that changes it. Every step can be skipped;
// finishing or skipping sets `mobile.first_run_done`. Back goes one step back, then leaves the
// app (it stays in the background, like the shell's last Back).
FocusScope {
    id: root
    /** 0 sign in, 1 data, 2 battery and notifications. */
    property int step: 0
    readonly property int stepCount: 3
    /** The last sign-in attempt failed with this message ("" otherwise). */
    property string signInProblem: ""
    property bool signingIn: false
    /** The flow is done (finished or skipped): the app shows the shell. */
    signal finished()

    readonly property real insetTop: Math.max(MobilePlatform.insetTop, SafeArea.margins.top)
    readonly property real insetBottom: Math.max(MobilePlatform.insetBottom, SafeArea.margins.bottom)
    readonly property real insetLeft: Math.max(MobilePlatform.insetLeft, SafeArea.margins.left)
    readonly property real insetRight: Math.max(MobilePlatform.insetRight, SafeArea.margins.right)
    readonly property real sideMargin: MTokens.margin(MTokens.sizeClass(width))

    readonly property var mobileQualities: [
        { value: "low", label: qsTr("Low"), description: qsTr("About 22 MB an hour") },
        { value: "normal", label: qsTr("Normal"), description: qsTr("About 58 MB an hour") },
        { value: "high", label: qsTr("High"), description: qsTr("About 115 MB an hour") }
    ]
    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }

    function next() {
        if (step < stepCount - 1) {
            step += 1
            MobilePlatform.haptic("virtualKey")
        } else {
            finish()
        }
    }
    /** One Back press: the previous step, or leave the app from the first. Returns what it did. */
    function back() {
        if (step > 0) {
            step -= 1
            return "step"
        }
        MobilePlatform.moveTaskToBack()
        return "leave"
    }
    function finish() {
        AppSettings.setValue("mobile.first_run_done", true)
        MobilePlatform.haptic("confirm")
        root.finished()
    }
    function signIn() {
        signInProblem = ""
        signingIn = true
        EngineBridge.signIn()
    }

    focus: true
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Welcome")

    Rectangle { anchors.fill: parent; color: Theme.background }

    Connections {
        target: EngineBridge
        function onSignInFinished(ok, message) {
            root.signingIn = false
            if (ok) {
                if (root.step === 0)
                    root.next()
            } else {
                root.signInProblem = message || qsTr("Couldn't sign in. Try again, or later from the account menu.")
            }
        }
    }

    Shortcut {
        sequences: ["Back", "Esc"]
        context: Qt.WindowShortcut
        onActivated: root.back()
    }

    // Header: progress dots and Skip.
    Item {
        id: header
        x: root.insetLeft + root.sideMargin
        y: root.insetTop
        width: parent.width - x - root.insetRight - root.sideMargin
        height: MTokens.topAppBarHeight
        Row {
            objectName: "firstRunDots"
            anchors.verticalCenter: parent.verticalCenter
            spacing: MTokens.space.s
            Accessible.role: Accessible.StaticText
            Accessible.name: qsTr("Step %1 of %2").arg(root.step + 1).arg(root.stepCount)
            Repeater {
                model: root.stepCount
                Rectangle {
                    required property int index
                    width: index === root.step ? 24 : 8
                    height: 8
                    radius: 4
                    color: index <= root.step ? Theme.accent : Theme.divider
                    Behavior on width { NumberAnimation { duration: Theme.motion.fast; easing.type: Easing.OutCubic } }
                }
            }
        }
        MButton {
            objectName: "firstRunSkip"
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            variant: "text"
            text: qsTr("Skip")
            onClicked: root.finish()
        }
    }

    Flickable {
        id: body
        anchors.top: header.bottom
        anchors.bottom: footer.top
        x: root.insetLeft + root.sideMargin
        width: parent.width - x - root.insetRight - root.sideMargin
        contentHeight: pages.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        Item {
            id: pages
            width: Math.min(body.width, MTokens.sheetMaxWidth)
            x: (body.width - width) / 2
            height: Math.max(body.height, current.implicitHeight)
            readonly property Item current: [signInStep, dataStep, tipsStep][root.step]

            // --- 1. Sign in ---
            Column {
                id: signInStep
                objectName: "firstRunSignIn"
                width: parent.width
                visible: root.step === 0
                spacing: MTokens.space.l
                topPadding: MTokens.space.xl
                MText {
                    width: parent.width
                    role: "headline"
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: qsTr("Welcome to Unrecorded")
                    Accessible.ignored: false
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                MText {
                    width: parent.width
                    secondary: true
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: EngineBridge.signedIn
                          ? qsTr("Signed in as %1.").arg(EngineBridge.accountName)
                          : qsTr("Sign in with your YouTube Music account for your library, playlists and mixes. You can also listen signed out and sign in later from the account menu.")
                    Accessible.ignored: false
                    Accessible.name: text
                }
                MText {
                    objectName: "firstRunSignInProblem"
                    width: parent.width
                    visible: root.signInProblem !== ""
                    color: Theme.danger
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: root.signInProblem
                    Accessible.ignored: !visible
                    Accessible.role: Accessible.AlertMessage
                    Accessible.name: text
                }
            }

            // --- 2. Data choices ---
            Column {
                id: dataStep
                objectName: "firstRunData"
                width: parent.width
                visible: root.step === 1
                spacing: MTokens.space.m
                topPadding: MTokens.space.xl
                MText {
                    width: parent.width
                    role: "headline"
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: qsTr("Mobile data")
                    Accessible.ignored: false
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                MText {
                    width: parent.width
                    secondary: true
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: qsTr("How much data Unrecorded may use away from Wi-Fi. You can change this any time in Settings.")
                    Accessible.ignored: false
                    Accessible.name: text
                }
                MText {
                    width: parent.width
                    role: "titleSmall"
                    text: qsTr("Audio quality on mobile data")
                }
                MSegmented {
                    id: quality
                    objectName: "firstRunQuality"
                    width: parent.width
                    name: qsTr("Audio quality on mobile data")
                    model: root.mobileQualities.map(q => q.label)
                    currentIndex: Math.max(0, root.mobileQualities.findIndex(q => q.value === root.setting("network.mobile_quality")))
                    onActivated: index => AppSettings.setValue("network.mobile_quality", root.mobileQualities[index].value)
                }
                MText {
                    width: parent.width
                    secondary: true
                    role: "caption"
                    text: root.mobileQualities[quality.currentIndex].description
                }
                MSwitch {
                    objectName: "firstRunWifiOnly"
                    width: parent.width
                    leftPadding: 0
                    rightPadding: 0
                    text: qsTr("Download on Wi-Fi only")
                    description: qsTr("Downloads wait for Wi-Fi instead of using mobile data")
                    checked: root.setting("downloads.wifi_only") === true
                    onToggled: AppSettings.setValue("downloads.wifi_only", checked)
                }
                MSwitch {
                    objectName: "firstRunPrefetch"
                    width: parent.width
                    leftPadding: 0
                    rightPadding: 0
                    text: qsTr("Load the next song ahead on mobile data")
                    description: qsTr("Smoother skips; uses more data")
                    checked: root.setting("network.mobile_prefetch") === true
                    onToggled: AppSettings.setValue("network.mobile_prefetch", checked)
                }
            }

            // --- 3. Battery and notifications ---
            Column {
                id: tipsStep
                objectName: "firstRunTips"
                width: parent.width
                visible: root.step === 2
                spacing: MTokens.space.l
                topPadding: MTokens.space.xl
                MText {
                    width: parent.width
                    role: "headline"
                    wrapMode: Text.WordWrap
                    elide: Text.ElideNone
                    text: qsTr("Keep the music playing")
                    Accessible.ignored: false
                    Accessible.role: Accessible.Heading
                    Accessible.name: text
                }
                Tip {
                    objectName: "firstRunBattery"
                    ok: !MobilePlatform.batteryOptimized
                    title: ok ? qsTr("Battery: not restricted") : qsTr("Battery saving may stop playback")
                    detail: ok ? qsTr("Android lets Unrecorded keep playing in the background.")
                               : qsTr("Some phones stop apps in the background to save battery. Allow Unrecorded to run unrestricted so music doesn't cut out.")
                    actionText: qsTr("Open battery settings")
                    onAction: MobilePlatform.openSystemSettings("battery")
                }
                Tip {
                    objectName: "firstRunNotifications"
                    ok: MobilePlatform.notificationsAllowed
                    title: ok ? qsTr("Notifications: on") : qsTr("Notifications are off")
                    detail: ok ? qsTr("The player controls show in the notification shade and on the lock screen.")
                               : qsTr("Allow notifications to control playback from the notification shade and the lock screen.")
                    actionText: qsTr("Allow notifications")
                    onAction: MobilePlatform.requestNotifications()
                }
            }
        }
    }

    // Footer: the step's main action.
    Item {
        id: footer
        anchors.bottom: parent.bottom
        anchors.bottomMargin: root.insetBottom
        x: root.insetLeft + root.sideMargin
        width: parent.width - x - root.insetRight - root.sideMargin
        height: actions.implicitHeight + 2 * MTokens.space.l
        Row {
            id: actions
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: MTokens.space.s
            MButton {
                objectName: "firstRunSecondary"
                variant: "text"
                visible: root.step === 0 && !EngineBridge.signedIn
                text: qsTr("Not now")
                onClicked: root.next()
            }
            MButton {
                objectName: "firstRunPrimary"
                variant: "filled"
                enabled: !root.signingIn
                text: root.step === 0 && !EngineBridge.signedIn ? (root.signingIn ? qsTr("Signing in…") : qsTr("Sign in"))
                      : root.step === root.stepCount - 1 ? qsTr("Start listening") : qsTr("Continue")
                onClicked: root.step === 0 && !EngineBridge.signedIn ? root.signIn() : root.next()
            }
        }
    }

    /** One tip: a status line and, while not ok, the button that fixes it. */
    component Tip: Column {
        id: tip
        property bool ok: true
        property string title: ""
        property string detail: ""
        property string actionText: ""
        signal action()
        width: parent ? parent.width : 0
        spacing: MTokens.space.s
        Row {
            width: parent.width
            spacing: MTokens.space.m
            Icon {
                name: tip.ok ? "check" : "warning"
                size: MTokens.icon
                color: tip.ok ? Theme.accent : Theme.danger
                anchors.verticalCenter: parent.verticalCenter
            }
            MText {
                width: parent.width - MTokens.icon - MTokens.space.m
                role: "titleSmall"
                wrapMode: Text.WordWrap
                elide: Text.ElideNone
                text: tip.title
                Accessible.ignored: false
                Accessible.name: text
            }
        }
        MText {
            width: parent.width
            secondary: true
            wrapMode: Text.WordWrap
            elide: Text.ElideNone
            text: tip.detail
            Accessible.ignored: false
            Accessible.name: text
        }
        MButton {
            objectName: tip.objectName + "Action"
            visible: !tip.ok
            variant: "tonal"
            text: tip.actionText
            onClicked: tip.action()
        }
    }
}
