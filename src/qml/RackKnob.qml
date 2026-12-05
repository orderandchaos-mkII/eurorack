import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Shapes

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

    readonly property int dialSize: compact ? 21 : (small ? 24 : 31)
    readonly property real norm: maxValue > minValue
        ? Math.max(0.0, Math.min(1.0, (value - minValue) / (maxValue - minValue)))
        : 0.0
    readonly property real valueAngleRad: (135.0 + norm * 270.0) * Math.PI / 180.0

    implicitWidth: compact ? 24 : (small ? 27 : 36)
    implicitHeight: dialSize + 11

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

            // Hybrid MSAA cap + analytical GPU CurveRenderer arcs & pointer (fast even on 128+ module patches)
            readonly property real rArc: Math.min(dialBox.width, dialBox.height) * 0.5 - 1.35
            readonly property real rCap: Math.max(4.0, rArc - (root.compact ? 2.7 : 3.2))
            readonly property color learnColor: theme.colors.yellow || "#c9a227"
            readonly property color capColor: theme.light
                ? Qt.lighter(theme.foreground, 1.25)
                : Qt.darker(theme.background, 1.45)

            // Matte anodized hardware knob body (1 GPU MSAA quad)
            Rectangle {
                anchors.centerIn: parent
                width: Math.round(dialBox.rCap * 2)
                height: width
                radius: width * 0.5
                antialiasing: true
                color: dialBox.capColor
                border.width: root.hovered ? 1.35 : 1.1
                border.color: root.midiLearning
                    ? dialBox.learnColor
                    : (root.hovered ? theme.accent : Qt.alpha(theme.foreground, 0.62))

                // Subtle top-face machined sheen
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: -0.4
                    width: Math.max(4, parent.width - 4)
                    height: width
                    radius: width * 0.5
                    antialiasing: true
                    color: theme.light ? Qt.alpha("#ffffff", 0.08) : Qt.alpha(theme.foreground, 0.08)
                }
            }

            Shape {
                id: knobShape
                anchors.fill: parent
                preferredRendererType: Shape.CurveRenderer
                antialiasing: true

                readonly property real cx: width * 0.5
                readonly property real cy: height * 0.5
                readonly property real dx: Math.cos(root.valueAngleRad)
                readonly property real dy: Math.sin(root.valueAngleRad)

                // 1. Background 270-degree track arc
                ShapePath {
                    fillColor: "transparent"
                    strokeColor: Qt.alpha(theme.foreground, 0.24)
                    strokeWidth: root.compact ? 1.55 : 1.85
                    capStyle: ShapePath.RoundCap
                    PathAngleArc {
                        centerX: knobShape.cx
                        centerY: knobShape.cy
                        radiusX: dialBox.rArc
                        radiusY: dialBox.rArc
                        startAngle: 135
                        sweepAngle: 270
                    }
                }

                // 2. Active value sweep arc
                ShapePath {
                    fillColor: "transparent"
                    strokeColor: (root.norm > 0.002 || root.hovered || root.midiLearning)
                        ? (root.midiLearning ? dialBox.learnColor : theme.accent)
                        : "transparent"
                    strokeWidth: (root.hovered || root.midiLearning)
                        ? (root.compact ? 2.0 : 2.3)
                        : (root.compact ? 1.65 : 1.95)
                    capStyle: ShapePath.RoundCap
                    PathAngleArc {
                        centerX: knobShape.cx
                        centerY: knobShape.cy
                        radiusX: dialBox.rArc
                        radiusY: dialBox.rArc
                        startAngle: 135
                        sweepAngle: Math.max(1.0, root.norm * 270.0)
                    }
                }

                // 3. Crisp high-contrast pointer notch
                ShapePath {
                    fillColor: "transparent"
                    strokeColor: root.hovered
                        ? theme.accent
                        : (theme.light ? theme.background : theme.foreground)
                    strokeWidth: root.compact ? 1.7 : (root.small ? 1.95 : 2.2)
                    capStyle: ShapePath.RoundCap
                    startX: knobShape.cx + knobShape.dx * (dialBox.rCap * 0.22)
                    startY: knobShape.cy + knobShape.dy * (dialBox.rCap * 0.22)
                    PathLine {
                        x: knobShape.cx + knobShape.dx * (dialBox.rCap * 0.88)
                        y: knobShape.cy + knobShape.dy * (dialBox.rCap * 0.88)
                    }
                }
            }

            // MIDI mapped corner indicator dot
            Rectangle {
                visible: root.midiMapped
                width: 5
                height: 5
                radius: 2.5
                antialiasing: true
                anchors.right: parent.right
                anchors.top: parent.top
                color: dialBox.learnColor
                border.width: 0.8
                border.color: theme.background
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
                    if (changedDuringDrag)
                        root.dragFinished()
                    changedDuringDrag = false
                }

                onDoubleClicked: {
                    if (!root.midiLearnMode)
                        root.valueEdited(root.defaultValue, true)
                }

                onWheel: function(wheel) {
                    if (root.midiLearnMode)
                        return
                    const dir = wheel.angleDelta.y > 0 ? 1 : -1
                    const step = root.stepSize > 0 ? root.stepSize : (root.maxValue - root.minValue) * 0.03
                    root.valueEdited(root.snap(root.value + dir * step), true)
                    wheel.accepted = true
                }
            }

            ToolTip {
                id: knobTip
                visible: dragArea.containsMouse || dragArea.pressed
                delay: dragArea.pressed ? 0 : 250
                text: root.label + ": " + root.formattedValue()
                padding: 5
                contentItem: Label {
                    text: knobTip.text
                    font.family: "monospace"
                    font.pixelSize: 10
                    font.weight: Font.DemiBold
                    color: theme.foreground
                }
                background: Rectangle {
                    color: theme.background
                    border.width: 1
                    border.color: theme.accent
                    radius: Math.min(3, theme.radius)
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
            font.letterSpacing: 0.25
            color: Qt.alpha(theme.foreground, 0.88)
        }
    }
}
