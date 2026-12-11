import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

// Hardware profiles of docs/architecture.md. Only profiles with recorded evidence can be selected.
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

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("PSP models")
            subtitle: qsTr("Each model is its own machine profile with its own Memory Stick; none inherits another's results")
        }

        Repeater {
            model: Launcher.models
            delegate: Card {
                id: modelCard
                required property var modelData
                readonly property bool selected: Launcher.sessionSettings.model === modelData.id
                Layout.fillWidth: true
                opacity: modelData.functional ? 1 : 0.72
                RowLayout {
                    anchors.fill: parent
                    spacing: 16
                    Rectangle {
                        Layout.preferredWidth: 52
                        Layout.preferredHeight: 52
                        radius: Theme.radius
                        color: modelCard.selected ? Theme.alpha(Theme.accent, 0.18) : Theme.surfaceSunken
                        border.color: modelCard.selected ? Theme.accent : Theme.border
                        Icon { anchors.centerIn: parent; name: "handheld"; size: 28; color: modelCard.selected ? Theme.accent : Theme.textMuted }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        RowLayout {
                            spacing: 10
                            Text { text: modelCard.modelData.name; color: Theme.text; font.pixelSize: Theme.bodySize + 2; font.weight: Font.DemiBold }
                            Badge {
                                small: true
                                text: modelCard.modelData.functional ? qsTr("Functional") : qsTr("Not implemented yet")
                                tone: modelCard.modelData.functional ? Theme.success : Theme.textFaint
                            }
                            Badge { small: true; visible: modelCard.selected; text: qsTr("Selected"); tone: Theme.accent }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: modelCard.modelData.ram + " · " + modelCard.modelData.media
                            color: Theme.textMuted
                            font.pixelSize: Theme.captionSize + 1
                            wrapMode: Text.WordWrap
                        }
                        Text {
                            Layout.fillWidth: true
                            text: Theme.tr(modelCard.modelData.note)
                            color: Theme.textFaint
                            font.pixelSize: Theme.captionSize + 1
                            wrapMode: Text.WordWrap
                        }
                    }
                    AppButton {
                        text: modelCard.selected ? qsTr("Selected") : qsTr("Use this model")
                        compact: true
                        variant: modelCard.selected ? "ghost" : "secondary"
                        available: modelCard.modelData.functional && !modelCard.selected && !Launcher.jobRunning
                        reason: !modelCard.modelData.functional ? qsTr("This profile is not implemented by the native machine yet") : ""
                        onClicked: Launcher.setSessionSetting("model", modelCard.modelData.id)
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            text: qsTr("Games boot directly from their UMD image on the selected model. The original firmware and XMB are a project goal but do not boot yet.")
            color: Theme.textFaint
            font.pixelSize: Theme.captionSize + 1
            wrapMode: Text.WordWrap
        }
    }
}
