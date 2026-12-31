pragma ComponentBehavior: Bound
import QtQuick
import YtmDesktop

// The account sheet (14.5.2, MOBILE_UX.md "Navigation model"): the avatar's sheet, where the
// destinations the bar leaves out live: Settings, History, Themes, Liner Notes, Jam, Devices.
// Rare, so they sit up top (out of the thumb's way) behind one tap.
// 14.4.2: the session's accounts (1.7.3): tap one to switch, ⋮ for "Set as default" (1.7.4) and
// "Remove"; "Add another account"; signed out, "Sign in" and (Android) "Import cookies.txt".
// The sheet only asks: the shell runs the action (EngineBridge), so tests can feed `accounts`.
MBottomSheet {
    id: sheet
    title: qsTr("Account")
    property string accountName: ""
    /** EngineBridge.accounts rows (names, handles, flags; never ids). */
    property var accounts: EngineBridge.accounts
    property bool signedIn: EngineBridge.signedIn
    /** A switch is running: rows wait. */
    property bool switching: EngineBridge.switchingAccount
    /** Android's sign-in screen can import a cookies.txt (14.4.3). */
    property bool canImportCookies: EngineBridge.canImportCookies
    /** The rows shown: not removed from Unrecorded, each with its `accounts` index as `row`. */
    readonly property var shownAccounts: (signedIn && accounts ? accounts : []).map((a, i) => Object.assign({ row: i }, a)).filter(a => a.removed !== true)
    /** Accounts removed from Unrecorded (still in Google's session), offered back. */
    readonly property var removedAccounts: (signedIn && accounts ? accounts : []).map((a, i) => Object.assign({ row: i }, a)).filter(a => a.removed === true)
    /** An entry was chosen: "settings", "history", "themes", "liner", "jam", "devices". */
    signal chosen(string key)
    /** Switch to `accounts[row]` (1.7.3). */
    signal switchRequested(int row)
    /** ⋮ on `accounts[row]`: default (1.7.4) and remove. */
    signal accountActionsRequested(int row, Item anchor)
    signal signInRequested()
    signal addAccountRequested()
    signal importCookiesRequested()
    /** Add a removed account back (v16). */
    signal restoreRequested(int row)

    onOpenedChanged: if (opened && signedIn) EngineBridge.refreshAccounts()

    Component {
        id: checkMark
        Icon {
            objectName: "currentAccountCheck"
            name: "check"
            size: MTokens.icon
            color: Theme.accent
        }
    }

    Item {
        width: sheet.contentArea.width
        height: Math.max(72, who.implicitHeight + 2 * MTokens.space.m)
        Rectangle {
            id: avatar
            x: MTokens.space.xl
            anchors.verticalCenter: parent.verticalCenter
            width: 48
            height: 48
            radius: 24
            color: Theme.accent
            MText {
                anchors.centerIn: parent
                visible: sheet.accountName !== ""
                role: "title"
                text: sheet.accountName.charAt(0).toUpperCase()
                color: Theme.accentText
            }
            Icon {
                anchors.centerIn: parent
                visible: sheet.accountName === ""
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
            anchors.rightMargin: MTokens.space.xl
            anchors.verticalCenter: parent.verticalCenter
            MText {
                width: parent.width
                role: "titleSmall"
                text: sheet.accountName !== "" ? sheet.accountName : qsTr("Not signed in")
                wrapMode: Text.Wrap
                maximumLineCount: 2
                Accessible.role: Accessible.Heading
                Accessible.name: text
                Accessible.ignored: false
            }
            MText {
                width: parent.width
                role: "caption"
                secondary: true
                text: sheet.accountName !== "" ? qsTr("YouTube Music account") : qsTr("Sign in to see your library")
                wrapMode: Text.Wrap
            }
        }
    }
    Rectangle { width: sheet.contentArea.width; height: 1; color: Theme.hairline }
    // --- Accounts (14.4.2) ---
    Repeater {
        model: sheet.shownAccounts
        delegate: MListRow {
            required property var modelData
            objectName: "accountRow_" + modelData.row
            width: sheet.contentArea.width
            size: "twoLine"
            leading: "avatar"
            leftPadding: modelData.brand ? MTokens.space.xl + MTokens.space.l : MTokens.space.xl
            artworkUrl: modelData.photo || ""
            title: modelData.name
            subtitle: [modelData.brand ? qsTr("Brand account") : qsTr("Google account"), modelData.handle || "",
                       modelData.isDefault === true ? qsTr("Default") : ""].filter(s => s !== "").join(" · ")
            enabled: !modelData.disabled && !sheet.switching
            dimmed: modelData.disabled === true
            showMore: modelData.canBeDefault === true || modelData.isDefault === true || modelData.canRemove === true
            Accessible.name: (modelData.selected ? qsTr("%1, current account").arg(modelData.name) : qsTr("Switch to %1").arg(modelData.name))
                             + (modelData.isDefault === true ? qsTr(", default account") : "")
            trailing: modelData.selected ? checkMark : null
            onClicked: if (!modelData.selected) sheet.switchRequested(modelData.row)
            onMoreRequested: anchor => sheet.accountActionsRequested(modelData.row, anchor)
        }
    }
    Repeater {
        model: sheet.removedAccounts
        delegate: MListRow {
            required property var modelData
            objectName: "removedRow_" + modelData.row
            width: sheet.contentArea.width
            size: "twoLine"
            leading: "avatar"
            leftPadding: MTokens.space.xl
            artworkUrl: modelData.photo || ""
            title: modelData.name
            subtitle: qsTr("Removed from Unrecorded · tap to add back")
            dimmed: true
            showMore: false
            enabled: !sheet.switching
            Accessible.name: qsTr("Add %1 back to Unrecorded").arg(modelData.name)
            onClicked: sheet.restoreRequested(modelData.row)
        }
    }
    MListRow {
        objectName: "account_add"
        visible: sheet.signedIn
        height: visible ? implicitHeight : 0
        width: sheet.contentArea.width
        size: "oneLine"
        leftPadding: MTokens.space.xl
        iconName: "add"
        title: qsTr("Add another account")
        showMore: false
        enabled: !sheet.switching
        onClicked: sheet.addAccountRequested()
    }
    MListRow {
        objectName: "account_signin"
        visible: !sheet.signedIn
        height: visible ? implicitHeight : 0
        width: sheet.contentArea.width
        size: "oneLine"
        leftPadding: MTokens.space.xl
        iconName: "person"
        title: qsTr("Sign in")
        showMore: false
        onClicked: sheet.signInRequested()
    }
    MListRow {
        objectName: "account_cookies"
        visible: !sheet.signedIn && sheet.canImportCookies
        height: visible ? implicitHeight : 0
        width: sheet.contentArea.width
        size: "twoLine"
        leading: "icon"
        leftPadding: MTokens.space.xl
        iconName: "folder"
        title: qsTr("Import cookies.txt")
        subtitle: qsTr("Sign in with a browser's cookie export")
        showMore: false
        onClicked: sheet.importCookiesRequested()
    }
    Rectangle { width: sheet.contentArea.width; height: 1; color: Theme.hairline }
    Repeater {
        model: [
            { key: "settings", icon: "settings", label: qsTr("Settings") },
            { key: "history", icon: "history", label: qsTr("History") },
            { key: "themes", icon: "palette", label: qsTr("Themes") },
            { key: "liner", icon: "liner-notes", label: qsTr("Liner Notes") },
            { key: "jam", icon: "jam", label: qsTr("Jam") },
            { key: "devices", icon: "devices", label: qsTr("Devices") }
        ]
        delegate: MListRow {
            required property var modelData
            objectName: "account_" + modelData.key
            width: sheet.contentArea.width
            size: "oneLine"
            leftPadding: MTokens.space.xl
            iconName: modelData.icon
            title: modelData.label
            showMore: false
            onClicked: sheet.chosen(modelData.key)
        }
    }
}
