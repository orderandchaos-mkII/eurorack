import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import Eurorack 1.0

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

        RackDialItem {
            id: dialBox
            width: root.dialSize + 2
            height: root.dialSize + 2
            anchors.horizontalCenter: parent.horizontalCenter

            norm: root.norm
            compact: root.compact
            small: root.small
            hovered: root.hovered
            midiLearning: root.midiLearning
            midiMapped: root.midiMapped
            lightTheme: theme.light
            backgroundColor: theme.background
            foregroundColor: theme.foreground
            accentColor: theme.accent
            learnColor: theme.colors.yellow || "#c9a227"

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

            // Lazy tooltip: zero popup QObjects allocated for non-hovered knobs.
            Loader {
                active: dragArea.containsMouse || dragArea.pressed
                sourceComponent: Component {
                    ToolTip {
                        id: knobTip
                        parent: dialBox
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
            font.letterSpacing: 0.25
            color: Qt.alpha(theme.foreground, 0.88)
        }
    }
}
