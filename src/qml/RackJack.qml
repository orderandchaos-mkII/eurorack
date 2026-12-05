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

            // 3x supersampled antialiased Eurorack 3.5mm jack socket
            Canvas {
                id: jackCanvas
                readonly property int ssaa: 3
                anchors.centerIn: parent
                width: Math.max(3, Math.round(parent.width * ssaa))
                height: Math.max(3, Math.round(parent.height * ssaa))
                scale: 1.0 / ssaa
                antialiasing: true
                smooth: true
                renderTarget: Canvas.Image

                property bool pIsOut: root.isOutput
                property bool pConnected: root.connected
                property bool pActive: root.activeSource
                property bool pCompat: root.compatibleTarget
                property bool pDrop: root.dropTarget
                property bool pHovered: jackMouse.containsMouse
                property color pFg: theme.foreground
                property color pBg: theme.background
                property color pAccent: theme.accent
                property color pOk: theme.colors.green || theme.accent

                onPIsOutChanged: requestPaint()
                onPConnectedChanged: requestPaint()
                onPActiveChanged: requestPaint()
                onPCompatChanged: requestPaint()
                onPDropChanged: requestPaint()
                onPHoveredChanged: requestPaint()
                onPFgChanged: requestPaint()
                onPBgChanged: requestPaint()
                onPAccentChanged: requestPaint()
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()

                onPaint: {
                    const ctx = getContext("2d")
                    const w = parent.width
                    const h = parent.height
                    ctx.save()
                    ctx.setTransform(ssaa, 0, 0, ssaa, 0, 0)
                    ctx.clearRect(0, 0, w, h)

                    const cx = w * 0.5
                    const cy = h * 0.5
                    const rOuter = Math.min(w, h) * 0.5 - 1.0
                    const rNut = rOuter - 1.8
                    const rHole = rNut * 0.48

                    // Outer halo ring (output indicator / hover / compatible target / drop target)
                    if (pDrop) {
                        ctx.fillStyle = Qt.alpha(pOk, 0.28)
                        ctx.beginPath()
                        ctx.arc(cx, cy, rOuter, 0, Math.PI * 2)
                        ctx.fill()
                    }
                    if (pIsOut || pActive || pCompat || pDrop || pHovered) {
                        ctx.lineWidth = (pDrop || pActive || pHovered) ? 1.8 : 1.3
                        ctx.strokeStyle = (pCompat || pDrop) ? pOk : pAccent
                        ctx.beginPath()
                        ctx.arc(cx, cy, rOuter, 0, Math.PI * 2)
                        ctx.stroke()
                    }

                    // Socket sleeve / nut face
                    ctx.fillStyle = (pConnected || pActive) ? pAccent : pBg
                    ctx.beginPath()
                    ctx.arc(cx, cy, rNut, 0, Math.PI * 2)
                    ctx.fill()

                    ctx.lineWidth = 1.4
                    ctx.strokeStyle = pFg
                    ctx.beginPath()
                    ctx.arc(cx, cy, rNut, 0, Math.PI * 2)
                    ctx.stroke()

                    // Center 3.5mm jack bore
                    ctx.fillStyle = pFg
                    ctx.beginPath()
                    ctx.arc(cx, cy, rHole, 0, Math.PI * 2)
                    ctx.fill()

                    ctx.restore()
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
            width: root.implicitWidth + 2
            anchors.horizontalCenter: parent.horizontalCenter
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: root.label.toUpperCase()
            font.family: "monospace"
            font.pixelSize: 7
            font.weight: Font.Black
            color: jackMouse.containsMouse ? theme.accent : theme.foreground
        }
    }
}
