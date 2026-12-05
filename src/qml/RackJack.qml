import QtQuick
import Eurorack 1.0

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
    property bool compact: false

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

    readonly property int socketSize: compact ? 20 : 22
    implicitWidth: compact ? 23 : 26
    implicitHeight: socketSize + 10

    function reportPosition() {
        jackPositionChanged(jackKey, socketOuter)
    }

    Component.onCompleted: reportPosition()
    Component.onDestruction: jackUnregistered(jackKey, socketOuter)
    onXChanged: reportPosition()
    onYChanged: reportPosition()

    Column {
        anchors.centerIn: parent
        spacing: 1

        RackJackItem {
            id: socketOuter
            width: root.socketSize
            height: root.socketSize
            anchors.horizontalCenter: parent.horizontalCenter

            isOutput: root.isOutput
            connected: root.connected
            activeSource: root.activeSource
            compatibleTarget: root.compatibleTarget
            dropTarget: root.dropTarget
            hovered: jackMouse.containsMouse
            backgroundColor: theme.background
            foregroundColor: theme.foreground
            accentColor: theme.accent
            okColor: theme.colors.green || theme.accent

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
                            root.dragStarted(root.moduleId, root.portId, root.isOutput,
                                             shiftDown, ctrlDown, jackMouse, mouse.x, mouse.y)
                        }
                    }
                    if (didDrag)
                        root.dragMoved(jackMouse, mouse.x, mouse.y)
                }

                onReleased: function(mouse) {
                    if (!leftPressed)
                        return
                    leftPressed = false
                    if (didDrag) {
                        didDrag = false
                        root.dragEnded(jackMouse, mouse.x, mouse.y)
                    } else {
                        root.clickedJack(root.moduleId, root.portId, root.isOutput)
                    }
                    mouse.accepted = true
                }

                onCanceled: {
                    if (didDrag) {
                        didDrag = false
                        root.dragEnded(jackMouse, -10000, -10000)
                    }
                    leftPressed = false
                }
            }
        }

        Text {
            width: root.implicitWidth
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: root.label.toUpperCase()
            font.family: "sans-serif"
            font.pixelSize: 7
            font.weight: Font.DemiBold
            font.letterSpacing: 0.2
            color: Qt.alpha(theme.foreground, 0.85)
        }
    }
}
