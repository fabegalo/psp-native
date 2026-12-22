import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

// Host, tools and data locations: what preparation and sessions depend on.
Flickable {
    id: page
    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    readonly property var tools: Launcher.toolchain
    readonly property bool compilerFound: (tools.tools || []).some(t => t.name === "cl" && t.found)
    readonly property string report: [
        Launcher.brand.name + " " + Launcher.version,
        qsTr("Host") + ": " + Launcher.platformName,
    ].concat((tools.tools || []).map(t => t.name + ": " + (t.found ? t.version : qsTr("missing"))))
     .concat([qsTr("Problem") + ": " + (tools.problem || "-")]).join("\n")

    FileDialog {
        id: pythonDialog
        title: qsTr("Choose the Python interpreter")
        onAccepted: Launcher.setPythonPath(selectedFile)
    }
    ConfirmDialog {
        id: installDialog
        title: qsTr("Install the Microsoft C++ Build Tools?")
        message: qsTr("A console window runs winget to install Visual Studio 2022 Build Tools with the C++ workload (several GB, Microsoft license). Windows asks for administrator permission. When it finishes, choose Check again.")
        confirmText: qsTr("Install")
        onConfirmed: if (!Launcher.installBuildTools()) Launcher.openUrl("https://visualstudio.microsoft.com/visual-cpp-build-tools/")
    }

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: Math.min(page.width - Theme.pagePadding * 2, 980)
        spacing: 22

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("Diagnostics")
            subtitle: qsTr("What preparation and native sessions need on this computer")
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 12
                SectionTitle {
                    text: qsTr("Host")
                    iconName: "monitor"
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Copy report"); iconName: "copy"; compact: true; variant: "ghost"; onClicked: Launcher.copyText(page.report) }
                }
                InfoRow { Layout.fillWidth: true; labelWidth: 190; label: qsTr("System"); value: Launcher.platformName }
                InfoRow { Layout.fillWidth: true; labelWidth: 190; label: qsTr("Graphics"); value: qsTr("Software GE renderer (no GPU driver needed)") }
                InfoRow { Layout.fillWidth: true; labelWidth: 190; label: qsTr("Build folder"); value: Launcher.buildDir; mono: true; copyable: true }
            }
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 16
                SectionTitle {
                    text: qsTr("Preparation tools")
                    iconName: "wrench"
                    hint: qsTr("Detected; installed only when you ask")
                    Layout.fillWidth: true
                    AppButton {
                        text: qsTr("Check again")
                        iconName: "refresh"
                        compact: true
                        busy: Launcher.toolchainChecking
                        onClicked: Launcher.checkToolchain()
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Prepare runs the project's CLI: Python extracts the game's module, the recompiler translates Allegrex and VFPU code offline, then CMake, Ninja and the Microsoft C++ compiler build the native session. A running session never invokes a compiler.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                Repeater {
                    model: page.tools.tools || []
                    delegate: Rectangle {
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: 52
                        radius: Theme.radius
                        color: Theme.surfaceSunken
                        border.color: Theme.border
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 14
                            anchors.rightMargin: 14
                            spacing: 12
                            Icon { name: modelData.found ? "check-circle" : "x-circle"; size: 18; stroke: 2; color: modelData.found ? Theme.success : Theme.danger }
                            Text { Layout.preferredWidth: 90; text: modelData.name; color: Theme.text; font.pixelSize: Theme.bodySize - 1; font.weight: Font.DemiBold }
                            Column {
                                Layout.fillWidth: true
                                spacing: 2
                                Text { width: parent.width; text: modelData.found ? modelData.version : qsTr("Not found"); color: modelData.found ? Theme.textMuted : Theme.danger; font.pixelSize: Theme.captionSize + 1; elide: Text.ElideRight }
                                Text { width: parent.width; visible: modelData.found; text: modelData.path; color: Theme.textFaint; font.family: Launcher.monoFamily; font.pixelSize: Theme.captionSize; elide: Text.ElideMiddle }
                            }
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: (page.tools.environment || "").length > 0
                    text: page.tools.environment === "inherited" ? qsTr("Environment: inherited from the launcher's process")
                                                                : qsTr("Environment: Visual Studio developer shell (%1)").arg(page.tools.environment)
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize
                    wrapMode: Text.WrapAnywhere
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Python interpreter")
                    description: Launcher.pythonPath.length > 0 ? Launcher.pythonPath : qsTr("Automatic: py -3, python or python3 from PATH")
                    iconName: "code"
                    Row {
                        spacing: 8
                        AppButton { text: qsTr("Choose…"); compact: true; onClicked: pythonDialog.open() }
                        AppButton { visible: Launcher.pythonPath.length > 0; text: qsTr("Automatic"); compact: true; variant: "ghost"; onClicked: Launcher.clearPythonPath() }
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    visible: Qt.platform.os === "windows"
                    title: qsTr("Visual Studio developer environment")
                    description: qsTr("When CMake, Ninja or cl are not on PATH, use the newest Visual Studio C++ installation (VsDevCmd).")
                    iconName: "terminal"
                    AppSwitch {
                        checked: Launcher.devEnvironment !== "inherit"
                        onToggled: Launcher.devEnvironment = checked ? "auto" : "inherit"
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: Qt.platform.os !== "windows" && page.tools.checked === true && !page.tools.buildReady
                    text: qsTr("Install CMake, Ninja and Clang, with the OpenSSL 3 and zlib development files, from this system's package manager, then choose Check again. The README lists the commands.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.bodySize - 1
                    wrapMode: Text.WordWrap
                }
                SettingRow {
                    Layout.fillWidth: true
                    visible: Qt.platform.os === "windows" && page.tools.checked === true && !page.compilerFound
                    title: qsTr("Microsoft C++ Build Tools")
                    description: qsTr("Free from Microsoft and required to prepare games. Nothing is installed unless you confirm; the installer then shows Microsoft's license and asks for administrator permission.")
                    iconName: "download"
                    Row {
                        spacing: 8
                        AppButton { text: qsTr("Install…"); compact: true; variant: "primary"; onClicked: installDialog.open() }
                        AppButton { text: qsTr("Download page"); compact: true; variant: "ghost"; onClicked: Launcher.openUrl("https://visualstudio.microsoft.com/visual-cpp-build-tools/") }
                    }
                }
            }
        }
    }
}
