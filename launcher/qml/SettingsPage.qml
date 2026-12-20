import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Flickable {
    id: page
    signal requestFolder()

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

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("Settings")
            subtitle: qsTr("Stored in %1").arg(Launcher.dataDir)
        }

        Card {
            Layout.fillWidth: true
            visible: typeof AchievementAccount !== "undefined"
            SettingRow {
                anchors.fill: parent
                title: "RetroAchievements"
                description: qsTr("Optional casual achievements for supported discs. Sign out to disable.")
                iconName: "globe"
                AppButton {
                    text: qsTr("Account")
                    compact: true
                    available: typeof AchievementAccount !== "undefined" && AchievementAccount.enabled
                    onClicked: AchievementAccount.trigger()
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 18
                SectionTitle { text: qsTr("Appearance"); iconName: "sparkles"; Layout.fillWidth: true }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Language")
                    description: qsTr("Automatic follows the system language.")
                    iconName: "globe"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [
                            { key: "auto", label: qsTr("Automatic") },
                            { key: "en", label: "English" },
                            { key: "pt-BR", label: "Português (Brasil)" }
                        ]
                        currentIndex: Math.max(0, ["auto", "en", "pt-BR"].indexOf(Launcher.language))
                        onActivated: Launcher.language = currentValue
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Library view")
                    iconName: "grid"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "grid", label: qsTr("Grid") }, { key: "list", label: qsTr("List") }]
                        currentIndex: Launcher.libraryView === "list" ? 1 : 0
                        onActivated: Launcher.libraryView = currentValue
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Reduce motion")
                    description: qsTr("Disables hover lifts and animated transitions.")
                    iconName: "eye"
                    AppSwitch { checked: Launcher.reduceMotion; onToggled: Launcher.reduceMotion = checked }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 14
                SectionTitle {
                    text: qsTr("Library folders")
                    iconName: "folder"
                    hint: qsTr("Scanned for new files")
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Add folder"); iconName: "plus"; compact: true; onClicked: page.requestFolder() }
                }
                Repeater {
                    model: Launcher.folders
                    delegate: Rectangle {
                        required property string modelData
                        Layout.fillWidth: true
                        implicitHeight: 46
                        radius: Theme.radius
                        color: Theme.surfaceSunken
                        border.color: Theme.border
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 6
                            spacing: 10
                            Icon { name: "folder"; size: 16; color: Theme.textMuted }
                            Text {
                                Layout.fillWidth: true
                                text: modelData
                                color: Theme.text
                                font.family: Launcher.monoFamily
                                font.pixelSize: Theme.captionSize + 1
                                elide: Text.ElideMiddle
                            }
                            IconButton { iconName: "external"; size: 30; tooltip: qsTr("Open"); onClicked: Launcher.openFolder(modelData) }
                            IconButton { iconName: "x"; size: 30; tooltip: qsTr("Stop scanning this folder"); onClicked: Launcher.removeFolder(modelData) }
                        }
                    }
                }
                Text {
                    visible: Launcher.folders.length === 0
                    text: qsTr("No folders. Files added individually are still kept.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Scan folders on start")
                    description: qsTr("New files are added and changed ones identified again.")
                    iconName: "refresh"
                    AppSwitch { checked: Launcher.scanOnStart; onToggled: Launcher.scanOnStart = checked }
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 18
                SectionTitle { text: qsTr("Preparation"); iconName: "bolt"; Layout.fillWidth: true }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Native code optimization")
                    description: qsTr("Automatic reuses verified Release code when available. Otherwise it uses Diagnostic for faster preparation. Release takes longer to prepare and may run faster.")
                    iconName: "cpu"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "auto", label: qsTr("Automatic") }, { key: "release", label: qsTr("Release") }, { key: "diagnostic", label: qsTr("Diagnostic") }]
                        currentIndex: Launcher.sessionSettings.optimization === "diagnostic" ? 2 : Launcher.sessionSettings.optimization === "release" ? 1 : 0
                        onActivated: Launcher.setSessionSetting("optimization", currentValue)
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Parallel compile jobs")
                    description: qsTr("Automatic uses half of the processor threads (at most 4), leaving the computer usable. A full first preparation takes a long time either way.")
                    iconName: "layers"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "auto", label: qsTr("Automatic") }, { key: 2, label: "2" }, { key: 4, label: "4" }, { key: 8, label: "8" }, { key: 16, label: "16" }]
                        currentIndex: Math.max(0, ["auto", 2, 4, 8, 16].indexOf(Launcher.sessionSettings.jobs))
                        onActivated: Launcher.setSessionSetting("jobs", currentValue)
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("A preparation is reused while the game, the project version and the compiler stay the same; changing these options prepares again.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 12
                SectionTitle { text: qsTr("Storage"); iconName: "memory"; Layout.fillWidth: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: Launcher.packaged ? qsTr("Installed package") : qsTr("Project checkout"); value: Launcher.root; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: qsTr("Library and settings"); value: Launcher.dataDir; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; labelWidth: 170; label: qsTr("Preparations and saves"); value: Launcher.cliDataDir; mono: true; copyable: true }
                Text {
                    Layout.fillWidth: true
                    text: Launcher.packaged ? qsTr("The package folder is only read. Library, settings, prepared machines, saves and the build cache live in the data folder above, so replacing the package with a newer version keeps them.")
                                            : qsTr("Prepared machines, saves and diagnostics are written by the CLI under the checkout's ignored .local folder.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                RowLayout {
                    spacing: 10
                    AppButton { text: qsTr("Open data folder"); iconName: "folder"; compact: true; onClicked: Launcher.openFolder(Launcher.dataDir) }
                    AppButton { text: qsTr("Open preparations and saves"); iconName: "folder"; compact: true; variant: "ghost"; onClicked: Launcher.openFolder(Launcher.cliDataDir) }
                }
            }
        }
    }
}
