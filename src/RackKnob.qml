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
    property bool midiLearnMode: false
    property bool midiLearning: false
    property bool midiMapped: false
    property bool hovered: dragArea.containsMouse || dragArea.pressed

    signal valueEdited(real nextValue, bool commit)
    signal dragFinished()
    signal learnSelected()

    readonly property int dialSize: small ? 20 : 30
    readonly property real norm: maxValue > minValue
        ? Math.max(0.0, Math.min(1.0, (value - minValue) / (maxValue - minValue)))
        : 0.0
    readonly property real angleDeg: -135.0 + norm * 270.0

    implicitWidth: Math.max(dialSize + 6, small ? 26 : 36)
    implicitHeight: dialSize + 13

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
        spacing: 2

        Item {
            width: root.dialSize + 2
            height: root.dialSize + 2
            anchors.horizontalCenter: parent.horizontalCenter

            // Outer 1px accent ring (signature eurorack-js industrial knob halo)
            Rectangle {
                anchors.fill: parent
                radius: width / 2
                color: "transparent"
                border.width: (root.hovered || root.midiLearning) ? 2 : 1
                border.color: root.midiLearning ? (theme.colors.yellow || "#c9a227") : theme.accent

                // Solid ink dial with crisp inner paper ring
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 1
                    radius: width / 2
                    color: theme.foreground
                    border.width: 2
                    border.color: theme.background

                    // Rotated paper-ink pointer notch
                    Item {
                        anchors.fill: parent
                        rotation: root.angleDeg

                        Rectangle {
                            width: root.small ? 2 : 3
                            height: root.small ? 6 : 9
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.top: parent.top
                            anchors.topMargin: 3
                            color: root.hovered ? theme.accent : theme.background
                        }
                    }
                }
            }

            // MIDI mapped dot indicator (matches eurorack-js .knob.midi-mapped::after)
            Rectangle {
                width: 6
                height: 6
                radius: 3
                anchors.top: parent.top
                anchors.right: parent.right
                visible: root.midiMapped
                color: theme.colors.yellow || "#c9a227"
                border.width: 1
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
            anchors.horizontalCenter: parent.horizontalCenter
            text: root.label.toUpperCase()
            font.family: "monospace"
            font.pixelSize: 7
            font.weight: Font.Black
            color: root.hovered ? theme.accent : theme.foreground
        }
    }
}
