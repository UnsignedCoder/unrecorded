import QtQuick
import YtmDesktop

// The sleep timer (14.8.3, MOBILE_UX.md "Now Playing", ADR-0346): Now Playing's ⋮ > Sleep timer.
// 5 to 60 minutes, the end of the song, or a custom length; "Turn off" while one runs. The engine
// fades the music out over the last 10 seconds and pauses (or stops after the song). Choosing
// starts the timer and closes the sheet. `player` is MPlayerSource (or MDemoPlayer in tests).
MBottomSheet {
    id: sheet
    objectName: "sleepTimerSheet"
    title: qsTr("Sleep timer")
    // Every choice at once: the sheet is only as tall as its rows (a half-height sheet hid the custom row).
    startFull: true
    property var player: null
    /** The custom length, minutes (the stepper; kept between openings). */
    property int customMinutes: 90
    readonly property var presets: [5, 10, 15, 30, 45, 60]
    readonly property bool running: player !== null && player.sleepTimerActive

    function start(minutes) {
        dismiss()
        if (player)
            player.startSleepTimer(minutes)
        MobilePlatform.haptic("confirm")
    }
    function endOfTrack() {
        dismiss()
        if (player)
            player.sleepAtEndOfTrack()
        MobilePlatform.haptic("confirm")
    }
    function turnOff() {
        dismiss()
        if (player)
            player.cancelSleepTimer()
    }
    function stepCustom(delta) {
        // 5-minute steps up to 2 hours, then 15-minute steps; 5 minutes to 12 hours.
        const step = (delta > 0 ? customMinutes >= 120 : customMinutes > 120) ? 15 : 5
        customMinutes = Math.max(5, Math.min(720, customMinutes + delta * step))
    }
    function minutesLabel(m) {
        // Every length offered is at least 5 minutes, so the plural forms are enough here.
        if (m < 60)
            return qsTr("%1 minutes").arg(m)
        const h = Math.floor(m / 60), rest = m % 60
        if (rest !== 0)
            return qsTr("%1 h %2 min").arg(h).arg(rest)
        return h === 1 ? qsTr("1 hour") : qsTr("%1 hours").arg(h)
    }

    MText {
        x: MTokens.space.xl
        width: sheet.contentArea.width - 2 * MTokens.space.xl
        role: "title"
        text: sheet.title
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        Accessible.role: Accessible.Heading
        Accessible.name: text
        Accessible.ignored: false
    }
    MText {
        objectName: "sleepTimerStatus"
        x: MTokens.space.xl
        width: sheet.contentArea.width - 2 * MTokens.space.xl
        visible: sheet.running
        role: "body"
        secondary: true
        wrapMode: Text.Wrap
        text: !sheet.running ? ""
              : sheet.player.sleepTimerMode === "endOfTrack" ? qsTr("Stops at the end of this song")
              : qsTr("Pauses in %1").arg(PlayerUi.formatTime(sheet.player.sleepTimerRemaining))
    }
    Item { width: 1; height: MTokens.space.s }
    Repeater {
        model: sheet.presets
        delegate: MListRow {
            required property int modelData
            objectName: "sleep_" + modelData
            width: sheet.contentArea.width
            size: "oneLine"
            leading: "none"
            title: sheet.minutesLabel(modelData)
            showMore: false
            leftPadding: MTokens.space.xl
            onClicked: sheet.start(modelData)
        }
    }
    MListRow {
        objectName: "sleep_endOfTrack"
        width: sheet.contentArea.width
        size: "oneLine"
        leading: "none"
        title: qsTr("End of song")
        showMore: false
        leftPadding: MTokens.space.xl
        onClicked: sheet.endOfTrack()
    }
    // Custom: − 1 h 30 min + Start
    MListRow {
        id: custom
        objectName: "sleep_custom"
        width: sheet.contentArea.width
        size: "oneLine"
        leading: "none"
        title: sheet.minutesLabel(sheet.customMinutes)
        showMore: false
        leftPadding: MTokens.space.xl
        rightPadding: MTokens.space.s
        Accessible.name: qsTr("Start a custom timer: %1").arg(title)
        onClicked: sheet.start(sheet.customMinutes)
        trailing: Row {
            MIconButton {
                objectName: "sleepCustomLess"
                iconName: "remove"
                text: qsTr("Shorter")
                enabled: sheet.customMinutes > 5
                onClicked: sheet.stepCustom(-1)
            }
            MIconButton {
                objectName: "sleepCustomMore"
                iconName: "add"
                text: qsTr("Longer")
                enabled: sheet.customMinutes < 720
                onClicked: sheet.stepCustom(1)
            }
        }
    }
    MListRow {
        objectName: "sleep_off"
        visible: sheet.running
        width: sheet.contentArea.width
        size: "oneLine"
        leading: "icon"
        iconName: "close"
        title: qsTr("Turn off timer")
        showMore: false
        leftPadding: MTokens.space.l
        onClicked: sheet.turnOff()
    }
    Item { width: 1; height: MTokens.space.s }
}
