import QtQuick
import YtmDesktop

// A confirmation (14.6.6): the phone's version of the desktop's confirm Dialog, as a bottom
// sheet (MOBILE_UX.md: no centred dialogs; the buttons sit where the thumb is). One lives in the
// shell's overlay layer; pages ask through their `confirmRequested(request)` signal:
//     { title, body, acceptText, destructive, onAccepted }
// Back, the scrim or Cancel close it without running anything.
MBottomSheet {
    id: sheet
    objectName: "confirmSheet"
    title: request ? request.title : ""
    property var request: null

    /** Shows `req` (a newer request replaces one still open). */
    function ask(req, origin) {
        request = req
        open(origin || null)
    }
    function accept() {
        const run = request ? request.onAccepted : null
        dismiss()
        if (typeof run === "function")
            run()
    }
    onClosed: Qt.callLater(() => { if (!sheet.opened) sheet.request = null })
    // A confirmation is the tapjacking target (PLATFORM_ANDROID.md "Tapjacking"): while one is
    // open, touches that pass under another app's window are dropped (ADR-0325).
    onOpenedChanged: MobilePlatform.filterObscuredTouchesFor("confirm", opened)
    Component.onDestruction: MobilePlatform.filterObscuredTouchesFor("confirm", false)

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
    Item { width: 1; height: MTokens.space.s }
    MText {
        objectName: "confirmBody"
        x: MTokens.space.xl
        width: sheet.contentArea.width - 2 * MTokens.space.xl
        visible: text !== ""
        role: "body"
        secondary: true
        text: sheet.request && sheet.request.body ? sheet.request.body : ""
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        Accessible.ignored: false
    }
    Item { width: 1; height: MTokens.space.l }
    Flow {
        x: MTokens.space.xl
        width: sheet.contentArea.width - 2 * MTokens.space.xl
        layoutDirection: Qt.RightToLeft
        spacing: MTokens.space.s
        MButton {
            objectName: "confirmAccept"
            variant: "filled"
            text: sheet.request && sheet.request.acceptText ? sheet.request.acceptText : qsTr("OK")
            // The accent fill for every confirm: Theme.danger isn't AA on every built-in (Nord), and
            // the title and label already say what goes ("Clear", "Sign out").
            onClicked: sheet.accept()
        }
        MButton {
            objectName: "confirmCancel"
            variant: "text"
            text: qsTr("Cancel")
            onClicked: sheet.dismiss()
        }
    }
    Item { width: 1; height: MTokens.space.l }
}
