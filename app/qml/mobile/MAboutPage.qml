import QtQuick
import YtmDesktop

// About (14.6.6, ADR-0261, ADR-0262): the version, the engine API, the signing certificate's
// SHA-256 (the fingerprint the README publishes, so a sideloaded APK can be checked against it;
// read from the installed package through MobilePlatform, a placeholder until the release key
// exists and off Android), the update check (notify only: it asks GitHub for the latest release
// and opens the release page; nothing is downloaded), the licence and the third-party software
// the phone build ships. On the phone, "Share diagnostic bundle" (ADR-0323).
MPage {
    id: page
    readonly property var props: route.props || {}
    title: props.title || qsTr("About")
    flickable: list

    function setting(key) { return AppSettings.revision >= 0 ? AppSettings.value(key) : undefined }
    readonly property string fingerprint: MobilePlatform.signingCertificateSha256
    /** Read when the page opens; reports are written at the next start after a crash. */
    readonly property int crashReportCount: MobilePlatform.android ? MobilePlatform.crashReports().length : 0
    /** The fingerprint in four-pair groups, so it wraps between groups and reads in chunks. */
    function grouped(hex) {
        const pairs = hex.split(":")
        const out = []
        for (let i = 0; i < pairs.length; i += 4)
            out.push(pairs.slice(i, i + 4).join(":"))
        return out.join(" ")
    }
    // From docs/DEPENDENCIES.md: what the Android build ships (the Windows-only ones left out).
    readonly property var licences: [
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
        { name: "miniaudio 0.11.25", license: qsTr("Public domain / MIT-0") }
    ]

    Flickable {
        id: list
        objectName: "aboutList"
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.height + page.bottomClearance
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: column
            width: list.width
            Item {
                width: parent.width
                height: head.implicitHeight + 2 * MTokens.space.l
                Column {
                    id: head
                    x: page.sideMargin
                    y: MTokens.space.l
                    width: parent.width - 2 * page.sideMargin
                    spacing: MTokens.space.xs
                    MText {
                        objectName: "aboutVersion"
                        width: parent.width
                        role: "headlineSmall"
                        text: qsTr("Unrecorded %1").arg(AppSettings.appVersion)
                        wrapMode: Text.Wrap
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                        Accessible.ignored: false
                    }
                    MText {
                        width: parent.width
                        role: "body"
                        secondary: true
                        text: qsTr("Engine API v%1 · © 2026 Unsigned Hub").arg(EngineBridge.apiVersion)
                        wrapMode: Text.Wrap
                    }
                }
            }
            MSettingsHeader { text: qsTr("Signing certificate"); sideMargin: page.sideMargin }
            Item {
                width: parent.width
                height: cert.implicitHeight + MTokens.space.s
                Column {
                    id: cert
                    x: page.sideMargin
                    width: parent.width - 2 * page.sideMargin
                    spacing: MTokens.space.xs
                    Accessible.role: Accessible.StaticText
                    Accessible.name: page.fingerprint !== "" ? qsTr("Signing certificate SHA-256: %1").arg(page.fingerprint) : certNote.text
                    MText {
                        objectName: "aboutCertificate"
                        width: parent.width
                        visible: page.fingerprint !== ""
                        role: "body"
                        font.family: "monospace"
                        text: page.grouped(page.fingerprint)
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        elide: Text.ElideNone
                    }
                    MText {
                        id: certNote
                        objectName: "aboutCertificateNote"
                        width: parent.width
                        role: "body"
                        secondary: true
                        wrapMode: Text.Wrap
                        elide: Text.ElideNone
                        text: page.fingerprint !== ""
                              ? qsTr("SHA-256 of the certificate this app was signed with. It must match the one in the README of the GitHub release you installed from.")
                              : qsTr("SHA-256: not available in this build. Release builds show the fingerprint of their signing certificate here, to check against the README of the GitHub release.")
                    }
                }
            }
            // Crash reports stay on the phone until the user shares them (14.2.5, ADR-0323): the
            // redacted bundle goes through the share sheet, to whatever app the user picks.
            MSettingsHeader { visible: MobilePlatform.android; text: qsTr("Diagnostics"); sideMargin: page.sideMargin }
            MListRow {
                objectName: "aboutShareDiagnostics"
                visible: MobilePlatform.android
                width: parent.width
                size: "twoLine"
                leading: "icon"
                iconName: "share"
                showMore: false
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                title: qsTr("Share diagnostic bundle")
                subtitle: page.crashReportCount > 0
                          ? qsTr("%n crash report(s) kept on this phone; logs and settings without account data", "", page.crashReportCount)
                          : qsTr("Logs and settings without account data")
                onClicked: {
                    if (!MobilePlatform.shareDiagnosticBundle())
                        page.toast(qsTr("Couldn't make the diagnostic bundle"), "", null)
                }
            }
            MSettingsHeader { text: qsTr("Updates"); sideMargin: page.sideMargin }
            MSwitch {
                objectName: "aboutUpdateCheck"
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                text: qsTr("Check for updates once a day")
                description: qsTr("Asks GitHub for the latest release. Nothing is downloaded or installed.")
                checked: page.setting("updates.check") === true
                onToggled: {
                    const problem = AppSettings.setValue("updates.check", checked)
                    if (problem !== "")
                        page.toast(problem, "", null)
                }
            }
            MListRow {
                objectName: "aboutCheckNow"
                width: parent.width
                size: "twoLine"
                leading: "icon"
                iconName: "repeat"
                showMore: false
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                enabled: !Updates.checking
                title: Updates.available ? qsTr("Unrecorded %1 is available").arg(Updates.latestVersion) : qsTr("Check now")
                subtitle: Updates.checking ? qsTr("Checking…") : (Updates.status || "")
                onClicked: Updates.available ? Updates.openReleasePage() : Updates.check(true)
            }
            MSettingsHeader { text: qsTr("Licence"); sideMargin: page.sideMargin }
            MText {
                width: parent.width
                leftPadding: page.sideMargin
                rightPadding: page.sideMargin
                bottomPadding: MTokens.space.s
                role: "body"
                secondary: true
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: qsTr("Licensed under the PolyForm Noncommercial License 1.0.0. Not affiliated with or endorsed by YouTube or Google.")
                Accessible.role: Accessible.StaticText
                Accessible.name: text
                Accessible.ignored: false
            }
            MSettingsHeader { text: qsTr("Third-party software"); sideMargin: page.sideMargin }
            Repeater {
                model: page.licences
                delegate: Item {
                    required property var modelData
                    width: column.width
                    height: Math.max(MTokens.touchTarget, lic.implicitHeight + MTokens.space.s)
                    Accessible.role: Accessible.StaticText
                    Accessible.name: modelData.name + ", " + modelData.license
                    Column {
                        id: lic
                        x: page.sideMargin
                        width: parent.width - 2 * page.sideMargin
                        anchors.verticalCenter: parent.verticalCenter
                        MText { width: parent.width; role: "body"; text: modelData.name; wrapMode: Text.Wrap }
                        MText { width: parent.width; role: "caption"; secondary: true; text: modelData.license; wrapMode: Text.Wrap }
                    }
                }
            }
        }
    }
}
