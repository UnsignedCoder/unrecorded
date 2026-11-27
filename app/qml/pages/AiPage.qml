import QtQuick
import YtmDesktop

// Settings > AI (plans 13.6 and 13.9): the MCP master switch, security notices, paired clients
// with per-client switches, the activity panel with one-step undo, session grants, the privacy
// switches and the client setup snippets. Every string from a client or from YouTube is shown
// as plain text (Label/Text with PlainText): nothing here renders rich text.
Flickable {
    id: page
    property var router: null
    property string setupKind: "claude_desktop"

    clip: true
    contentHeight: column.implicitHeight + Theme.spacing.xxl * 2
    boundsBehavior: Flickable.StopAtBounds
    Accessible.name: qsTr("AI and MCP settings")

    function save(key, value) {
        const problem = AppSettings.setValue(key, value)
        if (problem !== "")
            EngineBridge.showToast(problem)
        return problem === ""
    }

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

    Column {
        id: column
        x: Theme.spacing.xl
        y: Theme.spacing.l
        width: Math.min(page.width - Theme.spacing.xl * 2, 880)
        spacing: Theme.spacing.xl

        Label { role: "display"; text: qsTr("AI and MCP") }

        Rectangle {
            objectName: "aiSecurityAlert"
            visible: Ai.securityAlert !== ""
            width: parent.width
            height: alertText.implicitHeight + Theme.spacing.l * 2
            radius: Theme.radius.m
            color: Theme.surfaceRaised
            border.color: Theme.danger
            Label {
                id: alertText
                x: Theme.spacing.l
                y: Theme.spacing.l
                width: parent.width - dismissAlert.width - Theme.spacing.l * 3
                wrapMode: Text.WordWrap
                text: Ai.securityAlert
            }
            Button {
                id: dismissAlert
                anchors.right: parent.right
                anchors.rightMargin: Theme.spacing.l
                anchors.verticalCenter: parent.verticalCenter
                variant: "text"
                text: qsTr("Dismiss")
                onClicked: Ai.dismissAlert()
            }
        }

        Section {
            title: qsTr("AI access")
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                secondary: true
                text: qsTr("Lets an AI app on this computer (Claude Desktop, Claude Code or another MCP client) read your listening stats and queue, search YouTube Music and change the queue. Every change is shown here first, and you approve or deny it. Your stats are computed on this computer; the AI app may send what it reads to its provider.")
            }
            Toggle {
                objectName: "aiMcpToggle"
                width: parent.width
                text: Ai.mcpRunning ? qsTr("Allow AI apps to connect (listening)") : qsTr("Allow AI apps to connect")
                checked: Ai.mcpEnabled
                onToggled: {
                    page.save("ai.mcp_enabled", checked)
                    Ai.setMcpEnabled(checked)
                }
            }
            Toggle {
                objectName: "aiNoTrainToggle"
                width: parent.width
                text: qsTr("AI sessions don't train my recommendations (AI-queued songs aren't reported to YouTube Music)")
                checked: Ai.aiDoesNotTrain
                onToggled: {
                    page.save("ai.no_training", checked)
                    Ai.aiDoesNotTrain = checked
                }
            }
            Toggle {
                width: parent.width
                text: qsTr("Leave AI-queued plays out of my stats and Liner Notes")
                checked: Ai.excludeAiFromStats
                onToggled: {
                    page.save("ai.exclude_from_stats", checked)
                    Ai.excludeAiFromStats = checked
                }
            }
            Toggle {
                width: parent.width
                text: qsTr("Let AI apps see my playlist names (otherwise only counts)")
                checked: Ai.sharePlaylistNames
                onToggled: {
                    page.save("ai.share_playlist_names", checked)
                    Ai.sharePlaylistNames = checked
                }
            }
            Button {
                objectName: "aiDisconnectAll"
                text: qsTr("Disconnect all AI")
                variant: "tonal"
                Accessible.description: qsTr("Closes every AI connection, forgets every paired app and turns AI access off")
                onClicked: {
                    Ai.disconnectAll()
                    page.save("ai.mcp_enabled", false)
                    EngineBridge.showToast(qsTr("Every AI app was disconnected and must pair again."))
                }
            }
        }

        Section {
            title: qsTr("Paired AI apps")
            Label {
                visible: Ai.clients.length === 0
                secondary: true
                text: qsTr("None yet. Connect an AI app with the setup below; Unrecorded asks you before it pairs.")
            }
            Repeater {
                model: Ai.clients
                delegate: Item {
                    required property var modelData
                    width: parent ? parent.width : 400
                    height: 56
                    Column {
                        width: parent.width - clientToggle.width - forget.width - Theme.spacing.m * 2
                        anchors.verticalCenter: parent.verticalCenter
                        Label {
                            width: parent.width
                            elide: Text.ElideRight
                            text: modelData.name + (modelData.connected ? qsTr(" · connected") : "") + (modelData.suspended ? qsTr(" · suspended") : "")
                        }
                        Label {
                            width: parent.width
                            role: "caption"
                            secondary: true
                            elide: Text.ElideMiddle
                            text: modelData.image + (modelData.selfReported !== "" ? qsTr(" · calls itself \"%1\"").arg(modelData.selfReported) : "")
                        }
                    }
                    Toggle {
                        id: clientToggle
                        anchors.right: forget.left
                        anchors.rightMargin: Theme.spacing.m
                        anchors.verticalCenter: parent.verticalCenter
                        accessibleName: qsTr("Allow %1").arg(modelData.name)
                        checked: modelData.enabled && !modelData.suspended
                        onToggled: Ai.setClientEnabled(modelData.clientId, checked)
                    }
                    Button {
                        id: forget
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        variant: "text"
                        text: qsTr("Forget")
                        Accessible.name: qsTr("Forget %1").arg(modelData.name)
                        onClicked: Ai.revokeClient(modelData.clientId)
                    }
                }
            }
            Repeater {
                model: Ai.grants
                delegate: Label {
                    required property var modelData
                    width: parent ? parent.width : 400
                    secondary: true
                    text: qsTr("%1 may use %2 without asking: %3 of %4 used in the last %5 minutes")
                          .arg(modelData.client).arg(modelData.tool).arg(modelData.used).arg(modelData.budget).arg(modelData.minutes)
                }
            }
        }

        Section {
            title: qsTr("AI activity")
            Label {
                visible: Ai.activity.length === 0
                secondary: true
                text: qsTr("Nothing yet. Every AI request appears here, including each search it makes.")
            }
            Repeater {
                objectName: "aiActivityList"
                model: Ai.activity
                delegate: Item {
                    required property var modelData
                    width: parent ? parent.width : 400
                    height: 40
                    Accessible.role: Accessible.ListItem
                    Accessible.name: modelData.time + " " + modelData.client + " " + modelData.tool + " " + modelData.outcome + " " + modelData.detail
                    Label {
                        width: parent.width - undoButton.width - Theme.spacing.m
                        anchors.verticalCenter: parent.verticalCenter
                        elide: Text.ElideRight
                        text: modelData.time + "  " + (modelData.client !== "" ? modelData.client + " · " : "") + modelData.tool + " · " + modelData.outcome
                              + (modelData.detail !== "" ? " · " + modelData.detail : "") + (modelData.undone ? qsTr(" · undone") : "")
                    }
                    Button {
                        id: undoButton
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        visible: modelData.undoable
                        variant: "text"
                        text: qsTr("Undo")
                        Accessible.name: qsTr("Undo %1").arg(modelData.detail)
                        onClicked: {
                            const problem = Ai.undo(modelData.id)
                            EngineBridge.showToast(problem === "" ? qsTr("Undone") : problem)
                        }
                    }
                }
            }
        }

        Section {
            title: qsTr("Connect an AI app")
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                secondary: true
                text: qsTr("AI apps start Unrecorded's connector, %1. Keep Unrecorded running with AI access on.").arg(Ai.shimPath)
            }
            SegmentedControl {
                objectName: "aiSetupKind"
                readonly property var kinds: ["claude_desktop", "claude_code", "generic"]
                model: [qsTr("Claude Desktop"), qsTr("Claude Code"), qsTr("Other MCP apps")]
                accessibleName: qsTr("AI app")
                currentIndex: kinds.indexOf(page.setupKind)
                onActivated: (index) => page.setupKind = kinds[index]
            }
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                text: Ai.configInstructions(page.setupKind)
            }
            Rectangle {
                width: parent.width
                height: snippet.implicitHeight + Theme.spacing.m * 2
                radius: Theme.radius.m
                color: Theme.surfaceRaised
                TextEdit {
                    id: snippet
                    objectName: "aiSetupSnippet"
                    x: Theme.spacing.m
                    y: Theme.spacing.m
                    width: parent.width - Theme.spacing.m * 2
                    readOnly: true
                    selectByMouse: true
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.WrapAnywhere
                    color: Theme.textPrimary
                    font.family: "Consolas"
                    font.pixelSize: Theme.font.body
                    text: Ai.configSnippet(page.setupKind)
                    Accessible.name: qsTr("Configuration to copy")
                }
            }
            Button {
                text: qsTr("Copy")
                onClicked: {
                    Ai.copyText(snippet.text)
                    EngineBridge.showToast(qsTr("Copied"))
                }
            }
        }
    }
}
