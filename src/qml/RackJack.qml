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
    property bool dropTarget: false

    signal clickedJack(string moduleId, string portId, bool isOutput)
    signal dragStarted(string moduleId, string portId, bool isOutput, bool shiftHeld, bool ctrlHeld, Item jackItem, real localX, real localY)
    signal dragMoved(Item jackItem, real localX, real localY)
    signal dragEnded(Item jackItem, real localX, real localY)
    signal disconnectRequested(string moduleId, string portId, bool isOutput)
    signal hoveredJack(string moduleId, string portId, string label, string signalType, bool isOutput, bool entered)
    signal jackPositionChanged(string key, Item jackItem)
    signal jackUnregistered(string key, Item jackItem)

    readonly property string jackKey: (isOutput ? "out:" : "in:") + moduleId + "." + portId
    objectName: "jack-" + (isOutput ? "out-" : "in-") + moduleId + "-" + portId

    implicitWidth: 28
    implicitHeight: 34

    function reportPosition() {
        jackPositionChanged(jackKey, socketOuter)
    }

    Component.onCompleted: reportPosition()
    Component.onDestruction: jackUnregistered(jackKey, socketOuter)
    onXChanged: reportPosition()
    onYChanged: reportPosition()

    Column {
        anchors.centerIn: parent
        spacing: 2

        Rectangle {
            id: socketOuter
            width: 24
            height: 24
            radius: 12
            anchors.horizontalCenter: parent.horizontalCenter
            color: root.dropTarget ? (theme.colors.green || theme.accent) : "transparent"
            border.width: (root.isOutput || root.activeSource || root.compatibleTarget || root.dropTarget || jackMouse.containsMouse) ? 2 : 0
            border.color: (root.compatibleTarget || root.dropTarget)
                ? (theme.colors.green || theme.accent)
                : theme.accent

            Rectangle {
                anchors.fill: parent
                anchors.margins: 2
                radius: width / 2
                color: (root.connected || root.activeSource) ? theme.accent : theme.background
                border.width: 1.5
                border.color: theme.foreground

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
                anchors.margins: -3
                hoverEnabled: true
                preventStealing: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.CrossCursor

                property real pressX: 0
                property real pressY: 0
                property bool leftPressed: false
                property bool didDrag: false
                property bool shiftDown: false
                property bool ctrlDown: false

                onEntered: root.hoveredJack(root.moduleId, root.portId, root.label, root.signalType, root.isOutput, true)
                onExited: root.hoveredJack(root.moduleId, root.portId, root.label, root.signalType, root.isOutput, false)

                onPressed: function(mouse) {
                    if (mouse.button === Qt.RightButton) {
                        root.disconnectRequested(root.moduleId, root.portId, root.isOutput)
                        mouse.accepted = true
                        return
                    }
                    pressX = mouse.x
                    pressY = mouse.y
                    leftPressed = true
                    didDrag = false
                    shiftDown = (mouse.modifiers & Qt.ShiftModifier) !== 0
                    ctrlDown = (mouse.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) !== 0
                    mouse.accepted = true
                }

                onPositionChanged: function(mouse) {
                    if (!pressed || !leftPressed)
                        return
                    if (!didDrag) {
                        const dx = mouse.x - pressX
                        const dy = mouse.y - pressY
                        if (dx * dx + dy * dy >= 16) {
                            didDrag = true
                            root.dragStarted(root.moduleId, root.portId, root.isOutput, shiftDown, ctrlDown, jackMouse, mouse.x, mouse.y)
                        }
                    }
                    if (didDrag) {
                        root.dragMoved(jackMouse, mouse.x, mouse.y)
                    }
                }

                onReleased: function(mouse) {
                    if (mouse.button !== Qt.LeftButton || !leftPressed)
                        return
                    leftPressed = false
                    if (didDrag) {
                        didDrag = false
                        root.dragEnded(jackMouse, mouse.x, mouse.y)
                    } else if (shiftDown) {
                        root.disconnectRequested(root.moduleId, root.portId, root.isOutput)
                    } else {
                        root.clickedJack(root.moduleId, root.portId, root.isOutput)
                    }
                    mouse.accepted = true
                }

                onCanceled: {
                    if (didDrag)
                        root.dragEnded(jackMouse, pressX, pressY)
                    leftPressed = false
                    didDrag = false
                }
            }
        }

        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.label.toUpperCase()
            font.family: "monospace"
            font.pixelSize: 7
            font.weight: Font.Black
            color: theme.foreground
        }
    }
}
