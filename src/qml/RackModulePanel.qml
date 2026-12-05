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
    property int hpUnit: 20
    property int panelHeight: 380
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

    // True proportional Eurorack HP widths (1 HP = hpUnit, 3U height = panelHeight)
    readonly property int effectiveHp: moduleData.type === "spacer"
        ? Math.max(1, Math.round(paramValue("hp", moduleData.hp)))
        : Math.max(2, moduleData.hp)
    readonly property int panelWidth: effectiveHp * hpUnit
    readonly property int innerWidth: Math.max(24, panelWidth - 6)

    readonly property bool hasAnalyzerDisplay: moduleData.type === "scope"
        || moduleData.type === "spectrum"
        || moduleData.type === "spectrogram"
        || moduleData.type === "plot"

    // Adaptive density rules guaranteeing zero cropping or overflow across all 94 modules
    readonly property bool compactKnobs: (effectiveHp <= 4 && moduleData.knobs.length >= 4)
        || (effectiveHp === 3 && moduleData.knobs.length >= 3)
        || (effectiveHp <= 6 && moduleData.knobs.length >= 7)
        || moduleData.knobs.length >= 10
        || (moduleData.type === "slice-sampler")
    readonly property bool smallKnobs: compactKnobs || effectiveHp <= 3
        || (effectiveHp === 4 && moduleData.knobs.length >= 3)
        || moduleData.knobs.length >= 6
    readonly property int knobStepWidth: compactKnobs ? 25 : (smallKnobs ? 29 : 38)
    readonly property int knobColumns: {
        const n = moduleData.knobs.length
        if (n <= 1) return 1
        if (moduleData.type === "matrix") return 4
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / knobStepWidth))
        return Math.min(n, maxFit)
    }

    readonly property bool compactSockets: (effectiveHp <= 4 && (moduleData.inputs.length >= 3 || moduleData.outputs.length >= 3))
        || (effectiveHp <= 3 && (moduleData.inputs.length >= 2 || moduleData.outputs.length >= 2))
        || (moduleData.inputs.length + moduleData.outputs.length >= 10)
    readonly property int jackStepWidth: compactSockets ? 24 : 28
    readonly property int outputColumns: {
        const n = moduleData.outputs.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / jackStepWidth))
        return Math.min(n, maxFit)
    }
    readonly property int inputColumns: {
        const n = moduleData.inputs.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / jackStepWidth))
        return Math.min(n, maxFit)
    }

    readonly property int switchColumns: {
        const n = moduleData.switches.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 4) / 26))
        return Math.min(n, maxFit)
    }

    readonly property int buttonItemWidth: {
        const n = moduleData.buttons.length
        if (effectiveHp <= 2) return Math.min(30, innerWidth - 2)
        if (n >= 10 && effectiveHp >= 10) return 30
        if (effectiveHp <= 4) return Math.min(32, Math.floor((innerWidth - 2) / Math.min(n, 2)))
        return 34
    }
    readonly property int buttonColumns: {
        const n = moduleData.buttons.length
        if (n <= 1) return 1
        const maxFit = Math.max(1, Math.floor((innerWidth + 2) / (buttonItemWidth + 2)))
        return Math.min(n, maxFit)
    }

    width: panelWidth
    height: panelHeight
    radius: 0
    clip: true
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
            return Qt.darker(theme.background, 1.0 + s * 0.018)
        return Qt.lighter(theme.background, 1.05 + s * 0.036)
    }

    function headerSurfaceColor() {
        if (theme.light)
            return Qt.darker(panelSurfaceColor(), 1.05)
        return Qt.lighter(panelSurfaceColor(), 1.22)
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

    // Crisp hairline panel seams (flush side-by-side in a hardware Eurorack skiff)
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Qt.alpha(theme.foreground, 0.55)
        z: 10
    }
    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Qt.alpha(theme.foreground, 0.18)
        z: 10
    }

    // Top 20px printed aluminum faceplate header bar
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
            color: Qt.alpha(theme.foreground, 0.45)
        }

        // Subtle left & right Eurorack mounting screws on wider faceplates (>= 4HP)
        Rectangle {
            visible: panel.effectiveHp >= 4
            width: 5
            height: 5
            radius: 2.5
            anchors.left: parent.left
            anchors.leftMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            color: "transparent"
            border.width: 1
            border.color: Qt.alpha(theme.foreground, 0.35)
        }
        Rectangle {
            visible: panel.effectiveHp >= 4 && !closeBadge.visible
            width: 5
            height: 5
            radius: 2.5
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            color: "transparent"
            border.width: 1
            border.color: Qt.alpha(theme.foreground, 0.35)
        }

        Label {
            anchors.verticalCenter: parent.verticalCenter
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.horizontalCenterOffset: (panel.effectiveHp <= 2 && closeBadge.visible) ? -5 : 0
            width: Math.max(16, parent.width - (panel.effectiveHp >= 4 ? 24 : (closeBadge.visible ? 16 : 6)))
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: panel.moduleData.name.toUpperCase()
            font.family: "monospace"
            font.pixelSize: panel.effectiveHp <= 2 ? 8 : 9
            font.weight: Font.Black
            font.letterSpacing: panel.effectiveHp <= 2 ? 0.2 : 0.8
            color: theme.foreground
        }

        // Hover / selected close badge
        Rectangle {
            id: closeBadge
            width: panel.effectiveHp <= 2 ? 10 : 12
            height: panel.effectiveHp <= 2 ? 10 : 12
            radius: width * 0.5
            anchors.right: parent.right
            anchors.rightMargin: panel.effectiveHp <= 2 ? 2 : 3
            anchors.verticalCenter: parent.verticalCenter
            visible: !panel.isGhost && !panel.isPreview && (panel.selected || panelHoverArea.containsMouse || removeArea.containsMouse)
            color: theme.colors.red || "#c44"

            Label {
                anchors.centerIn: parent
                text: "×"
                font.pixelSize: panel.effectiveHp <= 2 ? 8 : 9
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

    // 2px accent selection ring / ghost outline over the whole panel (non-intercepting)
    Rectangle {
        anchors.fill: parent
        z: 20
        color: panel.isGhost ? Qt.alpha(theme.accent, 0.14) : "transparent"
        border.width: (panel.selected || panel.isGhost || panel.isPreview) ? 2 : 0
        border.color: theme.accent
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 24
        anchors.bottomMargin: 5
        anchors.leftMargin: 3
        anchors.rightMargin: 3
        spacing: 3

        // Centered LED indicator strip (for non-SEQ, non-DB modules)
        Grid {
            id: ledStrip
            Layout.alignment: Qt.AlignHCenter
            columns: {
                const n = panel.moduleData.leds.length
                if (n <= 1) return 1
                const maxFit = Math.max(1, Math.floor((panel.innerWidth + 4) / 10))
                return Math.min(n, maxFit)
            }
            columnSpacing: 4
            rowSpacing: 3
            horizontalItemAlignment: Grid.AlignHCenter
            visible: panel.moduleData.type !== "seq" && panel.moduleData.type !== "db" && panel.moduleData.leds.length > 0

            Repeater {
                model: (panel.moduleData.type === "seq" || panel.moduleData.type === "db") ? [] : panel.moduleData.leds
                delegate: Item {
                    required property string modelData
                    readonly property real level: panel.ledLevel(modelData)
                    readonly property bool lit: level > 0.08
                    width: 8
                    height: 8

                    // Subtle halo when lit
                    Rectangle {
                        anchors.centerIn: parent
                        width: 10
                        height: 10
                        radius: 5
                        visible: parent.lit
                        color: Qt.alpha(theme.accent, 0.32 * parent.level)
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 6
                        height: 6
                        radius: 3
                        antialiasing: true
                        color: parent.lit ? theme.accent : Qt.alpha(theme.background, 0.9)
                        border.width: 1
                        border.color: parent.lit ? theme.accent : Qt.alpha(theme.foreground, 0.75)
                    }
                }
            }
        }

        // Live Analyzer CRT display (SCOPE dual/XY, SPECTRUM bars, SPECTRO waterfall, PLOT)
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 68
            visible: panel.hasAnalyzerDisplay
            color: "#0b0f0e"
            border.width: 1
            border.color: Qt.alpha(theme.foreground, 0.65)
            radius: Math.min(2, theme.radius)

            Canvas {
                id: analyzerCanvas
                anchors.fill: parent
                anchors.margins: 2
                antialiasing: true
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

        // Interactive 4x16 clickable step grid for GATE SEQ (sized cleanly to fit true 16HP)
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
                        width: 11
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
                            width: 16
                            height: 16
                            radius: Math.min(2, theme.radius)
                            color: active ? theme.accent : (stepIdx % 4 === 0 ? Qt.alpha(theme.foreground, 0.14) : theme.background)
                            border.width: 1
                            border.color: Qt.alpha(theme.foreground, 0.7)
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
            antialiasing: true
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
                            border.color: Qt.alpha(theme.foreground, 0.7)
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
            border.width: 1.5
            border.color: Qt.alpha(theme.foreground, 0.8)
            radius: Math.min(2, theme.radius)

            readonly property real joyX: panel.paramValue("x", 0.0)
            readonly property real joyY: panel.paramValue("y", 0.0)

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: theme.foreground
                opacity: 0.22
            }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: theme.foreground
                opacity: 0.22
            }
            Rectangle {
                width: 12
                height: 12
                radius: 6
                antialiasing: true
                x: Math.round(((joyPad.joyX + 1.0) * 0.5) * (joyPad.width - 12))
                y: Math.round(((1.0 - (joyPad.joyY + 1.0) * 0.5)) * (joyPad.height - 12))
                color: theme.accent
                border.width: 1.5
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

        // Exact 2x4 SEQ step grid fitting cleanly inside true 4HP (80px)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            visible: panel.moduleData.type === "seq"

            GridLayout {
                Layout.alignment: Qt.AlignHCenter
                columns: 2
                columnSpacing: 6
                rowSpacing: 2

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
                            compact: true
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
                                antialiasing: true
                                anchors.verticalCenter: parent.verticalCenter
                                color: stepActive ? theme.accent : theme.background
                                border.width: 1
                                border.color: stepActive ? theme.accent : Qt.alpha(theme.foreground, 0.75)
                            }

                            Rectangle {
                                objectName: "button-" + panel.moduleData.id + "-" + gateKey
                                width: 11
                                height: 11
                                radius: Math.min(2, theme.radius)
                                color: gateOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: Qt.alpha(theme.foreground, 0.8)

                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -3
                                    preventStealing: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: panel.paramEdited(panel.moduleData.id, gateKey, gateOn ? 0.0 : 1.0, true)
                                }
                            }
                        }
                    }
                }
            }

            // Len, Rng, Dir compact trimmers (3 * 24 + 2 = 74px fits true 4HP)
            Row {
                Layout.alignment: Qt.AlignHCenter
                spacing: 1

                Repeater {
                    model: panel.moduleData.type === "seq" ? panel.moduleData.knobs.slice(8) : []
                    delegate: RackKnob {
                        required property var modelData
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        compact: true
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
            spacing: panel.compactKnobs ? 2 : 3
            visible: panel.moduleData.type !== "seq"

            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.knobColumns
                columnSpacing: panel.compactKnobs ? 1 : 2
                rowSpacing: panel.compactKnobs ? 1 : 2
                horizontalItemAlignment: Grid.AlignHCenter
                visible: panel.moduleData.knobs.length > 0

                Repeater {
                    model: panel.moduleData.type === "seq" ? [] : panel.moduleData.knobs
                    delegate: RackKnob {
                        required property var modelData
                        required property int index
                        objectName: "knob-" + panel.moduleData.id + "-" + modelData.param
                        label: modelData.label
                        compact: panel.compactKnobs
                        small: panel.smallKnobs || modelData.small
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

            // Hardware rocker switches (wrapped cleanly inside panel width)
            Grid {
                Layout.alignment: Qt.AlignHCenter
                columns: panel.switchColumns
                columnSpacing: 4
                rowSpacing: 2
                horizontalItemAlignment: Grid.AlignHCenter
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
                        implicitWidth: Math.min(panel.innerWidth, Math.max(22, swCol.implicitWidth))
                        implicitHeight: swCol.implicitHeight

                        Column {
                            id: swCol
                            anchors.centerIn: parent
                            spacing: 1

                            Rectangle {
                                width: 12
                                height: 20
                                radius: Math.min(2, theme.radius)
                                anchors.horizontalCenter: parent.horizontalCenter
                                color: swRoot.isOn ? theme.accent : theme.background
                                border.width: 1
                                border.color: Qt.alpha(theme.foreground, 0.85)

                                Rectangle {
                                    width: 8
                                    height: 7
                                    radius: 1
                                    x: 2
                                    y: swRoot.vals.length <= 1 ? 2 : Math.round(2 + (swRoot.valIndex / (swRoot.vals.length - 1)) * 9)
                                    color: swRoot.isOn ? theme.accentForeground : theme.foreground
                                }
                            }

                            Label {
                                width: Math.min(panel.innerWidth, 26)
                                anchors.horizontalCenter: parent.horizontalCenter
                                horizontalAlignment: Text.AlignHCenter
                                elide: Text.ElideRight
                                text: swRoot.modelData.label.toUpperCase()
                                font.family: "monospace"
                                font.pixelSize: 7
                                font.weight: Font.Black
                                color: theme.foreground
                            }
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -3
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
                columns: panel.buttonColumns
                columnSpacing: 2
                rowSpacing: 2
                horizontalItemAlignment: Grid.AlignHCenter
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
                        width: panel.buttonItemWidth
                        height: 15
                        radius: Math.min(2, theme.radius)
                        color: activeBtn ? theme.accent : theme.background
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.85)

                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 2
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                            text: btnRect.displayLabel.toUpperCase()
                            font.family: "monospace"
                            font.pixelSize: 7
                            font.weight: Font.Black
                            color: btnRect.activeBtn ? theme.accentForeground : theme.foreground
                        }

                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -2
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

        // Patchbay section (clean hairline rules + mathematically fitted OUT / IN socket grids)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            // OUT section
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                visible: panel.moduleData.outputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: Qt.alpha(theme.foreground, 0.35)
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "OUT"
                    font.family: "monospace"
                    font.pixelSize: 7
                    font.weight: Font.Black
                    color: Qt.alpha(theme.foreground, 0.78)
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    columns: panel.outputColumns
                    columnSpacing: panel.compactSockets ? 1 : 2
                    rowSpacing: 1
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
                            compact: panel.compactSockets
                            connected: panel.isConnected(modelData.port, true)
                            activeSource: panel.isActiveSource(modelData.port, true)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, true)
                            dropTarget: panel.isDropTarget(modelData.port, true)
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
                spacing: 1
                visible: panel.moduleData.inputs.length > 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: Qt.alpha(theme.foreground, 0.35)
                }

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "IN"
                    font.family: "monospace"
                    font.pixelSize: 7
                    font.weight: Font.Black
                    color: Qt.alpha(theme.foreground, 0.78)
                }

                Grid {
                    Layout.alignment: Qt.AlignHCenter
                    columns: panel.inputColumns
                    columnSpacing: panel.compactSockets ? 1 : 2
                    rowSpacing: 1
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
                            compact: panel.compactSockets
                            connected: panel.isConnected(modelData.port, false)
                            activeSource: panel.isActiveSource(modelData.port, false)
                            compatibleTarget: panel.isCompatibleTarget(modelData.port, false)
                            dropTarget: panel.isDropTarget(modelData.port, false)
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
