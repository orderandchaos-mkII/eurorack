import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

Item {
    id: root

    property string moduleId: ""
    property string portId: ""
    property string label: ""
    property string signalType: "any"
    property bool isOutput: false
    property bool connected: false
    property bool activeSource: false
    property bool compatibleTarget: false

    signal clickedJack(string moduleId, string portId, bool isOutput)
    signal disconnectRequested(string moduleId, string portId, bool isOutput)
    signal hoveredJack(string moduleId, string portId, string label, string signalType, bool isOutput, bool entered)
    signal jackPositionChanged(string key, Item jackItem)

    readonly property string jackKey: (isOutput ? "out:" : "in:") + moduleId + "." + portId

    implicitWidth: 28
    implicitHeight: 34

    function reportPosition() {
        jackPositionChanged(jackKey, socketOuter)
    }

    Component.onCompleted: reportPosition()
    onXChanged: reportPosition()
    onYChanged: reportPosition()

    Column {
        anchors.centerIn: parent
        spacing: 2

        // Outer halo for output jacks and active patching highlights (eurorack-js industrial style)
        Rectangle {
            id: socketOuter
            width: 24
            height: 24
            radius: 12
            anchors.horizontalCenter: parent.horizontalCenter
            color: "transparent"
            border.width: (root.isOutput || root.activeSource || root.compatibleTarget || jackMouse.containsMouse) ? 1.5 : 0
            border.color: root.compatibleTarget
                ? (theme.colors.green || theme.accent)
                : theme.accent

            // Main 3.5mm jack socket face
            Rectangle {
                anchors.fill: parent
                anchors.margins: 1.5
                radius: width / 2
                color: (root.connected || root.activeSource) ? theme.accent : theme.background
                border.width: 1.5
                border.color: theme.foreground

                // Inner socket bore
                Rectangle {
                    anchors.centerIn: parent
                    width: 8
                    height: 8
                    radius: 4
                    color: theme.foreground
                }
            }

            MouseArea {
                id: jackMouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.CrossCursor

                onEntered: root.hoveredJack(root.moduleId, root.portId, root.label, root.signalType, root.isOutput, true)
                onExited: root.hoveredJack(root.moduleId, root.portId, root.label, root.signalType, root.isOutput, false)

                onClicked: function(mouse) {
                    if (mouse.button === Qt.RightButton || (mouse.modifiers & Qt.ShiftModifier)) {
                        root.disconnectRequested(root.moduleId, root.portId, root.isOutput)
                    } else {
                        root.clickedJack(root.moduleId, root.portId, root.isOutput)
                    }
                    mouse.accepted = true
                }
            }
        }

        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.label.toUpperCase()
            font.family: "monospace"
            font.pixelSize: 7
            font.weight: Font.Black
            color: (root.isOutput || root.activeSource) ? theme.foreground : theme.foreground
        }
    }
}
