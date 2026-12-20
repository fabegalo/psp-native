import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NativeLauncher
import NativeLauncher.Backend

// Keyboard bindings the session window reads (PSP_NATIVE_KEYMAP); XInput pad 1 is fixed.
Flickable {
    id: page
    contentHeight: column.implicitHeight + Theme.pagePadding * 2
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: AppScrollBar {}

    readonly property var labels: ({
        Up: qsTr("D-pad up"), Down: qsTr("D-pad down"), Left: qsTr("D-pad left"), Right: qsTr("D-pad right"),
        Cross: qsTr("Cross ✕"), Circle: qsTr("Circle ○"), Square: qsTr("Square □"), Triangle: qsTr("Triangle △"),
        L: qsTr("L trigger"), R: qsTr("R trigger"), Start: "START", Select: "SELECT",
        AnalogUp: qsTr("Analog up"), AnalogDown: qsTr("Analog down"), AnalogLeft: qsTr("Analog left"), AnalogRight: qsTr("Analog right"),
        Home: qsTr("HOME (game menu in XMB sessions)")
    })

    ColumnLayout {
        id: column
        x: Theme.pagePadding
        y: Theme.pagePadding
        width: Math.min(page.width - Theme.pagePadding * 2, 980)
        spacing: 22

        PageHeader {
            Layout.fillWidth: true
            title: qsTr("Controls")
            subtitle: qsTr("Applied when the next session starts")
        }

        Card {
            Layout.fillWidth: true
            ColumnLayout {
                anchors.fill: parent
                spacing: 14
                SectionTitle {
                    text: qsTr("Keyboard")
                    iconName: "key"
                    Layout.fillWidth: true
                    AppButton { text: qsTr("Restore default keys"); iconName: "refresh"; compact: true; variant: "ghost"; onClicked: Launcher.resetKeys() }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Select a button, then press the key for it; Esc cancels. F8 is reserved for the diagnostic raster toggle. Each key can drive only one button.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                GridLayout {
                    id: keyGrid
                    Layout.fillWidth: true
                    columns: 3
                    columnSpacing: 10
                    rowSpacing: 8
                    property string capturing: ""
                    property string conflict: ""
                    Repeater {
                        model: Launcher.keyBindings
                        AppButton {
                            required property var modelData
                            Layout.fillWidth: true
                            compact: true
                            variant: keyGrid.capturing === modelData.button ? "primary" : "secondary"
                            text: (page.labels[modelData.button] || modelData.button) + "  ·  "
                                  + (keyGrid.capturing === modelData.button ? qsTr("Press a key") : modelData.name)
                            onClicked: { keyGrid.capturing = modelData.button; keyCapture.forceActiveFocus() }
                        }
                    }
                    Item {
                        id: keyCapture
                        focus: keyGrid.capturing.length > 0
                        Keys.onPressed: event => {
                            if (event.key !== Qt.Key_Escape) {
                                const before = Launcher.keyBindings.filter(b => b.button !== keyGrid.capturing)
                                if (!Launcher.bindKey(keyGrid.capturing, event.key)) keyGrid.conflict = qsTr("That key cannot be bound.")
                                else {
                                    const vk = Launcher.keyBindings.find(b => b.button === keyGrid.capturing).vk
                                    const other = before.find(b => b.vk === vk)
                                    keyGrid.conflict = other ? qsTr("%1 also uses this key; give it another one before playing.").arg(page.labels[other.button] || other.button) : ""
                                }
                            }
                            keyGrid.capturing = ""
                            event.accepted = true
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    visible: keyGrid.conflict.length > 0
                    text: keyGrid.conflict
                    color: Theme.warning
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
                SectionTitle { text: qsTr("Controller"); iconName: "gamepad"; Layout.fillWidth: true }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("The first XInput controller (Xbox-compatible) works alongside the keyboard: D-pad = D-pad, left stick = analog stick, A = Cross, B = Circle, X = Square, Y = Triangle, LB/RB = L/R, Start and Back = START and SELECT. Press the right stick (R3) for HOME.")
                    color: Theme.textMuted
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("The session releases every input when its window loses focus.")
                    color: Theme.textFaint
                    font.pixelSize: Theme.captionSize + 1
                    wrapMode: Text.WordWrap
                }
            }
        }
    }
}
