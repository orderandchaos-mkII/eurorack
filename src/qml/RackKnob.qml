import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

Item {
    id: root

    property string label: ""
    property real value: 0.5
    property real minValue: 0.0
    property real maxValue: 1.0
    property real defaultValue: 0.5
    property real stepSize: 0.0
    property var positions: []
    property bool small: false
    property bool compact: false
    property bool midiLearnMode: false
    property bool midiLearning: false
    property bool midiMapped: false
    property bool hovered: dragArea.containsMouse || dragArea.pressed

    signal valueEdited(real nextValue, bool commit)
    signal dragFinished()
    signal learnSelected()

    readonly property int dialSize: compact ? 20 : (small ? 23 : 30)
    readonly property real norm: maxValue > minValue
        ? Math.max(0.0, Math.min(1.0, (value - minValue) / (maxValue - minValue)))
        : 0.0
    readonly property real angleDeg: -135.0 + norm * 270.0

    implicitWidth: compact ? 24 : (small ? 27 : 36)
    implicitHeight: dialSize + 12

    function snap(raw) {
        let clamped = Math.max(minValue, Math.min(maxValue, raw))
        if (stepSize > 0.0) {
            clamped = Math.round((clamped - minValue) / stepSize) * stepSize + minValue
            clamped = Math.max(minValue, Math.min(maxValue, clamped))
        }
        return clamped
    }

    function formattedValue() {
        if (positions && positions.length > 0) {
            const idx = Math.round(value - minValue)
            if (idx >= 0 && idx < positions.length)
                return positions[idx]
        }
        if (stepSize >= 1.0)
            return Math.round(value).toString()
        if (maxValue - minValue > 10.0)
            return value.toFixed(0)
        return value.toFixed(2)
    }

    Column {
        anchors.centerIn: parent
        spacing: 1

        Item {
            id: dialBox
            width: root.dialSize + 2
            height: root.dialSize + 2
            anchors.horizontalCenter: parent.horizontalCenter

            // 3x supersampled antialiased vector knob (halo track, value arc, cap, pointer mark)
            Canvas {
                id: knobCanvas
                readonly property int ssaa: 3
                anchors.centerIn: parent
                width: Math.max(3, Math.round(parent.width * ssaa))
                height: Math.max(3, Math.round(parent.height * ssaa))
                scale: 1.0 / ssaa
                antialiasing: true
                smooth: true
                renderTarget: Canvas.Image

                property real pNorm: root.norm
                property bool pHovered: root.hovered
                property bool pLearning: root.midiLearning
                property bool pMapped: root.midiMapped
                property color pFg: theme.foreground
                property color pBg: theme.background
                property color pAccent: theme.accent
                property color pLearnCol: theme.colors.yellow || "#c9a227"

                onPNormChanged: requestPaint()
                onPHoveredChanged: requestPaint()
                onPLearningChanged: requestPaint()
                onPMappedChanged: requestPaint()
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
                    const outerR = Math.min(w, h) * 0.5 - 1.25
                    const capR = outerR - (root.compact ? 2.1 : 2.6)
                    const startAng = (135.0) * Math.PI / 180.0
                    const sweepSpan = (270.0) * Math.PI / 180.0
                    const endAng = startAng + sweepSpan
                    const valAng = startAng + pNorm * sweepSpan

                    // Background arc track
                    ctx.lineCap = "round"
                    ctx.lineWidth = root.compact ? 1.3 : 1.6
                    ctx.strokeStyle = Qt.alpha(pFg, 0.24)
                    ctx.beginPath()
                    ctx.arc(cx, cy, outerR, startAng, endAng, false)
                    ctx.stroke()

                    // Active value arc (accent or MIDI-learn highlight)
                    ctx.lineWidth = (pHovered || pLearning) ? (root.compact ? 1.9 : 2.2) : (root.compact ? 1.45 : 1.75)
                    ctx.strokeStyle = pLearning ? pLearnCol : pAccent
                    if (pNorm > 0.002 || pHovered || pLearning) {
                        ctx.beginPath()
                        ctx.arc(cx, cy, outerR, startAng, Math.max(startAng + 0.04, valAng), false)
                        ctx.stroke()
                    }

                    // Matte knob body
                    ctx.fillStyle = pFg
                    ctx.beginPath()
                    ctx.arc(cx, cy, capR, 0, Math.PI * 2)
                    ctx.fill()

                    // Crisp inset skirt ring
                    ctx.lineWidth = 1.0
                    ctx.strokeStyle = Qt.alpha(pBg, 0.7)
                    ctx.beginPath()
                    ctx.arc(cx, cy, Math.max(1.0, capR - 0.8), 0, Math.PI * 2)
                    ctx.stroke()

                    // Anti-aliased rotated pointer mark
                    const dx = Math.cos(valAng)
                    const dy = Math.sin(valAng)
                    const rInner = capR * 0.22
                    const rOuter = capR * 0.84
                    ctx.lineCap = "round"
                    ctx.lineWidth = root.compact ? 1.7 : (root.small ? 2.0 : 2.4)
                    ctx.strokeStyle = pHovered ? pAccent : pBg
                    ctx.beginPath()
                    ctx.moveTo(cx + dx * rInner, cy + dy * rInner)
                    ctx.lineTo(cx + dx * rOuter, cy + dy * rOuter)
                    ctx.stroke()

                    // MIDI mapped corner indicator
                    if (pMapped) {
                        ctx.fillStyle = pLearnCol
                        ctx.beginPath()
                        ctx.arc(w - 3.0, 3.0, 2.5, 0, Math.PI * 2)
                        ctx.fill()
                        ctx.lineWidth = 0.8
                        ctx.strokeStyle = pBg
                        ctx.stroke()
                    }

                    ctx.restore()
                }
            }

            MouseArea {
                id: dragArea
                anchors.fill: parent
                anchors.margins: -3
                hoverEnabled: true
                preventStealing: true
                cursorShape: root.midiLearnMode ? Qt.CrossCursor : Qt.SizeVerCursor

                property real pressY: 0
                property real startVal: 0
                property bool changedDuringDrag: false

                onPressed: function(mouse) {
                    if (root.midiLearnMode) {
                        root.learnSelected()
                        mouse.accepted = true
                        return
                    }
                    pressY = mouse.y
                    startVal = root.value
                    changedDuringDrag = false
                    mouse.accepted = true
                }

                onPositionChanged: function(mouse) {
                    if (!pressed || root.midiLearnMode)
                        return
                    const range = root.maxValue - root.minValue
                    const travel = root.stepSize > 0 ? 110.0 : 150.0
                    const next = root.snap(startVal + ((pressY - mouse.y) / travel) * range)
                    if (Math.abs(next - root.value) > 1e-6) {
                        changedDuringDrag = true
                        root.valueEdited(next, false)
                    }
                }

                onReleased: {
                    if (!root.midiLearnMode && changedDuringDrag)
                        root.dragFinished()
                    changedDuringDrag = false
                }

                onDoubleClicked: {
                    if (!root.midiLearnMode)
                        root.valueEdited(root.snap(root.defaultValue), true)
                }

                onWheel: function(wheel) {
                    if (root.midiLearnMode)
                        return
                    const range = root.maxValue - root.minValue
                    const deltaStep = root.stepSize > 0 ? root.stepSize : range / 40.0
                    const dir = wheel.angleDelta.y > 0 ? 1 : -1
                    const next = root.snap(root.value + dir * deltaStep)
                    if (Math.abs(next - root.value) > 1e-6)
                        root.valueEdited(next, true)
                    wheel.accepted = true
                }
            }

            ToolTip.visible: dragArea.pressed || dragArea.containsMouse
            ToolTip.delay: dragArea.pressed ? 0 : 400
            ToolTip.text: root.label.toUpperCase() + ": " + root.formattedValue()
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
            color: root.hovered ? theme.accent : theme.foreground
        }
    }
}
