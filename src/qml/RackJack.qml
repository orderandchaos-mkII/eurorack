import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Shapes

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

        Item {
            id: socketOuter
            width: root.socketSize
            height: root.socketSize
            anchors.horizontalCenter: parent.horizontalCenter

            // Analytical GPU-antialiased 3.5mm Eurorack jack socket
            Shape {
                id: jackShape
                anchors.fill: parent
                preferredRendererType: Shape.CurveRenderer
                antialiasing: true

                readonly property real cx: width * 0.5
                readonly property real cy: height * 0.5
                readonly property real rOuter: Math.min(width, height) * 0.5 - 1.0
                readonly property real rNut: rOuter - 1.9
                readonly property real rHole: rNut * 0.48
                readonly property color okColor: theme.colors.green || theme.accent
                readonly property bool showHalo: root.isOutput || root.activeSource || root.compatibleTarget || root.dropTarget || jackMouse.containsMouse

                // Outer halo ring (output ring / hover / drop / compatible target)
                ShapePath {
                    fillColor: root.dropTarget ? Qt.alpha(jackShape.okColor, 0.28) : "transparent"
                    strokeColor: jackShape.showHalo
                        ? ((root.compatibleTarget || root.dropTarget) ? jackShape.okColor : theme.accent)
                        : "transparent"
                    strokeWidth: (root.dropTarget || root.activeSource || jackMouse.containsMouse) ? 1.7 : 1.25
                    PathAngleArc {
                        centerX: jackShape.cx
                        centerY: jackShape.cy
                        radiusX: jackShape.rOuter
                        radiusY: jackShape.rOuter
                        startAngle: 0
                        sweepAngle: 360
                    }
                }

                // Socket sleeve / hex-nut face
                ShapePath {
                    fillColor: (root.connected || root.activeSource) ? theme.accent : theme.background
                    strokeColor: Qt.alpha(theme.foreground, 0.88)
                    strokeWidth: 1.3
                    PathAngleArc {
                        centerX: jackShape.cx
                        centerY: jackShape.cy
                        radiusX: jackShape.rNut
                        radiusY: jackShape.rNut
                        startAngle: 0
                        sweepAngle: 360
                    }
                }

                // Center 3.5mm jack bore
                ShapePath {
                    fillColor: theme.foreground
                    strokeColor: "transparent"
                    strokeWidth: 0
                    PathAngleArc {
                        centerX: jackShape.cx
                        centerY: jackShape.cy
                        radiusX: jackShape.rHole
                        radiusY: jackShape.rHole
                        startAngle: 0
                        sweepAngle: 360
                    }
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

        Label {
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
