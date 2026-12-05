import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Right-side Native C++ Audio Analysis & MCP Activity drawer matching eurorack-js #rack-analysis.
Rectangle {
    id: root

    property bool running: false
    property real progress: 0.0
    property var report: ({})
    property string reportJson: ""
    property string statusText: ""
    property var activityEntries: []
    property bool audioPlaying: false
    property int activeTab: 0 // 0 = Measurements, 1 = Activity
    property real captureDuration: 2.0

    signal closeRequested()
    signal measureRequested(real durationSeconds)
    signal cancelRequested()
    signal copyJsonRequested()

    color: theme.background

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 3
        color: theme.foreground
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 3
        spacing: 0

        // Header
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 38
            color: theme.background

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 8
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Audio Analysis").toUpperCase()
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.weight: Font.Black
                    color: theme.foreground
                }

                IndustrialButton {
                    text: qsTr("Close")
                    implicitHeight: 24
                    onClicked: root.closeRequested()
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 2
                color: theme.foreground
            }
        }

        // Tabs: Measurements | Activity
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 6

            IndustrialButton {
                Layout.fillWidth: true
                text: qsTr("Measurements")
                active: root.activeTab === 0
                implicitHeight: 26
                onClicked: root.activeTab = 0
            }

            IndustrialButton {
                Layout.fillWidth: true
                text: qsTr("Activity (%1)").arg(root.activityEntries.length)
                active: root.activeTab === 1
                implicitHeight: 26
                onClicked: root.activeTab = 1
            }
        }

        // Tab 0: Native C++ Audio Measurements
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 10
            Layout.topMargin: 2
            spacing: 8
            visible: root.activeTab === 0

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Label {
                    text: qsTr("Length (s)")
                    font.family: "monospace"
                    font.pixelSize: 10
                    color: theme.foreground
                }

                IndustrialButton {
                    text: "1s"
                    active: Math.abs(root.captureDuration - 1.0) < 0.01
                    implicitHeight: 24
                    onClicked: root.captureDuration = 1.0
                }
                IndustrialButton {
                    text: "2s"
                    active: Math.abs(root.captureDuration - 2.0) < 0.01
                    implicitHeight: 24
                    onClicked: root.captureDuration = 2.0
                }
                IndustrialButton {
                    text: "5s"
                    active: Math.abs(root.captureDuration - 5.0) < 0.01
                    implicitHeight: 24
                    onClicked: root.captureDuration = 5.0
                }

                Item { Layout.fillWidth: true }

                IndustrialButton {
                    objectName: "measureAudioButton"
                    text: root.running ? qsTr("Cancel") : qsTr("Measure")
                    primary: !root.running
                    implicitHeight: 26
                    onClicked: {
                        if (root.running)
                            root.cancelRequested()
                        else
                            root.measureRequested(root.captureDuration)
                    }
                }
            }

            // Capture progress bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 6
                visible: root.running
                color: theme.background
                border.width: 1
                border.color: theme.foreground

                Rectangle {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: parent.width * Math.max(0.0, Math.min(1.0, root.progress))
                    color: theme.accent
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.family: "monospace"
                font.pixelSize: 10
                color: theme.colors.muted || theme.foreground
                text: root.statusText !== ""
                    ? root.statusText
                    : qsTr("Measures native stereo output (levels, LUFS, DC, stereo width, FFT spectrum).")
            }

            // Scrollable structured mastering & musicality metrics grid
            Flickable {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                visible: root.report && root.report.frames > 0
                contentWidth: width
                contentHeight: metricsCol.implicitHeight
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: metricsCol
                    width: parent.width
                    spacing: 6

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 6
                        rowSpacing: 4

                        Repeater {
                            model: {
                                const r = root.report
                                if (!r || !(r.frames > 0))
                                    return []
                                const pct = function(v) { return Math.round((v || 0) * 100) + "%" }
                                const bpmStr = (r.estimatedBpm && r.estimatedBpm > 0)
                                    ? r.estimatedBpm.toFixed(1) + " BPM"
                                    : "—"
                                const keyStr = (r.estimatedKey && r.estimatedKey !== "")
                                    ? r.estimatedKey + " (" + Math.round((r.keyConfidence || 0) * 100) + "%)"
                                    : "—"
                                return [
                                    { k: "Sample Peak", v: r.peakDbfs + " dBFS" },
                                    { k: "True Peak 4×", v: r.truePeakDbtp + " dBTP" },
                                    { k: "Integrated", v: r.integratedLufs + " LUFS" },
                                    { k: "Momentary Max", v: r.momentaryLufsMax + " LUFS" },
                                    { k: "Short-Term Max", v: r.shortTermLufsMax + " LUFS" },
                                    { k: "LRA / Crest", v: r.loudnessRangeLu + " LU · " + r.crestFactorDb + " dB" },
                                    { k: "Correlation", v: r.correlation },
                                    { k: "Sub Phase <200", v: r.lowEndCorrelation },
                                    { k: "Mono Loss", v: r.monoSumLossDb + " dB" },
                                    { k: "Stereo / S:M", v: pct(r.stereoWidth) + " · " + r.sideToMidRatio },
                                    { k: "Flatness", v: r.spectralFlatness },
                                    { k: "Tonality", v: pct(r.tonalityScore) },
                                    { k: "Pulse / Tempo", v: pct(r.rhythmicPulse) + " · " + bpmStr },
                                    { k: "Onsets / s", v: r.onsetsPerSec + " /s" },
                                    { k: "Est. Key", v: keyStr },
                                    { k: "Tuning / Err", v: (r.tuningOffsetCents >= 0 ? "+" : "") + r.tuningOffsetCents + "c · ±" + r.intonationErrorCents + "c" },
                                    { k: "In-Tune / Scale", v: pct(r.inTuneRatio) + " · " + pct(r.scaleFitRatio) },
                                    { k: "Centroid", v: Math.round(r.spectralCentroidHz || 0) + " Hz" },
                                    { k: "Rolloff 85%", v: Math.round(r.spectralRolloff85Hz || 0) + " Hz" },
                                    { k: "Contrast", v: r.spectralContrastDb + " dB" },
                                    { k: "Clipped / Clicks", v: r.clippedSamples + " · " + r.clickCount },
                                    { k: "Silence", v: pct(r.silenceRatio) + " (" + r.longestSilenceSec + "s)" }
                                ]
                            }
                            delegate: Rectangle {
                                required property var modelData
                                Layout.fillWidth: true
                                implicitHeight: 34
                                color: theme.background
                                border.width: 1
                                border.color: theme.foreground

                                Column {
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    spacing: 1

                                    Label {
                                        text: modelData.k.toUpperCase()
                                        font.family: "monospace"
                                        font.pixelSize: 8
                                        color: theme.colors.muted || theme.foreground
                                    }
                                    Label {
                                        width: parent.width
                                        elide: Text.ElideRight
                                        text: String(modelData.v)
                                        font.family: "monospace"
                                        font.pixelSize: 10
                                        font.bold: true
                                        color: theme.foreground
                                    }
                                }
                            }
                        }
                    }

                    // 5-band mastering tonal balance readout
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 38
                        color: theme.background
                        border.width: 1
                        border.color: theme.foreground

                        Column {
                            anchors.fill: parent
                            anchors.margins: 4
                            spacing: 2

                            Label {
                                text: qsTr("5-Band Balance (Sub / Bass / LMid / HMid / Air)").toUpperCase()
                                font.family: "monospace"
                                font.pixelSize: 8
                                color: theme.colors.muted || theme.foreground
                            }
                            Label {
                                width: parent.width
                                elide: Text.ElideRight
                                font.family: "monospace"
                                font.pixelSize: 10
                                font.bold: true
                                color: theme.foreground
                                text: {
                                    const r = root.report
                                    if (!r || !(r.frames > 0))
                                        return ""
                                    const p = function(v) { return Math.round((v || 0) * 100) + "%" }
                                    return p(r.subBassRatio) + " · " + p(r.bassRatio) + " · "
                                        + p(r.lowMidRatio) + " · " + p(r.highMidRatio) + " · " + p(r.airRatio)
                                }
                            }
                        }
                    }
                }
            }

            Item {
                Layout.fillHeight: true
                visible: !(root.report && root.report.frames > 0)
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.reportJson !== ""

                Item { Layout.fillWidth: true }
                IndustrialButton {
                    text: qsTr("Copy JSON")
                    implicitHeight: 24
                    onClicked: root.copyJsonRequested()
                }
            }
        }

        // Tab 1: Live MCP / Agent Activity feed
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 10
            Layout.topMargin: 2
            spacing: 6
            visible: root.activeTab === 1

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: root.activityEntries.length === 0
                font.family: "monospace"
                font.pixelSize: 10
                color: theme.colors.muted || theme.foreground
                text: qsTr("MCP agent tool calls and performance sweeps will appear here.")
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: root.activityEntries

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    implicitHeight: actCol.implicitHeight + 10
                    color: theme.background
                    border.width: 1
                    border.color: theme.foreground

                    Column {
                        id: actCol
                        anchors.fill: parent
                        anchors.margins: 5
                        spacing: 2

                        Label {
                            text: modelData.timestamp + " · " + modelData.tool + " (" + modelData.durationMs + " ms)"
                            font.family: "monospace"
                            font.pixelSize: 9
                            font.bold: true
                            color: theme.accent
                        }
                        Label {
                            text: modelData.status
                            font.family: "monospace"
                            font.pixelSize: 9
                            color: theme.foreground
                        }
                    }
                }
            }
        }
    }
}
