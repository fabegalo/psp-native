import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Flickable {
    id: page
    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: Math.min(page.width - Theme.pagePadding * 2, 980)
        spacing: 22

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(140, Math.min(240, width / Launcher.brand.bannerAspect))
            radius: Theme.radiusLarge
            color: Theme.surfaceSunken
            clip: true
            border.color: Theme.border
            Image {
                anchors.fill: parent
                anchors.margins: 1
                source: "qrc:/assets/banner.webp"
                fillMode: Image.PreserveAspectCrop
                verticalAlignment: Image.AlignTop
                asynchronous: true
                mipmap: true
                sourceSize.width: Math.ceil(width * Screen.devicePixelRatio)
            }
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("Concept artwork from the project README, not a runtime screenshot.")
            color: Theme.textFaint
            font.pixelSize: Theme.captionSize
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 16
            BrandMark { size: 56 }
            Column {
                Layout.fillWidth: true
                spacing: 4
                Text { text: Launcher.brand.name; color: Theme.text; font.pixelSize: Theme.headlineSize; font.weight: Font.Bold }
                Text {
                    text: qsTr("Version %1 · %2").arg(Launcher.version).arg(Launcher.platformName)
                    color: Theme.textMuted
                    font.pixelSize: Theme.bodySize
                }
            }
            AppButton { text: qsTr("Source code"); iconName: "external"; onClicked: Launcher.openUrl(Launcher.brand.repository) }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 14
                readonly property var info: Launcher.updateInfo
                SectionTitle {
                    text: qsTr("Updates")
                    iconName: "refresh"
                    hint: qsTr("GitHub Releases; nothing is downloaded")
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Check for updates"); iconName: "refresh"; compact: true; busy: Launcher.updateChecking; onClicked: Launcher.checkUpdates() }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Channel")
                    description: qsTr("Stable releases only, or also beta, alpha or technical preview pre-releases. Automatic follows this version (%1).").arg(Launcher.version)
                    iconName: "layers"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [
                            { key: "auto", label: qsTr("Automatic") },
                            { key: "stable", label: qsTr("Stable") },
                            { key: "beta", label: qsTr("Beta") },
                            { key: "alpha", label: qsTr("Alpha") },
                            { key: "preview", label: qsTr("Technical preview") }
                        ]
                        currentIndex: Math.max(0, ["auto", "stable", "beta", "alpha", "preview"].indexOf(Launcher.updateChannel))
                        onActivated: Launcher.updateChannel = currentValue
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: parent.info.checkedAt !== undefined || parent.info.error !== undefined
                    text: parent.info.error !== undefined ? qsTr("Update check failed: %1").arg(parent.info.error)
                        : parent.info.update_available ? qsTr("Version %1 (%2) is available. Download it from the release page and replace this folder; your library, saves, settings and preparations stay in %3.").arg(parent.info.latest.version).arg(parent.info.latest.channel).arg(Launcher.cliDataDir)
                        : parent.info.latest ? qsTr("You have the newest %1 version (latest: %2).").arg(parent.info.channel).arg(parent.info.latest.version)
                        : qsTr("No %1 release is published yet.").arg(parent.info.channel)
                    color: parent.info.update_available ? Theme.success : Theme.textMuted
                    font.pixelSize: Theme.bodySize - 1
                    wrapMode: Text.WordWrap
                }
                AppButton {
                    visible: parent.info.update_available === true
                    text: qsTr("Open the release page")
                    iconName: "external"
                    compact: true
                    onClicked: Launcher.openUrl(parent.info.latest.url || parent.info.releases_url)
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 12
                SectionTitle { text: qsTr("What this launcher does"); iconName: "sparkles"; Layout.fillWidth: true }
                Repeater {
                    model: [
                        qsTr("Keeps a library of your own dumps and firmware, referenced where they are. Originals are only read."),
                        qsTr("Identifies each file with the project's own importer, the same code the CLI uses."),
                        qsTr("Prepare runs the offline AOT pipeline: guest code is translated to C++ and compiled into a native machine."),
                        qsTr("Play starts that native machine in its own window. It never interprets or recompiles guest code at run time."),
                        qsTr("It does not imitate a console menu or dashboard, and it does not claim compatibility it has not measured.")
                    ]
                    delegate: RowLayout {
                        required property string modelData
                        Layout.fillWidth: true
                        spacing: 12
                        Rectangle { Layout.alignment: Qt.AlignTop; Layout.topMargin: 6; width: 6; height: 6; radius: 3; color: Theme.highlight }
                        Text { Layout.fillWidth: true; text: modelData; color: Theme.textMuted; font.pixelSize: Theme.bodySize - 1; wrapMode: Text.WordWrap; lineHeight: 1.2 }
                    }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 12
                SectionTitle { text: qsTr("Status"); iconName: "alert"; Layout.fillWidth: true }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Experimental research. Imported, prepared, rendered and playable are separate states; no commercial game is certified. Interactive native sessions currently run on Windows; gameplay was validated on Windows x64 only. See the dated evidence for what was actually measured.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.bodySize - 1
                    wrapMode: Text.WordWrap
                    lineHeight: 1.2
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 10
                    AppButton { text: "README"; iconName: "book"; compact: true; onClicked: Launcher.openProjectFile(Launcher.language === "pt-BR" ? "README.pt-BR.md" : "README.md") }
                    AppButton { text: qsTr("Architecture"); iconName: "layers"; compact: true; onClicked: Launcher.openProjectFile("docs/architecture.md") }
                    AppButton { visible: Launcher.brand.evidence !== undefined; text: qsTr("Evidence"); iconName: "check-circle"; compact: true; onClicked: Launcher.openProjectFile(Launcher.brand.evidence) }
                    AppButton { text: qsTr("Third-party notices"); iconName: "file"; compact: true; onClicked: Launcher.openProjectFile("THIRD_PARTY_NOTICES.md") }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 10
                SectionTitle { text: qsTr("Licenses"); iconName: "shield"; Layout.fillWidth: true }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Project code, this launcher and its artwork: BSD-3-Clause. The interface uses Qt 6 (Core, Gui, Qml, Quick, Quick Controls, Svg) under the LGPL-3.0, linked dynamically; the Qt libraries can be replaced. The release package also carries the pinned PSPRecomp sources (MIT), the separate and replaceable ATRAC decoder DLL (LGPL-2.1-or-later, with its source), Python, CMake, Ninja and the Microsoft C++ runtime under their own licenses; see the third-party notices and the licenses folder. No game, firmware, key, save or translated game code is distributed.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.bodySize - 1
                    wrapMode: Text.WordWrap
                    lineHeight: 1.2
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("No affiliation with the console manufacturer or with the reference projects.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
