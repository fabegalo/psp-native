import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Rectangle {
    id: panel
    property string entryId: ""
    signal closeRequested()
    signal requestSetup()
    signal requestHome()
    readonly property bool disc: Theme.isDisc(entry.status)
    readonly property bool inserted: Launcher.insertedDisc === entryId

    readonly property var entry: Launcher.revision >= 0 && entryId.length > 0 ? Launcher.entry(entryId) : ({})
    readonly property var actions: Launcher.revision >= 0 && entryId.length > 0 ? Launcher.actions(entryId) : ({})
    // Memory Stick save folders are named after the product code (ULUS10380…).
    readonly property var saves: Launcher.revision >= 0 && (entry.headerTitle || "").length > 0
                                 ? Launcher.saves().filter(s => s.name.startsWith(entry.headerTitle)) : []
    readonly property bool thisJob: Launcher.jobVisible && Launcher.jobEntryId === actions.target
    property bool editing: false

    radius: Theme.radiusLarge
    color: Theme.surface
    border.color: Theme.border
    onEntryIdChanged: editing = false

    ConfirmDialog {
        id: removeDialog
        title: qsTr("Remove “%1” from the library?").arg(panel.entry.title || "")
        message: qsTr("Only the library entry is removed. The file, its saves and prepared caches stay on disk.")
        confirmText: qsTr("Remove")
        destructive: true
        onConfirmed: Launcher.removeEntry(panel.entryId)
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 1
        contentHeight: body.implicitHeight + 40
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar {}

        ColumnLayout {
            id: body
            x: 20
            y: 18
            width: parent.width - 40
            spacing: 16

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: Theme.systemName(panel.entry.system || "").toUpperCase()
                    color: Theme.highlight
                    font.pixelSize: 11
                    font.weight: Font.Bold
                    font.letterSpacing: 1.4
                }
                IconButton { iconName: "x"; size: 30; tooltip: qsTr("Close"); onClicked: panel.closeRequested() }
            }

            Image {
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: 180
                Layout.preferredHeight: panel.height < 540 ? 62 : 98
                source: panel.entry.cover || ""
                visible: status === Image.Ready
                fillMode: Image.PreserveAspectFit
            }

            // Title, editable
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    visible: !panel.editing
                    Layout.fillWidth: true
                    text: panel.entry.title || ""
                    color: Theme.text
                    font.pixelSize: Theme.titleSize + 2
                    font.weight: Font.Bold
                    wrapMode: Text.WordWrap
                }
                TextField {
                    id: titleField
                    visible: panel.editing
                    Layout.fillWidth: true
                    text: panel.entry.title || ""
                    color: Theme.text
                    font.pixelSize: Theme.subtitleSize
                    selectByMouse: true
                    background: Rectangle { radius: Theme.radius; color: Theme.surfaceHigh; border.color: Theme.alpha(Theme.highlight, 0.6) }
                    onAccepted: { Launcher.renameEntry(panel.entryId, text); panel.editing = false }
                    Keys.onEscapePressed: panel.editing = false
                }
                IconButton {
                    iconName: panel.editing ? "check" : "pencil"
                    size: 30
                    tooltip: panel.editing ? qsTr("Save title") : qsTr("Rename")
                    onClicked: {
                        if (panel.editing) Launcher.renameEntry(panel.entryId, titleField.text)
                        else { titleField.text = panel.entry.title; titleField.forceActiveFocus() }
                        panel.editing = !panel.editing
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                StatusBadge { status: panel.entry.status || "pending" }
                Badge { visible: (panel.entry.region || "").length > 0; text: Theme.regionName(panel.entry.region || ""); iconName: "globe" }
            }
            Text {
                Layout.fillWidth: true
                visible: text.length > 0
                text: panel.actions.needsFlash ? Theme.tr(panel.actions.reason) : Theme.statusDescription(panel.entry)
                color: panel.entry.status === "ready" ? Theme.textMuted : Theme.statusColor(panel.entry.status)
                font.pixelSize: Theme.captionSize + 1
                wrapMode: Text.WordWrap
                lineHeight: 1.2
            }

            // Actions
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 10
                visible: panel.entry.kind === "game"
                AppButton {
                    Layout.fillWidth: true
                    visible: !panel.disc || !!panel.actions.needsFlash || !!panel.actions.canPlay || panel.inserted
                    text: panel.actions.needsFlash ? qsTr("Set up PSP") : panel.disc
                        ? panel.inserted ? qsTr("Back to Home") : qsTr("Insert disc") : qsTr("Play")
                    iconName: panel.disc ? "disc" : "play"
                    variant: "primary"
                    available: !Launcher.jobRunning && (panel.inserted || !!panel.actions.needsFlash || !!panel.actions.canPlay)
                    reason: Theme.tr(panel.actions.reason || "")
                    onClicked: {
                        if (panel.actions.needsFlash) panel.requestSetup()
                        else if (!panel.disc) Launcher.play(panel.entryId)
                        else if (panel.inserted || Launcher.insertDisc(panel.entryId)) panel.requestHome()
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    AppButton {
                        Layout.fillWidth: true
                        visible: !panel.disc || !panel.actions.needsFlash
                        variant: panel.disc && !panel.actions.canPlay ? "primary" : "secondary"
                        text: qsTr("Prepare")
                        iconName: "bolt"
                        busy: panel.thisJob && Launcher.jobRunning && Launcher.jobMode === "prepare"
                        available: panel.actions.canPrepare === true
                        reason: Theme.tr(panel.actions.reason || "")
                        tooltip: qsTr("Translates the game offline and compiles its native machine, without starting it")
                        onClicked: Launcher.prepare(panel.entryId)
                    }
                    IconButton {
                        iconName: "star"
                        checked: panel.entry.favorite === true
                        tooltip: panel.entry.favorite ? qsTr("Remove from favorites") : qsTr("Add to favorites")
                        onClicked: Launcher.setFavorite(panel.entryId, !panel.entry.favorite)
                    }
                    IconButton { iconName: "folder"; tooltip: qsTr("Show file"); onClicked: Launcher.openFolder(panel.entry.path) }
                    IconButton { iconName: "refresh"; tooltip: qsTr("Identify again"); available: !panel.thisJob || !Launcher.jobRunning; onClicked: Launcher.reidentify(panel.entryId) }
                    IconButton { iconName: "trash"; tooltip: qsTr("Remove from library"); available: !(panel.thisJob && Launcher.jobRunning); tint: Theme.danger; onClicked: removeDialog.open() }
                }
            }

            // Live job for this entry
            Rectangle {
                Layout.fillWidth: true
                visible: panel.thisJob
                implicitHeight: jobColumn.implicitHeight + 24
                radius: Theme.radius
                color: Theme.surfaceSunken
                border.color: Theme.alpha(Theme.accentBright, 0.35)
                ColumnLayout {
                    id: jobColumn
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        Spinner { visible: Launcher.jobRunning; size: 14 }
                        Text {
                            Layout.fillWidth: true
                            text: Launcher.jobRunning ? Theme.tr(Launcher.jobStage) : Theme.tr(Launcher.jobMessage)
                            color: Theme.text
                            font.pixelSize: Theme.captionSize + 1
                            font.weight: Font.DemiBold
                            wrapMode: Text.WordWrap
                        }
                    }
                    ProgressLine { Layout.fillWidth: true; visible: Launcher.jobRunning; value: Launcher.jobProgress }
                }
            }

            SectionTitle { text: qsTr("History"); iconName: "clock"; Layout.fillWidth: true; Layout.topMargin: 6 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                InfoRow { Layout.fillWidth: true; label: qsTr("Added"); value: Launcher.formatDate(panel.entry.added || 0) }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last played"); value: panel.entry.lastPlayed > 0 ? Launcher.formatDate(panel.entry.lastPlayed) : qsTr("Never") }
                InfoRow { Layout.fillWidth: true; label: qsTr("Sessions"); value: String(panel.entry.playCount || 0) }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last prepared"); value: panel.entry.preparedAt > 0 ? Launcher.formatDate(panel.entry.preparedAt) : qsTr("Not yet") }
                InfoRow { Layout.fillWidth: true; label: qsTr("Last result"); value: Theme.resultLabel(panel.entry.lastResult || "") }
            }

            SectionTitle { text: qsTr("Game"); iconName: "disc"; Layout.fillWidth: true; Layout.topMargin: 6; visible: (panel.entry.details || []).length > 0 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: panel.entry.details || []
                    InfoRow {
                        required property var modelData
                        Layout.fillWidth: true
                        label: Theme.tr(modelData.label)
                        value: Theme.tr(modelData.value)
                        mono: modelData.mono === true
                        copyable: modelData.mono === true
                    }
                }
            }

            SectionTitle { text: qsTr("Save data"); iconName: "memory"; Layout.fillWidth: true; Layout.topMargin: 6; visible: panel.entry.kind === "game" }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: panel.entry.kind === "game"
                Repeater {
                    model: panel.saves
                    InfoRow {
                        required property var modelData
                        Layout.fillWidth: true
                        label: modelData.name
                        value: modelData.title + " · " + Launcher.formatDate(modelData.modified)
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: panel.saves.length === 0 ? qsTr("No saves yet. The game writes them to the Memory Stick during a session.")
                                                   : qsTr("Export, import and backups are on the Saves page.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize
                    wrapMode: Text.WordWrap
                }
            }

            SectionTitle { text: qsTr("File"); iconName: "file"; Layout.fillWidth: true; Layout.topMargin: 6 }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                InfoRow { Layout.fillWidth: true; label: qsTr("Location"); value: panel.entry.path || ""; mono: true; copyable: true }
                InfoRow { Layout.fillWidth: true; label: qsTr("Size"); value: panel.entry.size > 0 ? Launcher.formatSize(panel.entry.size) : "" }
            }
            Text {
                Layout.fillWidth: true
                Layout.topMargin: 4
                text: qsTr("The original file is only read. Prepared code, saves and diagnostics stay in the data folder, outside the package.")
                color: Theme.textFaint
                font.pixelSize: Theme.captionSize
                wrapMode: Text.WordWrap
            }
        }
    }
}
