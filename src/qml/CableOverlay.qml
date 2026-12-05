import QtQuick
import Eurorack 1.0

// Single-node batched GPU Eurorack patch cable overlay (zero Shape.CurveRenderer churn,
// resolution-independent at any rackScale/DPI, no texture-size limits on 16-row racks).
CableOverlayItem {
    id: overlay
    objectName: "cableOverlay"

    property bool dimmed: false

    cableOpacity: (overlay.dimmed || overlay.pendingKey !== "") ? 0.22 : 1.0
    Behavior on cableOpacity { NumberAnimation { duration: 90 } }

    // Vivid industrial cable palette harmonized with Omarchy's theme
    c0: theme.accent
    c1: theme.colors.cyan || "#0984e3"
    c2: theme.colors.green || "#00b894"
    c3: theme.colors.magenta || "#e84393"
    c4: theme.colors.yellow || "#fdcb6e"
    c5: theme.colors.blue || "#6c5ce7"
}
