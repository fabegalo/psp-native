import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

// Session options of the software GE renderer and the audio output (scripts/psp.py play).
Flickable {
    id: page
    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    readonly property var session: Launcher.sessionSettings

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: Math.min(page.width - Theme.pagePadding * 2, 980)
        spacing: 22

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("Video & audio")
            subtitle: qsTr("Applied when the next session starts")
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 18
                SectionTitle {
                    text: qsTr("Video")
                    iconName: "monitor"
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Restore defaults"); iconName: "refresh"; compact: true; variant: "ghost"; onClicked: Launcher.resetSessionSettings() }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Window size")
                    description: qsTr("The PSP's 480 × 272 picture, scaled by a whole number.")
                    iconName: "monitor"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [1, 2, 3, 4].map(n => ({ key: n, label: "%1× · %2 × %3".arg(n).arg(480 * n).arg(272 * n) }))
                        currentIndex: Math.max(0, page.session.scale - 1)
                        onActivated: Launcher.setSessionSetting("scale", currentValue)
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Graphics Engine execution")
                    description: qsTr("Parallel runs display lists on their own thread beside the game, as measured at about 29–30 FPS. Synchronous runs them on the game's thread, for diagnosing rendering differences.")
                    iconName: "layers"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "thread", label: qsTr("Parallel (recommended)") }, { key: "sync", label: qsTr("Synchronous (diagnostic)") }]
                        currentIndex: page.session.ge === "sync" ? 1 : 0
                        onActivated: Launcher.setSessionSetting("ge", currentValue)
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Raster threads")
                    description: qsTr("Threads that fill triangles. Automatic uses up to 8, leaving two processor threads for the game and the GE.")
                    iconName: "cpu"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "auto", label: qsTr("Automatic") }].concat(["1", "2", "3", "4", "5", "6", "7", "8"].map(n => ({ key: n, label: n })))
                        currentIndex: Math.max(0, ["auto", "1", "2", "3", "4", "5", "6", "7", "8"].indexOf(String(page.session.lanes)))
                        onActivated: Launcher.setSessionSetting("lanes", currentValue)
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Raster memory access")
                    description: qsTr("Direct writes validated views of PSP memory (the measured configuration). Checked verifies every pixel access, slower, for diagnosis.")
                    iconName: "shield"
                    AppComboBox {
                        textRole: "label"
                        valueRole: "key"
                        model: [{ key: "direct", label: qsTr("Direct (recommended)") }, { key: "checked", label: qsTr("Checked (diagnostic)") }]
                        currentIndex: page.session.rasterMemory === "checked" ? 1 : 0
                        onActivated: Launcher.setSessionSetting("rasterMemory", currentValue)
                    }
                }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Save frame captures")
                    description: qsTr("Writes diagnostic frame captures to the data folder while playing. They stay on this computer.")
                    iconName: "eye"
                    AppSwitch { checked: page.session.captures === true; onToggled: Launcher.setSessionSetting("captures", checked) }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Rendering is the software GE renderer: no GPU driver or Direct3D is used.")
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
                spacing: 18
                SectionTitle { text: qsTr("Audio"); iconName: "speaker"; Layout.fillWidth: true }
                SettingRow {
                    Layout.fillWidth: true
                    title: qsTr("Volume")
                    description: qsTr("Output level of the session (%1%). Game PCM, ATRAC and movie audio all play through it.").arg(volume.value)
                    iconName: "speaker"
                    Slider {
                        id: volume
                        implicitWidth: 220
                        from: 0
                        to: 100
                        stepSize: 5
                        value: page.session.volume
                        onMoved: Launcher.setSessionSetting("volume", Math.round(value))
                    }
                }
            }
        }
    }
}
