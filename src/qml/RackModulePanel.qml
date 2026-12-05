import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Rectangle {
    id: panel

    required property var moduleData
    property var liveParams: ({})
    property var moduleLeds: ({})
    property var moduleTrace: []
    property var connectedPorts: ({})
    property bool selected: false
    property string pendingKey: ""
    property string dropTargetKey: ""
    property bool pendingIsOutput: false
    property bool midiLearnActive: false
    property string midiLearnTarget: ""
    property var midiMappedParams: ({})
    property int hpUnit: 24
    property bool isGhost: false
    property bool isPreview: false

    objectName: isGhost ? "module-ghost" : (isPreview ? "module-preview" : ("module-" + moduleData.id))

    signal selectRequested(string moduleId, bool shiftHeld, bool ctrlHeld)
    signal removeRequested(string moduleId)
    signal moduleDragStarted(var modData, Item sourceItem, real grabX, real grabY, real curX, real curY)
    signal moduleDragMoved(Item sourceItem, real curX, real curY)
    signal moduleDragEnded(Item sourceItem, real curX, real curY)
    signal moduleDragCanceled()
    signal paramEdited(string moduleId, string paramId, real value, bool commit)
    signal paramDragFinished()
    signal midiLearnSelected(string moduleId, string paramId)
    signal clickedJack(string moduleId, string portId, bool isOutput)
    signal jackDragStarted(string moduleId, string portId, bool isOutput, bool shiftHeld, bool ctrlHeld, Item jackItem, real localX, real localY)
    signal jackDragMoved(Item jackItem, real localX, real localY)
    signal jackDragEnded(Item jackItem, real localX, real localY)
    signal disconnectRequested(string moduleId, string portId, bool isOutput)
    signal hoveredJack(string moduleId, string portId, string label, string signalType, bool isOutput, bool entered)
    signal jackRegistered(string key, Item jackItem)
    signal jackUnregistered(string key, Item jackItem)

    // Matches eurorack-js HP widths cleanly scaled so 2HP..16HP panels stay crisp & flush
    readonly property int panelWidth: moduleData.type === "spacer"
        ? Math.max(hpUnit, Math.round(paramValue("hp", moduleData.hp)) * hpUnit)
        : (moduleData.type === "seq"
            ? Math.max(108, moduleData.hp * hpUnit)
            : Math.max(52, moduleData.hp * hpUnit))
    readonly property bool hasAnalyzerDisplay: moduleData.type === "scope"
        || moduleData.type === "spectrum"
        || moduleData.type === "spectrogram"
        || moduleData.type === "plot"

    width: panelWidth
    height: 364
    radius: 0
    color: panelSurfaceColor()
    border.width: 0

    function toneStep() {
        const tok = moduleData.colorToken
        if (tok === "module-color-one") return 0
        if (tok === "module-color-two") return 1
        if (tok === "module-color-three") return 2
        if (tok === "module-color-four") return 3
        if (tok === "module-color-five") return 4
        if (tok === "module-color-six") return 5
        if (tok === "module-color-seven") return 5
        if (tok === "module-color-eight") return 6
        if (tok === "module-color-nine") return 3
        if (tok === "module-color-ten") return 4
        if (tok === "module-color-eleven") return 7
        if (tok === "module-color-twelve") return 6
        return 2
    }

    function panelSurfaceColor() {
        const s = toneStep()
        if (theme.light)
            return Qt.darker(theme.background, 1.0 + s * 0.022)
        return Qt.lighter(theme.background, 1.06 + s * 0.045)
    }

    function headerSurfaceColor() {
        if (theme.light)
            return Qt.lighter(panelSurfaceColor(), 1.04)
        return Qt.lighter(panelSurfaceColor(), 1.28)
    }

    function ledLevel(ledId) {
        if (!moduleLeds || moduleLeds[ledId] === undefined)
            return 0.0
        return Math.max(0.0, Math.min(1.0, moduleLeds[ledId]))
    }

    function paramValue(paramId, fallback) {
        if (liveParams && liveParams[paramId] !== undefined)
            return liveParams[paramId]
        if (moduleData.params && moduleData.params[paramId] !== undefined)
            return moduleData.params[paramId]
        return fallback
    }

    function isConnected(portId, isOutput) {
        const key = (isOutput ? "out:" : "in:") + moduleData.id + "." + portId
        return !!connectedPorts[key]
    }

    function isActiveSource(portId, isOutput) {
        const key = (isOutput ? "out:" : "in:") + moduleData.id + "." + portId
        return pendingKey === key
    }

    function isCompatibleTarget(portId, isOutput) {
        if (pendingKey === "")
            return false
        return isOutput !== pendingIsOutput
    }

    function isDropTarget(portId, isOutput) {
        if (dropTargetKey === "")
            return false
        return dropTargetKey === ((isOutput ? "out:" : "in:") + moduleData.id + "." + portId)
    }

    function isMidiLearning(paramId) {
        return midiLearnActive && midiLearnTarget === (moduleData.id + "." + paramId)
    }

    function isMidiMapped(paramId) {
        return !!(midiMappedParams && midiMappedParams[moduleData.id + "." + paramId])
    }

    MouseArea {
        id: panelHoverArea
        anchors.fill: parent
        enabled: !panel.isGhost && !panel.isPreview
        hoverEnabled: true
        preventStealing: true
        acceptedButtons: Qt.LeftButton
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        z: -1

        property real pressX: 0
        property real pressY: 0
        property bool leftPressed: false
        property bool didDrag: false
        property bool canDrag: false

        onPressed: function(mouse) {
            const sh = (mouse.modifiers & Qt.ShiftModifier) !== 0
            const ct = (mouse.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) !== 0
            panel.selectRequested(panel.moduleData.id, sh, ct)
            pressX = mouse.x
            pressY = mouse.y
            leftPressed = true
            didDrag = false
            canDrag = !sh && !ct
            mouse.accepted = true
        }

        onPositionChanged: function(mouse) {
            if (!pressed || !leftPressed || !canDrag)
                return
            if (!didDrag) {
                const dx = mouse.x - pressX
                const dy = mouse.y - pressY
                if (dx * dx + dy * dy >= 16) {
                    didDrag = true
                    panel.moduleDragStarted(panel.moduleData, panelHoverArea, pressX, pressY, mouse.x, mouse.y)
                }
            }
            if (didDrag)
                panel.moduleDragMoved(panelHoverArea, mouse.x, mouse.y)
        }

        onReleased: function(mouse) {
            if (!leftPressed)
                return
            leftPressed = false
            if (didDrag) {
                didDrag = false
                panel.moduleDragEnded(panelHoverArea, mouse.x, mouse.y)
            }
            mouse.accepted = true
        }

        onCanceled: {
            if (didDrag)
                panel.moduleDragCanceled()
            leftPressed = false
            didDrag = false
        }
    }

    // Left 1px solid ink seam (panels sit flush side-by-side in eurorack-js)
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: theme.foreground
    }

    // Right 1px subtle seam
    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: theme.foreground
        opacity: 0.25
    }

    // Top 18px printed header bar with bottom ink border
    Rectangle {
        id: headerStrip
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 20
        color: panel.headerSurfaceColor()

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: theme.foreground
        }

        Label {
            anchors.centerIn: parent
            text: panel.moduleData.name.toUpperCase()
            font.family: "monospace"
            font.pixelSize: 9
            font.weight: Font.Black
            font.letterSpacing: 1.0
            color: theme.foreground
        }

        // Hover / selected close badge (matches eurorack-js .remove-btn)
        Rectangle {
            width: 12
            height: 12
            radius: 6
            anchors.right: parent.right
            anchors.rightMargin: 2
            anchors.top: parent.top
            anchors.topMargin: 2
            visible: !panel.isGhost && !panel.isPreview && (panel.selected || panelHoverArea.containsMouse || removeArea.containsMouse)
            color: theme.colors.red || "#c44"

            Label {
                anchors.centerIn: parent
                text: "×"
                font.pixelSize: 9
                font.bold: true
                color: "white"
            }

            MouseArea {
                id: removeArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: panel.removeRequested(panel.moduleData.id)
            }
        }
    }

    // 3px accent selection ring / ghost outline over the whole panel (non-intercepting)
    Rectangle {
        anchors.fill: parent
        z: 20
        color: panel.isGhost ? Qt.alpha(theme.accent, 0.14) : "transparent"
        border.width: (panel.selected || panel.isGhost || panel.isPreview) ? 3 : 0
        border.color: theme.accent
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 24
        anchors.bottomMargin: 6
        anchors.leftMargin: 4
        anchors.rightMargin: 4
        spacing: 4

        // LED strip (for non-SEQ, non-DB modules)
        Flow {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignHCenter
            spacing: 4
            visible: panel.moduleData.type !== "seq" && panel.moduleData.type !== "db" && panel.moduleData.leds.length > 0

            Repeater {
                model: (panel.moduleData.type === "seq" || panel.moduleData.type === "db") ? [] : panel.moduleData.leds
                delegate: Rectangle {
                    required property string modelData
                    readonly property real level: panel.ledLevel(modelData)
                    width: 6
                    height: 6
                    radius: 3
                    color: level > 0.08 ? theme.accent : theme.background
                    border.width: 1
                    border.color: theme.foreground
                }
            }
        }

        // Live Analyzer CRT display (SCOPE dual/XY, SPECTRUM bars, SPECTRO waterfall, PLOT)
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 68
            visible: panel.hasAnalyzerDisplay
            color: "#0e1211"
            border.width: 1
            border.color: theme.foreground

            Canvas {
                id: analyzerCanvas
                anchors.fill: parent
                anchors.margins: 2
                property var traceRef: panel.moduleTrace
                property var spectroHistory: []
                onTraceRefChanged: {
                    if (panel.moduleData.type === "spectrogram" && traceRef && traceRef.length > 0) {
                        const next = spectroHistory.slice(-27)
                        next.push(traceRef.slice())
                        spectroHistory = next
                    }
                    requestPaint()
                }
                onPaint: {
                    const ctx = getContext("2d")
                    const w = width
                    const h = height
                    ctx.clearRect(0, 0, w, h)
                    ctx.strokeStyle = Qt.alpha(theme.foreground, 0.16)
                    ctx.lineWidth = 1
                    ctx.beginPath()
                    ctx.moveTo(0, h * 0.5); ctx.lineTo(w, h * 0.5)
                    ctx.moveTo(w * 0.5, 0); ctx.lineTo(w * 0.5, h)
                    ctx.stroke()

                    const tr = panel.moduleTrace
                    if (!tr || tr.length < 2)
                        return

                    if (panel.moduleData.type === "spectrogram") {
                        const cols = spectroHistory.length
                        if (cols === 0) return
                        const colW = Math.max(2, w / 28)
                        for (let c = 0; c < cols; ++c) {
                            const bins = spectroHistory[c]
                            const binH = h / Math.max(1, bins.length)
                            for (let b = 0; b < bins.length; ++b) {
                                const mag = Math.max(0.0, Math.min(1.0, bins[b]))
                                if (mag < 0.04) continue
                                ctx.fillStyle = Qt.alpha(theme.accent, 0.15 + mag * 0.85)
                                ctx.fillRect(c * colW, h - (b + 1) * binH, colW, Math.ceil(binH))
                            }
                        }
                    } else if (panel.moduleData.type === "spectrum") {
                        const barW = Math.max(2, w / tr.length - 1)
                        ctx.fillStyle = theme.accent
                        for (let i = 0; i < tr.length; ++i) {
                            const mag = Math.max(0.0, Math.min(1.0, tr[i]))
                            const bh = mag * (h - 2)
                            ctx.fillRect(i * (w / tr.length), h - bh, barW, bh)
                        }
                    } else if (panel.moduleData.type === "scope" && tr.length >= 64) {
                        const half = 32
                        const scopeMode = Math.round(panel.paramValue("mode", 0))
                        if (scopeMode === 1) {
                            ctx.strokeStyle = theme.accent
                            ctx.lineWidth = 1.5
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (0.5 + Math.max(-1.0, Math.min(1.0, tr[i])) * 0.45) * w
                                const py = (0.5 - Math.max(-1.0, Math.min(1.0, tr[half + i])) * 0.45) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                        } else {
                            const split = (scopeMode === 2)
                            ctx.strokeStyle = theme.accent
                            ctx.lineWidth = 1.5
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (i / (half - 1)) * w
                                const v1 = Math.max(-1.0, Math.min(1.0, tr[i]))
                                const py = split ? (0.25 - v1 * 0.22) * h : (0.5 - v1 * 0.44) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                            ctx.strokeStyle = theme.colors.yellow || "#e9c46a"
                            ctx.lineWidth = 1.2
                            ctx.beginPath()
                            for (let i = 0; i < half; ++i) {
                                const px = (i / (half - 1)) * w
                                const v2 = Math.max(-1.0, Math.min(1.0, tr[half + i]))
                                const py = split ? (0.75 - v2 * 0.22) * h : (0.5 - v2 * 0.44) * h
                                if (i === 0) ctx.moveTo(px, py)
                                else ctx.lineTo(px, py)
                            }
                            ctx.stroke()
                        }
                    } else {
                        ctx.strokeStyle = theme.accent
                        ctx.lineWidth = 1.6
                        ctx.beginPath()
                        for (let i = 0; i < tr.length; ++i) {
                            const px = (i / (tr.length - 1)) * w
                            const py = (0.5 - Math.max(-1.0, Math.min(1.0, tr[i])) * 0.45) * h
                            if (i === 0) ctx.moveTo(px, py)
                            else ctx.lineTo(px, py)
                        }
                        ctx.stroke()
                    }
                }
            }
        }

        // Interactive 4x16 clickable step grid for GATE SEQ
        Column {
            id: gateSeqGrid
            Layout.alignment: Qt.AlignHCenter
            spacing: 3
            visible: panel.moduleData.type === "gate-seq"
            property var cellState: [
                [1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0],
                [0,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0],
                [1,0,1,0, 1,0,1,0, 1,0,1,0, 1,0,1,0],
                [0,0,0,1, 0,0,0,0, 0,0,1,0, 0,0,1,0]
            ]

            Repeater {
                model: panel.moduleData.type === "gate-seq" ? 4 : 0
                delegate: Row {
                    required property int index
                    readonly property int trackIdx: index
                    spacing: 2
                    Label {
                        width: 12
                        anchors.verticalCenter: parent.verticalCenter
                        text: ["A", "B", "C", "D"][trackIdx]
                        font.family: "monospace"
                        font.pixelSize: 8
                        font.weight: Font.Black
                        color: theme.foreground
                    }
                    Repeater {
                        model: 16
                        delegate: Rectangle {
                            required property int index
                            readonly property int stepIdx: index
                            readonly property bool active: !!(gateSeqGrid.cellState[trackIdx] && gateSeqGrid.cellState[trackIdx][stepIdx])
                            width: 18
                            height: 18
                            color: active ? theme.accent : (stepIdx % 4 === 0 ? Qt.alpha(theme.foreground, 0.14) : theme.background)
                            border.width: 1
                            border.color: theme.foreground
                            MouseArea {
                                anchors.fill: parent
                                preventStealing: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    const next = gateSeqGrid.cellState.map(r => r.slice())
                                    const nv = next[trackIdx][stepIdx] ? 0 : 1
                                    next[trackIdx][stepIdx] = nv
                                    gateSeqGrid.cellState = next
                                    backend.editGateVelocity(panel.moduleData.id, trackIdx, stepIdx, nv ? 10.0 : 0.0)
                                }
                            }
                        }
                    }
                }
            }
        }

        // Contour / Grid / Flat decorative panel art for Spacer module
        Canvas {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: panel.moduleData.type === "spacer"
            property int styleMode: Math.round(panel.paramValue("style", 0))
            onStyleModeChanged: requestPaint()
            onWidthChanged: requestPaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                ctx.strokeStyle = Qt.alpha(theme.foreground, 0.22)
                ctx.lineWidth = 1
                if (styleMode === 1) {
                    for (let x = 8; x < width; x += 12) {
                        ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, height); ctx.stroke()
                    }
                    for (let y = 8; y < height; y += 12) {
                        ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(width, y); ctx.stroke()
                    }
                } else if (styleMode === 0) {
                    for (let r = 10; r < Math.max(width, height); r += 14) {
                        ctx.beginPath()
                        ctx.arc(width * 0.5, height * 0.5, r, 0, Math.PI * 2)
                        ctx.stroke()
                    }
                }
            }
        }

        // Live 12-segment vertical stereo VU/Peak meter for DB module
        Row {
            Layout.alignment: Qt.AlignHCenter
            spacing: 8
            visible: panel.moduleData.type === "db"

            Repeater {
                model: panel.moduleData.type === "db" ? ["L", "R"] : []
                delegate: Column {
                    required property string modelData
                    readonly property string chanPrefix: modelData
                    spacing: 2

                    Repeater {
                        model: 12
                        delegate: Rectangle {
                            required property int index
                            readonly property int segIdx: 11 - index
                            readonly property bool lit: panel.ledLevel(chanPrefix + String(segIdx)) > 0.5
                            width: 14
                            height: 6
                            color: !lit
                                ? theme.background
                                : (segIdx >= 10 ? (theme.colors.red || "#e55")
                                    : (segIdx >= 8 ? (theme.colors.yellow || "#e9c46a") : theme.accent))
                            border.width: 1
                            border.color: theme.foreground
                        }
                    }
                }
            }
        }

        // Interactive 2D X/Y drag pad for JOY module
        Rectangle {
            id: joyPad
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 64
            Layout.preferredHeight: 64
            visible: panel.moduleData.type === "joystick"
            color: theme.background
            border.width: 2
            border.color: theme.foreground

            readonly property real joyX: panel.paramValue("x", 0.0)
            readonly property real joyY: panel.paramValue("y", 0.0)

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: theme.foreground
                opacity: 0.25
            }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: theme.foreground
                opacity: 0.25
            }
            Rectangle {
                width: 12
                height: 12
                radius: 6
                x: Math.round(((joyPad.joyX + 1.0) * 0.5) * (joyPad.width - 12))
                y: Math.round(((1.0 - (joyPad.joyY + 1.0) * 0.5)) * (joyPad.height - 12))
                color: theme.accent
                border.width: 2
                border.color: theme.foreground
            }
            MouseArea {
                anchors.fill: parent
                preventStealing: true
                cursorShape: Qt.CrossCursor
                function updateFromMouse(mx, my, commit) {
                    const nx = Math.max(-1.0, Math.min(1.0, (mx / width) * 2.0 - 1.0))
                    const ny = Math.max(-1.0, Math.min(1.0, 1.0 - (my / height) * 2.0))
                    panel.paramEdited(panel.moduleData.id, "x", nx, commit)
                    panel.paramEdited(panel.moduleData.id, "y", ny, commit)
                }
                onPressed: function(mouse) { updateFromMouse(mouse.x, mouse.y, false) }
                onPositionChanged: function(mouse) { if (pressed) updateFromMouse(mouse.x, mouse.y, false) }
                onReleased: function(mouse) { updateFromMouse(mouse.x, mouse.y, true); panel.paramDragFinished() }
            }
        }

        // Exact 2x4 SEQ step grid matching eurorack-js (LED + knob + square gate toggle)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            visible: panel.moduleData.type === "seq"

            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                columns: 2
                columnSpacing: 8
                rowSpacing: 3

                Repeater {
                    model: panel.moduleData.type === "seq" ? 8 : 0
                    delegate: Column {
                        required property int index
                        readonly property int stepNum: index + 1
                        readonly property string stepKey: "step" + stepNum
                        readonly property string gateKey: "gate" + stepNum
                        readonly property bool gateOn: panel.paramValue(gateKey, 1.0) >= 0.5
                        readonly property bool stepActive: panel.ledLevel(stepKey) > 0.5
                        spacing: 1

                        RackKnob {
                            objectName: "knob-" + panel.moduleData.id + "-" + stepKey
                            anchors.horizontalCenter: parent.horizontalCenter
                            label: stepNum.toString()
                            small: true
                            minValue: 0.0
                            maxValue: 1.0
                            defaultValue: 0.0
                            value: panel.paramValue(stepKey, 0.0)
                            midiLearnMode: panel.midiLearnActive
                            midiLearning: panel.isMidiLearning(stepKey)
                            midiMapped: panel.isMidiMapped(stepKey)
                            onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, stepKey, v, c) }
                            onDragFinished: panel.paramDragFinished()
                            onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, stepKey)
                        }

                        Row {
                            anchors.horizontalCenter: parent.horizontalCenter
                            spacing: 4

                            Rectangle {
                                width: 6
                                height: 6
                                radius: 3
                                anchors.verticalCenter: parent.verticalCenter
                                color: stepActive ? theme.accent : theme.background
                                border.width: 1
                                border.color: theme.foreground
                            }

                            Rectangle {
                                objectName: "button-" + panel.moduleData.id + "-" + gateKey
                                width: 12
                                height: 12
                                color: gateOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: theme.foreground

                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -4
                                    preventStealing: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.paramEdited(panel.moduleData.id, gateKey, gateOn ? 0.0 : 1.0, true)
                                }
                            }
                        }
                    }
                }
            }

            // Len, Rng, Dir small trimmers
            Row {
                Layout.alignment: Qt.AlignHCenter
                spacing: 4

                Repeater {
                    model: panel.moduleData.type === "seq" ? panel.moduleData.knobs.slice(8) : []
                    delegate: RackKnob {
                        required property var modelData
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        small: true
                        minValue: modelData.min
                        maxValue: modelData.max
                        defaultValue: modelData.defaultValue
                        stepSize: modelData.step
                        positions: modelData.positions
                        value: panel.paramValue(modelData.param, modelData.defaultValue)
                        midiLearnMode: panel.midiLearnActive
                        midiLearning: panel.isMidiLearning(modelData.param)
                        midiMapped: panel.isMidiMapped(modelData.param)
                        onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, modelData.param, v, c) }
                        onDragFinished: panel.paramDragFinished()
                        onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, modelData.param)
                    }
                }
            }
        }

        // Standard declarative controls for built-in and plugin modules
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: Infinity
            spacing: panel.moduleData.staggeredSockets ? 2 : 4
            visible: panel.moduleData.type !== "seq"

            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: {
                    const n = panel.moduleData.knobs.length
                    if (n <= 1) return 1
                    const maxFit = Math.max(1, Math.floor((panel.panelWidth - 8) / 36))
                    if (panel.moduleData.hp >= 6)
                        return Math.min(n, Math.max(2, maxFit))
                    return n >= 3 && panel.moduleData.hp >= 4 ? 2 : 1
                }
                columnSpacing: 3
                rowSpacing: panel.moduleData.staggeredSockets ? 2 : 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.moduleData.knobs.length > 0

                Repeater {
                    model: panel.moduleData.type === "seq" ? [] : panel.moduleData.knobs
                    delegate: RackKnob {
                        required property var modelData
                        required property int index
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        small: modelData.small || panel.moduleData.hp <= 2
                        minValue: modelData.min
                        maxValue: modelData.max
                        defaultValue: modelData.defaultValue
                        stepSize: modelData.step
                        positions: modelData.positions
                        value: panel.paramValue(modelData.param, modelData.defaultValue)
                        midiLearnMode: panel.midiLearnActive
                        midiLearning: panel.isMidiLearning(modelData.param)
                        midiMapped: panel.isMidiMapped(modelData.param)
                        transform: Translate {
                            y: (panel.moduleData.staggeredKnobs && (index % 2 === 1)) ? 14 : 0
                        }
                        onValueEdited: function(v, c) { panel.paramEdited(panel.moduleData.id, modelData.param, v, c) }
                        onDragFinished: panel.paramDragFinished()
                        onLearnSelected: panel.midiLearnSelected(panel.moduleData.id, modelData.param)
                    }
                }
            }

            // Hardware rocker switches matching eurorack-js (.switch)
            Row {
                Layout.alignment: Qt.AlignHCenter
                spacing: 6
                visible: panel.moduleData.switches.length > 0

                Repeater {
                    model: panel.moduleData.type === "seq" ? [] : panel.moduleData.switches
                    delegate: Item {
                        id: swRoot
                        required property var modelData
                        readonly property real curVal: panel.paramValue(modelData.param, modelData.defaultValue)
                        readonly property var vals: (modelData.values && modelData.values.length > 0) ? modelData.values : [0.0, 1.0]
                        readonly property int valIndex: {
                            let best = 0
                            let bestDiff = 1e9
                            for (let i = 0; i < vals.length; ++i) {
                                const d = Math.abs(vals[i] - curVal)
                                if (d < bestDiff) { bestDiff = d; best = i }
                            }
                            return best
                        }
                        readonly property bool isOn: valIndex > 0

                        objectName: "switch-" + panel.moduleData.id + "-" + modelData.param
                        implicitWidth: Math.max(24, swCol.implicitWidth)
                        implicitHeight: swCol.implicitHeight

                        Column {
                            id: swCol
                            anchors.centerIn: parent
                            spacing: 2

                            Rectangle {
                                width: 14
                                height: 22
                                anchors.horizontalCenter: parent.horizontalCenter
                                color: swRoot.isOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: theme.foreground

                                Rectangle {
                                    width: 10
                                    height: 8
                                    x: 2
                                    y: swRoot.vals.length <= 1 ? 2 : Math.round(2 + (swRoot.valIndex / (swRoot.vals.length - 1)) * 10)
                                    color: swRoot.isOn ? theme.accentForeground : theme.foreground
                                }
                            }

                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: swRoot.modelData.label.toUpperCase()
                                font.family: "monospace"
                                font.pixelSize: 7
                                font.weight: Font.Black
                                color: theme.foreground
                            }
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                const nextIdx = (swRoot.valIndex + 1) % swRoot.vals.length
                                panel.paramEdited(panel.moduleData.id, swRoot.modelData.param, swRoot.vals[nextIdx], true)
                            }
                        }
                    }
                }
            }

            // Generic toggle and momentary action buttons
            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.moduleData.buttons.length >= 5 && panel.moduleData.hp >= 10
                    ? 5
                    : (panel.moduleData.buttons.length >= 4 && panel.moduleData.hp >= 6
                        ? 4
                        : Math.min(2, Math.max(1, panel.moduleData.buttons.length)))
                columnSpacing: 3
                rowSpacing: 2
                visible: panel.moduleData.type !== "seq" && panel.moduleData.buttons.length > 0

                Repeater {
                    model: panel.moduleData.type === "seq" ? [] : panel.moduleData.buttons
                    delegate: Rectangle {
                        id: btnRect
                        required property var modelData
                        readonly property real curVal: panel.paramValue(modelData.param, modelData.defaultValue)
                        readonly property var vals: (modelData.values && modelData.values.length > 0) ? modelData.values : [0.0, 1.0]
                        readonly property int valIdx: {
                            let best = 0
                            let bestDiff = 1e9
                            for (let i = 0; i < vals.length; ++i) {
                                const d = Math.abs(vals[i] - curVal)
                                if (d < bestDiff) { bestDiff = d; best = i }
                            }
                            return best
                        }
                        readonly property bool activeBtn: vals.length > 2 ? true : (valIdx > 0)
                        readonly property bool isMomentary: !!modelData.momentary
                        readonly property string displayLabel: (modelData.positions && modelData.positions.length > valIdx)
                            ? modelData.positions[valIdx]
                            : modelData.label
                        objectName: "button-" + panel.moduleData.id + "-" + modelData.param
                        width: modelData.small ? 36 : 30
                        height: 16
                        color: activeBtn ? theme.accent : theme.background
                        border.width: 1
                        border.color: theme.foreground

                        Label {
                            anchors.centerIn: parent
                            text: btnRect.displayLabel.toUpperCase()
                            font.family: "monospace"
                            font.pixelSize: 7
                            font.weight: Font.Black
                            color: btnRect.activeBtn ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -3
                            preventStealing: true
                            cursorShape: Qt.PointingHandCursor
                            onPressed: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 1.0, false)
                            }
                            onReleased: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 0.0, true)
                            }
                            onCanceled: {
                                if (btnRect.isMomentary)
                                    panel.paramEdited(panel.moduleData.id, modelData.param, 0.0, false)
                            }
                            onClicked: {
                                if (!btnRect.isMomentary) {
                                    const nextIdx = (btnRect.valIdx + 1) % btnRect.vals.length
                                    panel.paramEdited(panel.moduleData.id, modelData.param, btnRect.vals[nextIdx], true)
                                }
                            }
                        }
                    }
                }
            }
        }

        Item { Layout.fillHeight: true }

        // Patchbay section matching eurorack-js (1px ink rule + OUT / IN groups)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            // OUT section
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                visible: panel.moduleData.outputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: theme.foreground
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "OUT"
                    font.family: "monospace"
                    font.pixelSize: 7
                    font.weight: Font.Black
                    color: theme.foreground
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: panel.moduleData.staggeredSockets && panel.moduleData.outputs.length >= 2 ? 8 : 0
                    columns: panel.moduleData.staggeredSockets
                        ? 2
                        : (panel.moduleData.hp >= 6
                            ? Math.min(panel.moduleData.outputs.length, Math.max(2, Math.floor((panel.panelWidth - 8) / 28)))
                            : (panel.moduleData.hp >= 4 && panel.moduleData.outputs.length >= 3 && panel.moduleData.outputs.length !== 8
                                ? 3
                                : (panel.moduleData.outputs.length >= 2 ? 2 : 1)))
                    columnSpacing: 2
                    rowSpacing: panel.moduleData.staggeredSockets ? 2 : 1
                    horizontalItemAlignment: Grid.AlignHCenter

                    Repeater {
                        model: panel.moduleData.outputs
                        delegate: RackJack {
                            required property var modelData
                            required property int index
                            moduleId: panel.moduleData.id
                            portId: modelData.port
                            label: modelData.label
                            signalType: modelData.signal
                            isOutput: true
                            connected: panel.isConnected(modelData.port, true)
                            activeSource: panel.isActiveSource(modelData.port, true)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, true)
                            dropTarget: panel.isDropTarget(modelData.port, true)
                            transform: Translate {
                                y: (panel.moduleData.staggeredSockets && (index % 2 === 1)) ? 10 : 0
                            }
                            onClickedJack: function(m, p, o) { panel.clickedJack(m, p, o) }
                            onDragStarted: function(m, p, o, sh, ct, item, lx, ly) { panel.jackDragStarted(m, p, o, sh, ct, item, lx, ly) }
                            onDragMoved: function(item, lx, ly) { panel.jackDragMoved(item, lx, ly) }
                            onDragEnded: function(item, lx, ly) { panel.jackDragEnded(item, lx, ly) }
                            onDisconnectRequested: function(m, p, o) { panel.disconnectRequested(m, p, o) }
                            onHoveredJack: function(m, p, l, s, o, e) { panel.hoveredJack(m, p, l, s, o, e) }
                            onJackPositionChanged: function(k, item) { panel.jackRegistered(k, item) }
                            onJackUnregistered: function(k, item) { panel.jackUnregistered(k, item) }
                        }
                    }
                }
            }

            // IN section
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                visible: panel.moduleData.inputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: theme.foreground
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "IN"
                    font.family: "monospace"
                    font.pixelSize: 7
                    font.weight: Font.Black
                    color: theme.foreground
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: panel.moduleData.staggeredSockets && panel.moduleData.inputs.length >= 2 ? 8 : 0
                    columns: panel.moduleData.staggeredSockets
                        ? 2
                        : (panel.moduleData.hp >= 6
                            ? Math.min(panel.moduleData.inputs.length, Math.max(2, Math.floor((panel.panelWidth - 8) / 28)))
                            : (panel.moduleData.hp >= 4 && panel.moduleData.inputs.length === 3
                                ? 3
                                : (panel.moduleData.inputs.length >= 2 ? 2 : 1)))
                    columnSpacing: 2
                    rowSpacing: panel.moduleData.staggeredSockets ? 2 : 1
                    horizontalItemAlignment: Grid.AlignHCenter

                    Repeater {
                        model: panel.moduleData.inputs
                        delegate: RackJack {
                            required property var modelData
                            required property int index
                            moduleId: panel.moduleData.id
                            portId: modelData.port
                            label: modelData.label
                            signalType: modelData.signal
                            isOutput: false
                            connected: panel.isConnected(modelData.port, false)
                            activeSource: panel.isActiveSource(modelData.port, false)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, false)
                            dropTarget: panel.isDropTarget(modelData.port, false)
                            transform: Translate {
                                y: (panel.moduleData.staggeredSockets && (index % 2 === 1)) ? 10 : 0
                            }
                            onClickedJack: function(m, p, o) { panel.clickedJack(m, p, o) }
                            onDragStarted: function(m, p, o, sh, ct, item, lx, ly) { panel.jackDragStarted(m, p, o, sh, ct, item, lx, ly) }
                            onDragMoved: function(item, lx, ly) { panel.jackDragMoved(item, lx, ly) }
                            onDragEnded: function(item, lx, ly) { panel.jackDragEnded(item, lx, ly) }
                            onDisconnectRequested: function(m, p, o) { panel.disconnectRequested(m, p, o) }
                            onHoveredJack: function(m, p, l, s, o, e) { panel.hoveredJack(m, p, l, s, o, e) }
                            onJackPositionChanged: function(k, item) { panel.jackRegistered(k, item) }
                            onJackUnregistered: function(k, item) { panel.jackUnregistered(k, item) }
                        }
                    }
                }
            }
        }
    }
}
