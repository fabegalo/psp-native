import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

Flickable {
    id: page
    signal navigate(int index)
    signal showGame(string id)
    signal requestImport()
    signal requestTools()

    readonly property bool shortWindow: height < 700
    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    function startConsole() { return Launcher.play(page.bootId) }

    readonly property string bootId: "xmb:" + Launcher.insertedDisc
    readonly property var disc: Launcher.revision >= 0 ? Launcher.entry(Launcher.insertedDisc) : ({})
    readonly property var consoleAction: Launcher.revision >= 0 ? Launcher.actions(bootId) : ({})
    readonly property bool configured: !consoleAction.needsFlash
    readonly property bool checking: !Launcher.toolchain.checked || Launcher.toolchainChecking
    readonly property bool blocked: configured && !checking && !Launcher.jobRunning && !consoleAction.canPlay
    readonly property bool needsTools: !checking && Launcher.toolchain.pythonReady === true && Launcher.toolchain.buildReady !== true
                                       && !consoleAction.canPlay && configured

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: page.width - Theme.pagePadding * 2
        spacing: page.shortWindow ? 14 : 20

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("My PSP")
            AppButton {
                text: qsTr("Add games")
                iconName: "plus"
                onClicked: page.requestImport()
            }
        }

        Rectangle {
            id: hero
            Layout.fillWidth: true
            implicitHeight: Math.max(page.shortWindow ? 166 : 202, boot.implicitHeight + 48)
            color: "#0a1c34"
            radius: Theme.radiusLarge
            border.color: "#204779"

            // Reuse only the console illustration from the project banner.
            Item {
                anchors.right: parent.right
                anchors.rightMargin: 22
                anchors.verticalCenter: parent.verticalCenter
                width: height * 2.04
                height: Math.min(hero.height - 16, hero.width * 0.245)
                clip: true
                Image {
                    id: device
                    height: parent.height
                    width: height * Launcher.brand.bannerAspect
                    x: -width * 0.573
                    source: "qrc:/assets/banner.webp"
                    fillMode: Image.Stretch
                    smooth: true
                }
                Rectangle {
                    anchors.fill: parent
                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: hero.color }
                        GradientStop { position: 0.075; color: "transparent" }
                        GradientStop { position: 0.92; color: "transparent" }
                        GradientStop { position: 1; color: hero.color }
                    }
                }
                Rectangle {
                    anchors.fill: parent
                    gradient: Gradient {
                        GradientStop { position: 0; color: hero.color }
                        GradientStop { position: 0.08; color: "transparent" }
                        GradientStop { position: 0.88; color: "transparent" }
                        GradientStop { position: 1; color: hero.color }
                    }
                }
            }

            ColumnLayout {
                id: boot
                anchors.left: parent.left
                anchors.leftMargin: 28
                anchors.verticalCenter: parent.verticalCenter
                width: hero.width * 0.5 - 52
                spacing: 10
                Text {
                    text: "PSP-1000"
                    color: Theme.text
                    font.pixelSize: 27
                    font.weight: Font.Bold
                }
                Text {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.bodySize
                    color: Theme.highlight
                    text: !page.configured ? qsTr("Add the PSP 6.61 update file (EBOOT.PBP) to use the original menu.")
                        : page.blocked ? Theme.tr(page.consoleAction.reason)
                        : page.disc.id ? page.disc.title : qsTr("System 6.61 · No disc")
                    textFormat: Text.PlainText
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Text {
                    visible: !!page.disc.id && page.configured && !page.blocked
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.accentBright
                    text: qsTr("In the PSP menu, choose Game → UMD.")
                    font.pixelSize: Theme.bodySize - 1
                }
                AppButton {
                    objectName: "bootConsole"
                    Layout.topMargin: 10
                    iconName: !page.configured ? "folder" : page.needsTools ? "download" : page.blocked ? "wrench" : "play"
                    variant: "primary"
                    text: !page.configured ? qsTr("Set up PSP") : page.needsTools ? qsTr("Install tools") : page.blocked ? qsTr("Check setup")
                        : page.checking ? qsTr("Checking…") : qsTr("Start PSP")
                    available: !Launcher.jobRunning && (!page.configured || page.needsTools || page.blocked || !!page.consoleAction.canPlay)
                    reason: Theme.tr(page.consoleAction.reason)
                    onClicked: {
                        if (!page.configured) page.navigate(2)
                        else if (page.needsTools) page.requestTools()
                        else if (page.blocked) page.navigate(7)
                        else page.startConsole()
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            Text {
                Layout.fillWidth: true
                text: qsTr("My games")
                font.pixelSize: Theme.titleSize
                font.weight: Font.DemiBold
                color: Theme.text
            }
            AppButton {
                variant: "ghost"
                compact: true
                text: qsTr("View library")
                iconName: "library"
                onClicked: page.navigate(1)
            }
        }
        Text {
            visible: Launcher.gameCount === 0
            text: qsTr("Add an ISO or a homebrew file to get started.")
            color: Theme.textMuted
            font.pixelSize: Theme.bodySize
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 10
            Repeater {
                model: Launcher.recentGames
                delegate: Rectangle {
                    id: game
                    required property int index
                    required property string entryId
                    required property string title
                    required property string cover
                    required property string status
                    readonly property var state: Launcher.revision >= 0 ? Launcher.actions(entryId) : ({})
                    readonly property bool umd: Theme.isDisc(status)
                    readonly property bool inserted: Launcher.insertedDisc === entryId
                    visible: index < 5
                    Layout.fillWidth: true
                    implicitHeight: page.shortWindow ? 76 : 88
                    color: inserted ? "#10243c" : details.hovered ? Theme.surfaceHover : Theme.surface
                    border.color: details.activeFocus || inserted ? Theme.accentBright : Theme.border
                    radius: Theme.radius
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 16
                        anchors.rightMargin: 18
                        spacing: 18
                        ItemDelegate {
                            id: details
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Accessible.name: game.title + ", " + qsTr("Details")
                            hoverEnabled: true
                            padding: 0
                            background: Item {}
                            onClicked: page.showGame(game.entryId)
                            contentItem: RowLayout {
                                spacing: 18
                                Rectangle {
                                    Layout.preferredWidth: 104
                                    Layout.preferredHeight: 58
                                    radius: 6
                                    color: "#162944"
                                    Icon { anchors.centerIn: parent; name: "gamepad"; color: Theme.accentBright; size: 28; visible: icon.status !== Image.Ready }
                                    Image {
                                        id: icon
                                        anchors.fill: parent
                                        source: game.cover
                                        fillMode: Image.PreserveAspectFit
                                        asynchronous: true
                                    }
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    Text {
                                        Layout.fillWidth: true
                                        text: game.title
                                        textFormat: Text.PlainText
                                        color: Theme.text
                                        elide: Text.ElideRight
                                        font.pixelSize: Theme.subtitleSize
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        color: Theme.textMuted
                                        font.pixelSize: Theme.bodySize - 1
                                        text: game.inserted ? qsTr("Disc inserted") : game.status === "media"
                                            ? qsTr("Not prepared") : game.umd ? qsTr("PSP disc") : Theme.statusLabel(game.status)
                                    }
                                }
                            }
                        }
                        AppButton {
                            objectName: "gameAction-" + game.entryId
                            text: game.inserted ? qsTr("Eject") : game.umd && game.state.canPlay ? qsTr("Insert disc")
                                : game.umd && game.state.canPrepare ? qsTr("Prepare")
                                : game.state.canPlay ? qsTr("Play") : qsTr("Details")
                            iconName: game.inserted || (game.umd && game.state.canPlay) ? "disc"
                                : game.umd && game.state.canPrepare ? "bolt" : game.state.canPlay ? "play" : "info"
                            available: !Launcher.jobRunning
                            onClicked: {
                                if (game.umd && !game.inserted && !game.state.canPlay) {
                                    if (game.state.canPrepare) Launcher.prepare(game.entryId)
                                    else page.showGame(game.entryId)
                                } else if (game.umd) {
                                    if (Launcher.insertDisc(game.inserted ? "" : game.entryId)) page.contentY = 0
                                } else if (game.state.canPlay) Launcher.play(game.entryId)
                                else page.showGame(game.entryId)
                            }
                        }
                    }
                }
            }
        }
    }
}