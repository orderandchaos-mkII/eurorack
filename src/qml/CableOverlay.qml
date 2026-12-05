import QtQuick
import QtQuick.Shapes

// Analytical GPU-rendered Eurorack patch cables (resolution-independent at any rackScale/DPI)
Item {
    id: overlay

    property var cables: []
    property var jackItems: ({})
    property var ghostJackItems: ({})
    property bool moduleDragActive: false
    property int layoutRevision: 0
    property int internalRevision: 0
    readonly property int effectiveRevision: layoutRevision + internalRevision
    property bool dimmed: false
    property string pendingKey: ""
    property string detachedCableId: ""
    property int detachedColorIndex: 0
    property real pointerX: 0
    property real pointerY: 0
    property bool pointerActive: false

    // Vivid industrial cable palette harmonized with Omarchy's theme
    property color c0: theme.accent
    property color c1: theme.colors.cyan || "#0984e3"
    property color c2: theme.colors.green || "#00b894"
    property color c3: theme.colors.magenta || "#e84393"
    property color c4: theme.colors.yellow || "#fdcb6e"
    property color c5: theme.colors.blue || "#6c5ce7"

    // Never mutate the bound layoutRevision property; bump internalRevision instead.
    function requestPaint() {
        internalRevision += 1
    }

    onCablesChanged: internalRevision += 1
    onWidthChanged: internalRevision += 1
    onHeightChanged: internalRevision += 1
    onModuleDragActiveChanged: internalRevision += 1

    function cableColor(idx) {
        const palette = [c0, c1, c2, c3, c4, c5]
        return palette[idx % palette.length]
    }

    function jackCenter(key, rev) {
        void rev
        let item = null
        if (moduleDragActive && ghostJackItems && ghostJackItems[key])
            item = ghostJackItems[key]
        else
            item = jackItems[key]
        if (!item || !item.parent || !overlay.parent)
            return null
        return item.mapToItem(overlay, item.width * 0.5, item.height * 0.5)
    }

    Repeater {
        id: cableRepeater
        objectName: "cableRepeater"
        model: overlay.cables

        delegate: Shape {
            id: cableShape
            required property var modelData
            objectName: "cable-" + modelData.fromModule + "-" + modelData.fromPort + "-" + modelData.toModule + "-" + modelData.toPort
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer
            antialiasing: true
            opacity: (overlay.dimmed || overlay.pendingKey !== "") ? 0.22 : 1.0
            Behavior on opacity { NumberAnimation { duration: 90 } }

            readonly property bool isDetached: overlay.detachedCableId !== "" && modelData.id === overlay.detachedCableId
            readonly property var p1: overlay.jackCenter("out:" + modelData.fromModule + "." + modelData.fromPort, overlay.effectiveRevision)
            readonly property var p2: overlay.jackCenter("in:" + modelData.toModule + "." + modelData.toPort, overlay.effectiveRevision)
            readonly property bool valid: !isDetached && p1 !== null && p2 !== null
            readonly property real x1: valid ? p1.x : 0
            readonly property real y1: valid ? p1.y : 0
            readonly property real x2: valid ? p2.x : 0
            readonly property real y2: valid ? p2.y : 0
            readonly property real sag: Math.min(96.0, Math.abs(x2 - x1) * 0.28 + 28.0)
            readonly property color col: overlay.cableColor(modelData.colorIndex)
            visible: valid

            // Soft drop shadow
            ShapePath {
                fillColor: "transparent"
                strokeColor: Qt.rgba(0, 0, 0, 0.30)
                strokeWidth: 5.4
                capStyle: ShapePath.RoundCap
                startX: cableShape.x1
                startY: cableShape.y1 + 2.2
                PathCubic {
                    control1X: cableShape.x1
                    control1Y: cableShape.y1 + cableShape.sag + 3.2
                    control2X: cableShape.x2
                    control2Y: cableShape.y2 + cableShape.sag + 3.2
                    x: cableShape.x2
                    y: cableShape.y2 + 2.2
                }
            }

            // Main silicone patch cable body
            ShapePath {
                fillColor: "transparent"
                strokeColor: cableShape.col
                strokeWidth: 3.8
                capStyle: ShapePath.RoundCap
                startX: cableShape.x1
                startY: cableShape.y1
                PathCubic {
                    control1X: cableShape.x1
                    control1Y: cableShape.y1 + cableShape.sag
                    control2X: cableShape.x2
                    control2Y: cableShape.y2 + cableShape.sag
                    x: cableShape.x2
                    y: cableShape.y2
                }
            }

            // Subtle specular jacket highlight
            ShapePath {
                fillColor: "transparent"
                strokeColor: Qt.rgba(1, 1, 1, 0.22)
                strokeWidth: 1.0
                capStyle: ShapePath.RoundCap
                startX: cableShape.x1
                startY: cableShape.y1 - 0.8
                PathCubic {
                    control1X: cableShape.x1
                    control1Y: cableShape.y1 + cableShape.sag - 0.9
                    control2X: cableShape.x2
                    control2Y: cableShape.y2 + cableShape.sag - 0.9
                    x: cableShape.x2
                    y: cableShape.y2 - 0.8
                }
            }

            // Output plug collar
            ShapePath {
                fillColor: cableShape.col
                strokeColor: Qt.rgba(0, 0, 0, 0.45)
                strokeWidth: 0.9
                PathAngleArc {
                    centerX: cableShape.x1
                    centerY: cableShape.y1
                    radiusX: 4.0
                    radiusY: 4.0
                    startAngle: 0
                    sweepAngle: 360
                }
            }

            // Input plug collar
            ShapePath {
                fillColor: cableShape.col
                strokeColor: Qt.rgba(0, 0, 0, 0.45)
                strokeWidth: 0.9
                PathAngleArc {
                    centerX: cableShape.x2
                    centerY: cableShape.y2
                    radiusX: 4.0
                    radiusY: 4.0
                    startAngle: 0
                    sweepAngle: 360
                }
            }
        }
    }

    // Active drag / click-to-patch dashed preview cable
    Shape {
        id: previewCable
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        antialiasing: true
        readonly property var startPt: overlay.pendingKey !== "" ? overlay.jackCenter(overlay.pendingKey, overlay.effectiveRevision) : null
        readonly property bool active: overlay.pendingKey !== "" && overlay.pointerActive && startPt !== null
        readonly property real x1: active ? startPt.x : 0
        readonly property real y1: active ? startPt.y : 0
        readonly property real x2: active ? overlay.pointerX : 0
        readonly property real y2: active ? overlay.pointerY : 0
        readonly property real sag: Math.min(96.0, Math.abs(x2 - x1) * 0.28 + 28.0)
        readonly property color col: overlay.detachedCableId !== "" ? overlay.cableColor(overlay.detachedColorIndex) : theme.accent
        visible: active

        ShapePath {
            fillColor: "transparent"
            strokeColor: previewCable.col
            strokeWidth: 3.2
            strokeStyle: ShapePath.DashLine
            dashPattern: [6, 4]
            capStyle: ShapePath.RoundCap
            startX: previewCable.x1
            startY: previewCable.y1
            PathCubic {
                control1X: previewCable.x1
                control1Y: previewCable.y1 + previewCable.sag
                control2X: previewCable.x2
                control2Y: previewCable.y2 + previewCable.sag
                x: previewCable.x2
                y: previewCable.y2
            }
        }

        ShapePath {
            fillColor: previewCable.col
            strokeColor: Qt.rgba(0, 0, 0, 0.4)
            strokeWidth: 0.9
            PathAngleArc {
                centerX: previewCable.x1
                centerY: previewCable.y1
                radiusX: 4.0
                radiusY: 4.0
                startAngle: 0
                sweepAngle: 360
            }
        }
    }
}
