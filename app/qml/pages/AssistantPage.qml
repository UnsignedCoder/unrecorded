import QtQuick
import YtmDesktop

// The built-in assistant (plan 13.7). Setup on the left (off by default; a provider, its
// address and model, the key, and that provider's data consent), the conversation on the right.
// Rendering rule: model text arrives as Assistant's SafeMarkdown output and is shown with
// Text.StyledText built by us (escaped, no <img>); links are `link:N` and open only after a
// dialog that shows the full URL. Keys go one way: the field is cleared right after saving.
Item {
    id: page
    required property var router
    signal toast(string text)

    readonly property var provider: {
        const list = Assistant.providers
        for (let i = 0; i < list.length; ++i)
            if (list[i].id === Assistant.selectedProvider)
                return list[i]
        return null
    }
    readonly property bool ready: Assistant.enabled && provider !== null && provider.consented
                                  && (!provider.needsKey || provider.hasKey) && provider.model !== ""
                                  && (!Assistant.localOnly || provider.local)

    Connections { target: Assistant; function onNotice(text) { page.toast(text) } }

    Flickable {
        id: setup
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: Math.min(380, parent.width * 0.4)
        contentHeight: setupColumn.implicitHeight + Theme.spacing.xxl
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: setupColumn
            x: Theme.spacing.xl
            y: Theme.spacing.l
            width: setup.width - Theme.spacing.xl * 1.5
            spacing: Theme.spacing.m
            Label { role: "display"; text: qsTr("Assistant") }
            Toggle {
                objectName: "assistantEnabled"
                width: parent.width
                text: qsTr("Use the assistant")
                checked: Assistant.enabled
                onToggled: Assistant.setEnabled(checked)
            }
            Toggle {
                objectName: "assistantLocalOnly"
                width: parent.width
                text: qsTr("Only models on this computer")
                checked: Assistant.localOnly
                onToggled: Assistant.setLocalOnly(checked)
            }
            Label { role: "title"; text: qsTr("Provider") }
            Select {
                id: providerSelect
                objectName: "assistantProvider"
                width: parent.width
                accessibleName: qsTr("Provider")
                model: Assistant.providers.map(p => ({ value: p.id, label: p.name }))
                selectedValue: Assistant.selectedProvider
                onPicked: (v) => { const e = Assistant.selectProvider(v); if (e !== "") page.toast(e) }
            }
            Column {
                width: parent.width
                spacing: Theme.spacing.s
                visible: page.provider !== null
                Label { role: "caption"; secondary: true; text: qsTr("Address") }
                TextField {
                    id: urlField
                    width: parent.width
                    accessibleName: qsTr("Provider address")
                    text: page.provider ? page.provider.baseUrl : ""
                }
                Label {
                    visible: page.provider !== null && page.provider.custom
                    width: parent.width
                    wrapMode: Text.Wrap
                    role: "caption"
                    color: Theme.danger
                    text: qsTr("Custom address: your messages, tool results and key go to whoever runs it.")
                }
                Label { role: "caption"; secondary: true; text: qsTr("Model") }
                TextField {
                    id: modelField
                    width: parent.width
                    accessibleName: qsTr("Model")
                    placeholderText: qsTr("Model id")
                    text: page.provider ? page.provider.model : ""
                }
                Button {
                    variant: "tonal"
                    text: qsTr("Save address and model")
                    onClicked: {
                        const e = Assistant.setEndpoint(page.provider.id, urlField.text, modelField.text)
                        page.toast(e !== "" ? e : qsTr("Saved"))
                    }
                }
                Column {
                    width: parent.width
                    spacing: Theme.spacing.s
                    visible: page.provider !== null && page.provider.needsKey
                    Label { role: "caption"; secondary: true; text: page.provider && page.provider.hasKey ? qsTr("API key: stored, encrypted on this computer") : qsTr("API key") }
                    TextField {
                        id: keyField
                        objectName: "assistantKey"
                        width: parent.width
                        accessibleName: qsTr("API key")
                        echoMode: TextInput.Password
                        placeholderText: page.provider && page.provider.hasKey ? qsTr("Replace the stored key") : qsTr("Paste your key")
                        inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                    }
                    Row {
                        spacing: Theme.spacing.s
                        Button {
                            variant: "tonal"
                            text: qsTr("Save key")
                            enabled: keyField.text.length > 0
                            onClicked: {
                                const e = Assistant.saveKey(page.provider.id, keyField.text)
                                keyField.text = "" // the key never stays in QML
                                page.toast(e !== "" ? e : qsTr("Key saved"))
                            }
                        }
                        Button {
                            variant: "text"
                            text: qsTr("Delete key")
                            visible: page.provider !== null && page.provider.hasKey
                            onClicked: Assistant.removeKey(page.provider.id)
                        }
                    }
                }
                Button {
                    objectName: "assistantConsent"
                    variant: page.provider && page.provider.consented ? "text" : "filled"
                    text: page.provider && page.provider.consented ? qsTr("Review what is sent") : qsTr("Review and allow what is sent")
                    onClicked: consent.open()
                }
                Button {
                    variant: "text"
                    visible: page.provider !== null && page.provider.consented
                    text: qsTr("Withdraw consent")
                    onClicked: Assistant.setConsent(page.provider.id, false)
                }
            }
            Label { role: "title"; text: qsTr("Spending") }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                secondary: true
                text: qsTr("This session $%1 of $%2 · this month $%3 of $%4. The assistant stops at either limit.")
                      .arg(Assistant.sessionUsd.toFixed(3)).arg(Assistant.sessionCapUsd.toFixed(2))
                      .arg(Assistant.monthUsd.toFixed(3)).arg(Assistant.monthlyCapUsd.toFixed(2))
            }
            Label {
                visible: !Assistant.toolsAttached
                width: parent.width
                wrapMode: Text.Wrap
                role: "caption"
                secondary: true
                text: qsTr("App tools (stats, search, queue) aren't connected yet: the assistant can only chat.")
            }
        }
    }

    Rectangle { anchors.left: setup.right; width: 1; height: parent.height; color: Theme.divider }

    Item {
        id: chat
        anchors.left: setup.right
        anchors.leftMargin: Theme.spacing.l
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.xl
        anchors.top: parent.top
        anchors.bottom: parent.bottom

        ListView {
            id: transcript
            objectName: "assistantTranscript"
            anchors.top: parent.top
            anchors.topMargin: Theme.spacing.l
            anchors.bottom: composer.top
            anchors.bottomMargin: Theme.spacing.m
            width: parent.width
            clip: true
            spacing: Theme.spacing.m
            model: Assistant.messages
            onCountChanged: positionViewAtEnd()
            footer: Text {
                // The answer being streamed: our escaped StyledText, never raw model text.
                textFormat: Text.StyledText
                width: transcript.width
                visible: text !== ""
                text: Assistant.streaming
                color: Theme.textPrimary
                font.family: Theme.fontFamily
                font.pixelSize: Theme.font.body
                wrapMode: Text.Wrap
                onLinkActivated: (href) => page.confirmLink(Assistant.linkTarget(-1, href))
            }
            delegate: Rectangle {
                id: bubble
                required property var modelData
                required property int index
                readonly property bool fromUser: modelData.role === "user"
                width: transcript.width
                height: body.implicitHeight + Theme.spacing.m * 2
                radius: Theme.radius.m
                color: fromUser ? Theme.surfaceRaised : modelData.role === "assistant" ? Theme.surface : "transparent"
                Text {
                    id: body
                    x: Theme.spacing.m
                    y: Theme.spacing.m
                    width: parent.width - Theme.spacing.m * 2
                    textFormat: Text.StyledText // built by SafeMarkdown from escaped text; no <img>, links are link:N
                    text: bubble.modelData.styled
                    color: bubble.modelData.error ? Theme.danger : bubble.modelData.role === "assistant" || bubble.fromUser ? Theme.textPrimary : Theme.textSecondary
                    font.family: Theme.fontFamily
                    font.pixelSize: bubble.modelData.role === "tool" || bubble.modelData.role === "notice" ? Theme.font.caption : Theme.font.body
                    wrapMode: Text.Wrap
                    linkColor: Theme.accent
                    Accessible.name: bubble.modelData.plain
                    onLinkActivated: (href) => page.confirmLink(Assistant.linkTarget(bubble.index, href))
                }
            }
        }
        EmptyState {
            anchors.centerIn: transcript
            visible: transcript.count === 0 && Assistant.streaming === ""
            iconName: "assistant"
            title: page.ready ? qsTr("Ask about your music") : qsTr("Set up the assistant")
            body: page.ready ? qsTr("Try “What did I listen to most this month?” or “Find artists like my top one”. Queue changes always ask you first.")
                             : qsTr("Turn it on, pick a provider, add a key if it needs one, and review what is sent.")
        }
        Row {
            id: composer
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Theme.spacing.l
            width: parent.width
            spacing: Theme.spacing.s
            TextField {
                id: input
                objectName: "assistantInput"
                width: parent.width - send.width - stop.width - Theme.spacing.s * 2
                enabled: page.ready && !Assistant.busy
                placeholderText: qsTr("Message the assistant")
                maximumLength: 4000
                onAccepted: send.clicked()
            }
            Button {
                id: send
                objectName: "assistantSend"
                text: qsTr("Send")
                variant: "filled"
                enabled: page.ready && !Assistant.busy && input.text.trim() !== ""
                onClicked: { Assistant.send(input.text); input.text = "" }
            }
            Button {
                id: stop
                text: Assistant.busy ? qsTr("Stop") : qsTr("Clear")
                variant: "text"
                onClicked: Assistant.busy ? Assistant.cancel() : Assistant.reset()
            }
        }
    }

    /** Links never open on click: the full URL is shown first. */
    function confirmLink(url) {
        if (url === "") {
            page.toast(qsTr("That link can't be opened from here"))
            return
        }
        linkDialog.url = url
        linkDialog.open()
    }

    Dialog {
        id: linkDialog
        property string url: ""
        title: qsTr("Open this link?")
        acceptText: qsTr("Open in browser")
        Label {
            width: parent ? parent.width : 400
            wrapMode: Text.WrapAnywhere
            text: linkDialog.url
        }
        onAccepted: Assistant.openLink(url)
    }

    Dialog {
        id: consent
        objectName: "assistantConsentDialog"
        title: page.provider ? qsTr("What %1 receives").arg(page.provider.name) : ""
        acceptText: qsTr("Allow")
        rejectText: qsTr("Not now")
        Label {
            width: parent ? parent.width : 400
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            text: page.provider ? Assistant.disclosure(page.provider.id) : ""
        }
        onAccepted: Assistant.setConsent(page.provider.id, true)
    }
}
