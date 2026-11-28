import QtQuick
import YtmDesktop

// The title bar's account menu (1.7.3): the session's Google and brand accounts with the active
// one checked, then account settings. Rows come from EngineBridge.accounts (names and handles
// only, no ids); a click switches by row index and the engine re-checks the list first.
ContextMenu {
    id: menu
    implicitWidth: 300
    /** Opens Settings (the title bar passes its router). */
    signal settingsRequested()

    onAboutToShow: EngineBridge.refreshAccounts()

    MenuItem {
        enabled: false
        visible: EngineBridge.accountsLoading && EngineBridge.accounts.length === 0
        text: qsTr("Loading accounts…")
    }
    Instantiator {
        model: EngineBridge.accounts
        delegate: MenuItem {
            required property var modelData
            required property int index
            // Brand accounts are indented under their Google account, as YouTube Music shows them.
            text: (modelData.brand ? "    " : "") + modelData.name + (modelData.handle !== "" ? "  " + modelData.handle : "")
            iconName: modelData.selected ? "check" : "person"
            // v13: the account Unrecorded opens at every start (set in Settings).
            badge: modelData.isDefault === true ? qsTr("Default") : ""
            enabled: !modelData.disabled && !EngineBridge.switchingAccount
            // v16: accounts removed from Unrecorded (Settings) are not offered here.
            visible: modelData.removed !== true
            height: visible ? implicitHeight : 0
            Accessible.name: (modelData.selected ? qsTr("%1, current account").arg(modelData.name)
                                                 : modelData.brand ? qsTr("Switch to the brand account %1").arg(modelData.name)
                                                                   : qsTr("Switch to %1").arg(modelData.name))
                             + (modelData.isDefault === true ? qsTr(", default account") : "")
            onTriggered: EngineBridge.switchAccount(index)
        }
        onObjectAdded: (index, object) => menu.insertItem(index + 1, object)
        onObjectRemoved: (index, object) => menu.removeItem(object)
    }
    MenuSeparator {}
    MenuItem {
        text: qsTr("Account settings")
        iconName: "settings"
        onTriggered: menu.settingsRequested()
    }
}
