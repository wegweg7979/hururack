import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: win
    width: 1080
    height: 700
    minimumWidth: 480
    minimumHeight: 180
    visible: true
    title: "hururack — " + rack.slotCount + " slot" + (rack.slotCount === 1 ? "" : "s")
    color: theme.background

    property bool helpVisible: false
    // Tiling density tiers (like omarchy-rack): full studio window, compact
    // narrow tile, micro strip, and a slim transport bar for short tiles.
    readonly property string tier: {
        if (width >= 900 && height >= 480) return "full"
        if (width >= 540 && height < 240) return "bar"
        if (width < 600) return "micro"
        return "compact"
    }
    // Footer text budget. A Text's implicit width is part of its RowLayout's
    // minimum width, so the two status texts are capped (proportional to the
    // window, with a floor that keeps them readable in a micro tile) or the
    // footer can never follow the window — it clipped from 900 px downwards,
    // cutting the buffer picker off at the default minimum size.
    readonly property int statusTextWidth:
        Math.min(320, Math.max(100, Math.round(width * 0.20)))
    readonly property int messageTextWidth:
        Math.min(560, Math.max(110, Math.round(width * 0.25)))
    // True bypass keeps its button below the full tier only while it is engaged
    // (that button is the only way back out), and then the status line says so
    // instead of the message — there is no room for both in a narrow tile.
    readonly property bool bypassNeedsRoom: rack.bypassed && tier !== "full"

    function fmtVal(c) {
        if (c.isInt) return Math.round(c.value).toString()
        const span = c.hi - c.lo
        return span >= 100 ? c.value.toFixed(0) : c.value.toFixed(2)
    }

    // Master transport & editing keyboard shortcuts (same keys as omarchy-rack).
    Shortcut { sequence: "Space"; context: Qt.ApplicationShortcut; onActivated: rack.toggleTransport() }
    Shortcut { sequence: "["; context: Qt.ApplicationShortcut; onActivated: rack.nudgeTempo(-1) }
    Shortcut { sequence: "]"; context: Qt.ApplicationShortcut; onActivated: rack.nudgeTempo(1) }
    Shortcut { sequence: "{"; context: Qt.ApplicationShortcut; onActivated: rack.nudgeTempo(-5) }
    Shortcut { sequence: "}"; context: Qt.ApplicationShortcut; onActivated: rack.nudgeTempo(5) }
    Shortcut { sequences: [StandardKey.Undo]; context: Qt.ApplicationShortcut; onActivated: rack.undo() }
    Shortcut { sequences: [StandardKey.Redo]; context: Qt.ApplicationShortcut; onActivated: rack.redo() }
    Shortcut { sequence: "Ctrl+Y"; context: Qt.ApplicationShortcut; onActivated: rack.redo() }
    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Escape"; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = false }

    // Clock profile presets (0 = auto). The ComboBoxes bind currentIndex to
    // the model's values through a Binding object (the widget would otherwise
    // kill a plain binding on its first activation, as with the device
    // pickers below); activation maps back through these lists.
    readonly property var clockRaws: [0, 44100, 48000, 88200, 96000, 192000]
    readonly property var clockRateLabels: ["auto", "44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz", "192000 Hz"]
    readonly property var bufferRaws: [0, 128, 256, 512, 1024, 2048]
    readonly property var bufferLabels: ["auto", "128 frames", "256 frames", "512 frames", "1024 frames", "2048 frames"]

    // Dropdown option row: the style's default delegate paints dark text on
    // our dark popup background. Explicit theme colors keep options readable
    // (light text on dark, accent highlight with dark text) in every picker.
    component PickerDelegate: ItemDelegate {
        id: pickerRow
        property var control: null
        width: ListView.view ? ListView.view.width : implicitWidth
        height: 26
        text: pickerRow.control ? pickerRow.control.textAt(index) : ""
        highlighted: pickerRow.control ? pickerRow.control.highlightedIndex === index : false
        objectName: pickerRow.control ? pickerRow.control.objectName + "Option" + index : ""
        font.family: theme.fontFamily
        font.pixelSize: 12
        contentItem: Text {
            leftPadding: 8
            rightPadding: 8
            text: pickerRow.text
            font: pickerRow.font
            color: pickerRow.highlighted ? theme.darkBackground : theme.brightForeground
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 2
            color: pickerRow.highlighted ? theme.accent
                   : pickerRow.hovered ? theme.lighterBackground : "transparent"
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // ---------------- header ----------------
        Rectangle {
            objectName: "header"
            Layout.fillWidth: true
            Layout.preferredHeight: 52
            color: theme.darkerBackground
            border.color: theme.lighterBackground
            border.width: 1
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 12
                spacing: 10
                Text {
                    text: "hururack"
                    font.family: theme.pixelFontFamily
                    font.pixelSize: 20
                    color: theme.accent
                }
                Text {
                    visible: win.tier === "full"
                    text: "input → slots → output"
                    font.family: theme.fontFamily
                    font.pixelSize: 11
                    color: theme.muted
                }
                // Master transport shared with generator slots (autodrums,
                // hurukey arp): play/stop + tempo/swing. No restart.
                Rectangle {
                    objectName: "playButton"
                    Layout.preferredWidth: 78; Layout.preferredHeight: 28; radius: 3
                    color: rack.playing ? theme.green : theme.accent
                    Text {
                        anchors.centerIn: parent
                        text: rack.playing ? "■ stop" : "▶ play"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        font.weight: Font.Bold
                        color: theme.darkBackground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rack.toggleTransport()
                    }
                }
                Rectangle {
                    objectName: "tempoDown"
                    Layout.preferredWidth: 24; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "−"; font.pixelSize: 14; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.nudgeTempo(-1) }
                }
                Text {
                    objectName: "tempoText"
                    Layout.preferredWidth: 62
                    horizontalAlignment: Text.AlignHCenter
                    text: Math.round(rack.tempo) + " BPM"
                    font.family: "monospace"
                    font.pixelSize: 12
                    color: theme.brightForeground
                }
                Rectangle {
                    objectName: "tempoUp"
                    Layout.preferredWidth: 24; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "+"; font.pixelSize: 14; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.nudgeTempo(1) }
                }
                Rectangle {
                    objectName: "swingDown"
                    visible: win.tier === "full" || win.tier === "compact"
                    Layout.preferredWidth: 24; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "−"; font.pixelSize: 14; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.nudgeSwing(-0.05) }
                }
                Text {
                    objectName: "swingText"
                    visible: win.tier === "full" || win.tier === "compact"
                    Layout.preferredWidth: 74
                    horizontalAlignment: Text.AlignHCenter
                    text: "swing " + Math.round(rack.swing * 100) + "%"
                    font.family: "monospace"
                    font.pixelSize: 12
                    color: theme.brightForeground
                }
                Rectangle {
                    objectName: "swingUp"
                    visible: win.tier === "full" || win.tier === "compact"
                    Layout.preferredWidth: 24; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "+"; font.pixelSize: 14; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.nudgeSwing(0.05) }
                }
                Rectangle {
                    objectName: "undoButton"
                    visible: rack.canUndo
                    Layout.preferredWidth: 28; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "↶"; font.pixelSize: 15; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.undo() }
                }
                Rectangle {
                    objectName: "redoButton"
                    visible: rack.canRedo
                    Layout.preferredWidth: 28; Layout.preferredHeight: 28; radius: 3
                    color: theme.lighterBackground
                    Text { anchors.centerIn: parent; text: "↷"; font.pixelSize: 15; color: theme.foreground }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rack.redo() }
                }
                Item { Layout.fillWidth: true }
                Text {
                    text: rack.slotCount + " / 16 slots"
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: theme.muted
                }
            }
        }

        // ---------------- add bar ----------------
        Rectangle {
            objectName: "addBar"
            visible: win.tier !== "bar"
            Layout.fillWidth: true
            Layout.preferredHeight: 50
            color: theme.background
            border.color: theme.lighterBackground
            border.width: 1
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                Text {
                    text: "add plugin"
                    font.family: theme.fontFamily
                    font.pixelSize: 11
                    color: theme.muted
                }
                ComboBox {
                    id: addPicker
                    objectName: "addPicker"
                    Layout.preferredWidth: Math.min(420, Math.max(150, win.width - 260))
                    Layout.preferredHeight: 28
                    model: rack.available
                    textRole: "label"
                    delegate: PickerDelegate { control: addPicker }
                    font.family: theme.fontFamily
                    font.pixelSize: 12
                    background: Rectangle {
                        color: theme.lighterBackground
                        radius: 3
                        border.color: theme.muted
                    }
                    contentItem: Text {
                        leftPadding: 8
                        verticalAlignment: Text.AlignVCenter
                        text: addPicker.displayText
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        color: theme.brightForeground
                        elide: Text.ElideRight
                    }
                    popup: Popup {
                        y: addPicker.height
                        width: addPicker.width
                        padding: 1
                        background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                        contentItem: ListView {
                            implicitHeight: Math.min(360, contentHeight)
                            clip: true
                            model: addPicker.delegateModel
                            currentIndex: addPicker.highlightedIndex
                            ScrollIndicator.vertical: ScrollIndicator {}
                        }
                    }
                }
                Rectangle {
                    objectName: "addButton"
                    width: 62; height: 28; radius: 3
                    color: theme.accent
                    opacity: rack.available.length > 0 ? 1 : 0.4
                    Text {
                        anchors.centerIn: parent
                        text: "add"
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        color: theme.darkBackground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            if (addPicker.currentIndex < 0 || addPicker.currentIndex >= rack.available.length) return
                            const a = rack.available[addPicker.currentIndex]
                            rack.addPlugin(a.label, a.plugin)
                        }
                    }
                }
                Text {
                    visible: win.tier !== "micro"
                    text: "↑ ↓ reorder · bypass per slot · sliders where shown"
                    font.family: theme.fontFamily
                    font.pixelSize: 11
                    color: theme.muted
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }

        // ---------------- slot list ----------------
        ListView {
            id: slotList
            objectName: "slotList"
            visible: win.tier !== "bar"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 8
            spacing: 8
            clip: true
            model: rack.slotList

            delegate: Rectangle {
                id: slotCard
                width: slotList.width
                // A slot with its own editor window (speechfit included),
                // when that editor window is installed, shows no generic
                // sliders, so its card is header-height: edit / bypass /
                // ↑ / ↓ / remove only.
                height: slotCard.slotData.controls.length > 0 ? 46 + ctlFlow.height : 46
                radius: 4
                color: theme.darkBackground
                border.color: theme.lighterBackground
                border.width: 1

                property var slotData: modelData
                property var slotIndex: modelData.index

                RowLayout {
                    id: slotHeader
                    x: 10; y: 8
                    width: parent.width - 20
                    height: 30
                    spacing: 8

                    Text {
                        text: "#" + (slotCard.slotIndex + 1)
                        font.family: "monospace"
                        font.pixelSize: 13
                        color: theme.accent
                    }
                    Text {
                        text: slotCard.slotData.label
                        font.family: theme.fontFamily
                        font.pixelSize: 13
                        color: theme.brightForeground
                    }
                    Text {
                        text: slotCard.slotData.name
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.muted
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    // Per-slot bypass: a highlighted button exactly like the
                    // one inside the plugins (yellow fill while bypassed),
                    // not a 0..1 slider. Toggles the plugin's own Bypass
                    // control: stored in rack.conf immediately and sent live
                    // (hururack-ctl bypass-slot, no restart), falling back to
                    // the apply (restart) path if the live send fails.
                    Rectangle {
                        objectName: "bypass_" + slotCard.slotIndex
                        visible: slotCard.slotData.hasBypass === true
                        readonly property bool shownBypassed:
                            slotCard.slotData.bypassLive === true
                                ? slotCard.slotData.liveBypassed === 1
                                : slotCard.slotData.bypassed === true
                        width: 104; height: 24; radius: 3
                        color: shownBypassed ? theme.yellow : theme.lighterBackground
                        Text {
                            anchors.centerIn: parent
                            text: "bypass: " + (parent.shownBypassed ? "on" : "off")
                            font.family: theme.fontFamily
                            font.pixelSize: 11
                            color: parent.shownBypassed ? theme.darkBackground : theme.foreground
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            // The click toggles the stored control (the label
                            // shows live state when the plugin publishes it)
                            // and tries the live flip immediately.
                            onClicked: {
                                if (slotCard.slotData.bypassIndex >= 0)
                                    rack.setSlotBypass(slotCard.slotIndex,
                                                       !(parent.shownBypassed === true))
                            }
                        }
                    }
                    Rectangle {
                        objectName: "edit_" + slotCard.slotIndex
                        width: 66; height: 24; radius: 3
                        color: theme.lighterBackground
                        border.color: theme.muted
                        Text {
                            anchors.centerIn: parent
                            text: "edit"
                            font.family: theme.fontFamily
                            font.pixelSize: 11
                            color: theme.foreground
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: rack.openEditor(slotCard.slotIndex)
                        }
                    }
                    Rectangle {
                        objectName: "up_" + slotCard.slotIndex
                        width: 26; height: 24; radius: 3
                        color: theme.lighterBackground
                        opacity: slotCard.slotIndex > 0 ? 1 : 0.35
                        Text { anchors.centerIn: parent; text: "↑"
                               font.family: theme.fontFamily; font.pixelSize: 12; color: theme.foreground }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: rack.moveSlot(slotCard.slotIndex, -1)
                        }
                    }
                    Rectangle {
                        objectName: "down_" + slotCard.slotIndex
                        width: 26; height: 24; radius: 3
                        color: theme.lighterBackground
                        opacity: slotCard.slotIndex < rack.slotCount - 1 ? 1 : 0.35
                        Text { anchors.centerIn: parent; text: "↓"
                               font.family: theme.fontFamily; font.pixelSize: 12; color: theme.foreground }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: rack.moveSlot(slotCard.slotIndex, 1)
                        }
                    }
                    Rectangle {
                        objectName: "remove_" + slotCard.slotIndex
                        width: 62; height: 24; radius: 3
                        color: "transparent"
                        border.color: theme.red
                        Text { anchors.centerIn: parent; text: "remove"
                               font.family: theme.fontFamily; font.pixelSize: 11; color: theme.red }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: rack.removeSlot(slotCard.slotIndex)
                        }
                    }
                }

                // Generic controls only: a slot with its own editor window
                // (speechfit included), when that editor window is installed,
                // keeps just edit / bypass / ↑ / ↓ / remove here — its
                // sliders would only fight the real window's shared-mmap
                // edits. Bypass is the header button above, so it never
                // appears here either.
                Flow {
                    id: ctlFlow
                    visible: slotCard.slotData.controls.length > 0
                    x: 10; y: 42
                    width: parent.width - 20
                    spacing: 14

                    Repeater {
                        model: slotCard.slotData.controls
                        delegate: RowLayout {
                            width: 290
                            height: 40
                            spacing: 4

                            property var ctrl: modelData
                            readonly property real frac: ctrl.isLog
                                ? Math.log(Math.max(ctrl.value, ctrl.lo) / ctrl.lo) / Math.log(ctrl.hi / ctrl.lo)
                                : Math.max(0, Math.min(1, (ctrl.value - ctrl.lo) / (ctrl.hi - ctrl.lo)))

                            Text {
                                Layout.preferredWidth: 92
                                text: ctrl.name
                                elide: Text.ElideRight
                                font.family: theme.fontFamily
                                font.pixelSize: 11
                                color: theme.foreground
                            }
                            Switch {
                                visible: ctrl.isToggle
                                Layout.preferredWidth: 122
                                checked: ctrl.value > 0.5
                                onToggled: {
                                    const want = checked ? 1 : 0
                                    if (want !== Math.round(ctrl.value))
                                        rack.setControl(slotCard.slotIndex, ctrl.index, want)
                                }
                            }
                            Slider {
                                visible: !ctrl.isToggle
                                objectName: "ctrl_" + slotCard.slotIndex + "_" + ctrl.index
                                Layout.preferredWidth: 122
                                from: 0
                                to: 1
                                stepSize: ctrl.isInt ? 1 / Math.max(1, ctrl.hi - ctrl.lo) : 0.001
                                value: frac
                                onPressedChanged: {
                                    if (pressed) rack.beginGesture()
                                    else rack.endGesture()
                                }
                                onMoved: {
                                    let v = ctrl.isLog
                                        ? ctrl.lo * Math.pow(ctrl.hi / ctrl.lo, value)
                                        : ctrl.lo + value * (ctrl.hi - ctrl.lo)
                                    if (ctrl.isInt) v = Math.round(v)
                                    rack.setControl(slotCard.slotIndex, ctrl.index, v)
                                }
                            }
                            Text {
                                Layout.preferredWidth: 52
                                text: win.fmtVal(ctrl)
                                font.family: "monospace"
                                font.pixelSize: 11
                                color: theme.brightForeground
                            }
                        }
                    }
                }
            }
        }

        // ---------------- footer ----------------
        Rectangle {
            objectName: "footer"
            Layout.fillWidth: true
            Layout.preferredHeight: win.tier === "bar" ? 36 : 68
            color: theme.darkerBackground
            border.color: theme.lighterBackground
            border.width: 1
            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                // ---------------- device row ----------------
                RowLayout {
                    visible: win.tier !== "bar"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 32
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    spacing: 8
                    Text {
                        text: "in"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.muted
                    }
                    ComboBox {
                        id: inputPicker
                        objectName: "inputPicker"
                        Layout.preferredWidth: win.width < 760 ? 130 : (win.width < 1000 ? 180 : 250)
                        model: rack.inputLabels
                        delegate: PickerDelegate { control: inputPicker }
                        // The widget writes currentIndex itself on activation,
                        // which kills a plain `currentIndex:` binding — then a
                        // failed switch (or a change made from the CLI) could
                        // never be reflected back. A Binding object survives
                        // that write, so the picker keeps tracking the model.
                        Binding {
                            target: inputPicker
                            property: "currentIndex"
                            value: rack.inputIndex
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: rack.setInputIndex(currentIndex)
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        background: Rectangle {
                            color: theme.lighterBackground
                            radius: 3
                            border.color: theme.muted
                        }
                        contentItem: Text {
                            leftPadding: 8
                            verticalAlignment: Text.AlignVCenter
                            text: inputPicker.displayText
                            font.family: theme.fontFamily
                            font.pixelSize: 12
                            color: theme.brightForeground
                            elide: Text.ElideRight
                        }
                        popup: Popup {
                            y: inputPicker.height
                            width: inputPicker.width
                            padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView {
                                implicitHeight: Math.min(360, contentHeight)
                                clip: true
                                model: inputPicker.delegateModel
                                currentIndex: inputPicker.highlightedIndex
                                ScrollIndicator.vertical: ScrollIndicator {}
                            }
                        }
                    }
                    Text {
                        text: "out"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.muted
                    }
                    ComboBox {
                        id: outputPicker
                        objectName: "outputPicker"
                        Layout.preferredWidth: win.width < 760 ? 130 : (win.width < 1000 ? 180 : 250)
                        model: rack.outputLabels
                        delegate: PickerDelegate { control: outputPicker }
                        Binding {
                            target: outputPicker
                            property: "currentIndex"
                            value: rack.outputIndex
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: rack.setOutputIndex(currentIndex)
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        background: Rectangle {
                            color: theme.lighterBackground
                            radius: 3
                            border.color: theme.muted
                        }
                        contentItem: Text {
                            leftPadding: 8
                            verticalAlignment: Text.AlignVCenter
                            text: outputPicker.displayText
                            font.family: theme.fontFamily
                            font.pixelSize: 12
                            color: theme.brightForeground
                            elide: Text.ElideRight
                        }
                        popup: Popup {
                            y: outputPicker.height
                            width: outputPicker.width
                            padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView {
                                implicitHeight: Math.min(360, contentHeight)
                                clip: true
                                model: outputPicker.delegateModel
                                currentIndex: outputPicker.highlightedIndex
                                ScrollIndicator.vertical: ScrollIndicator {}
                            }
                        }
                    }
                    Rectangle {
                        objectName: "devicesRefresh"
                        // Micro tiles drop the refresh control (a convenience —
                        // widening the window or the 3 s poll re-lists devices);
                        // it is what keeps the device row inside a 480 px tile.
                        visible: win.tier === "full" || win.tier === "compact"
                        width: 74; height: 24; radius: 3
                        color: theme.lighterBackground
                        Text {
                            anchors.centerIn: parent
                            text: "refresh"
                            font.family: theme.fontFamily
                            font.pixelSize: 11
                            color: theme.foreground
                        }
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: rack.refreshDevices()
                        }
                    }
                    Text {
                        visible: win.tier === "full"
                        text: "rate"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.muted
                    }
                    ComboBox {
                        id: ratePicker
                        objectName: "ratePicker"
                        visible: win.tier === "full"
                        Layout.preferredWidth: 118
                        model: win.clockRateLabels
                        delegate: PickerDelegate { control: ratePicker }
                        Binding {
                            target: ratePicker
                            property: "currentIndex"
                            value: Math.max(0, win.clockRaws.indexOf(rack.clockRate))
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: rack.setClockRate(win.clockRaws[currentIndex])
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        background: Rectangle {
                            color: theme.lighterBackground
                            radius: 3
                            border.color: theme.muted
                        }
                        contentItem: Text {
                            leftPadding: 8
                            verticalAlignment: Text.AlignVCenter
                            text: ratePicker.displayText
                            font.family: theme.fontFamily
                            font.pixelSize: 12
                            color: theme.brightForeground
                            elide: Text.ElideRight
                        }
                        popup: Popup {
                            y: ratePicker.height
                            width: ratePicker.width
                            padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView {
                                implicitHeight: Math.min(360, contentHeight)
                                clip: true
                                model: ratePicker.delegateModel
                                currentIndex: ratePicker.highlightedIndex
                                ScrollIndicator.vertical: ScrollIndicator {}
                            }
                        }
                    }
                    Text {
                        visible: win.tier === "full"
                        text: "buffer"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.muted
                    }
                    ComboBox {
                        id: bufferPicker
                        objectName: "bufferPicker"
                        visible: win.tier === "full"
                        Layout.preferredWidth: 118
                        model: win.bufferLabels
                        delegate: PickerDelegate { control: bufferPicker }
                        Binding {
                            target: bufferPicker
                            property: "currentIndex"
                            value: Math.max(0, win.bufferRaws.indexOf(rack.clockQuantum))
                            restoreMode: Binding.RestoreNone
                        }
                        onActivated: rack.setClockQuantum(win.bufferRaws[currentIndex])
                        font.family: theme.fontFamily
                        font.pixelSize: 12
                        background: Rectangle {
                            color: theme.lighterBackground
                            radius: 3
                            border.color: theme.muted
                        }
                        contentItem: Text {
                            leftPadding: 8
                            verticalAlignment: Text.AlignVCenter
                            text: bufferPicker.displayText
                            font.family: theme.fontFamily
                            font.pixelSize: 12
                            color: theme.brightForeground
                            elide: Text.ElideRight
                        }
                        popup: Popup {
                            y: bufferPicker.height
                            width: bufferPicker.width
                            padding: 1
                            background: Rectangle { color: theme.darkBackground; border.color: theme.muted }
                            contentItem: ListView {
                                implicitHeight: Math.min(360, contentHeight)
                                clip: true
                                model: bufferPicker.delegateModel
                                currentIndex: bufferPicker.highlightedIndex
                                ScrollIndicator.vertical: ScrollIndicator {}
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                }

                // ---------------- chain row ----------------
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 32
                    Layout.leftMargin: 12
                    Layout.rightMargin: 12
                    spacing: 12

                Rectangle {
                    id: chainButton
                    objectName: "chainButton"
                    // Micro tiles narrow the three footer buttons so the two
                    // status texts still get room to read.
                    Layout.preferredWidth: win.tier === "micro" ? 84 : 96
                    Layout.preferredHeight: 24
                    radius: 3
                    color: rack.chainOn ? theme.accent : theme.lighterBackground
                    opacity: rack.chainBusy ? 0.6 : 1
                    Text {
                        anchors.centerIn: parent
                        text: "chain: " + (rack.chainBusy ? "…" : (rack.chainOn ? "on" : "off"))
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: rack.chainOn ? theme.darkBackground : theme.foreground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rack.toggleChain()
                    }
                }
                Rectangle {
                    id: bypassButton
                    objectName: "bypassButton"
                    // Micro tiles drop true bypass to make room for the status
                    // texts. It stays visible while engaged: this button is the
                    // only way back out (CLI equivalent: hururack-ctl use).
                    visible: rack.chainOn && (win.tier === "full" || rack.bypassed)
                    Layout.preferredWidth: win.tier === "full" ? 104 : 92
                    Layout.preferredHeight: 24
                    radius: 3
                    color: rack.bypassed ? theme.yellow : theme.lighterBackground
                    opacity: rack.chainBusy ? 0.6 : 1
                    Text {
                        anchors.centerIn: parent
                        text: "bypass: " + (rack.bypassed ? "on" : "off")
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: rack.bypassed ? theme.darkBackground : theme.foreground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rack.toggleBypass()
                    }
                }
                Rectangle {
                    objectName: "applyButton"
                    visible: rack.dirty
                    Layout.preferredWidth: win.tier === "micro" ? 104 : 118
                    Layout.preferredHeight: 24
                    radius: 3
                    color: theme.yellow
                    Text {
                        anchors.centerIn: parent
                        text: "apply (restart)"
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        color: theme.darkBackground
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: rack.apply()
                    }
                }
                Text {
                    // Shrinkable: a Text's implicit width is part of the row's
                    // minimum, so without a zero minimum and a proportional cap
                    // the footer could never follow the window (measured 1006 px
                    // — the buffer picker was clipped already at 900x480).
                    Layout.minimumWidth: 0
                    Layout.maximumWidth: win.statusTextWidth
                    elide: Text.ElideRight
                    text: !rack.chainOn
                        ? "○ chain idle"
                        : (rack.bypassed
                            ? "● bypassed — direct to hardware"
                            : (rack.inputRaw === "system"
                                ? "● chain live (rack.sink)"
                                : "● chain live — tapping " + rack.input))
                        + (rack.clockLive ? " · clock locked" : "")
                    font.family: theme.fontFamily
                    font.pixelSize: 11
                    color: rack.chainOn ? (rack.bypassed ? theme.yellow : theme.green) : theme.muted
                }
                Item { Layout.fillWidth: true }
                Text {
                    Layout.minimumWidth: 0
                    text: rack.status !== ""
                        ? rack.status
                        : "add LADSPA plugins above · pick input/output above (changes restart the chain)"
                    elide: Text.ElideRight
                    font.family: theme.fontFamily
                    font.pixelSize: 11
                    color: theme.muted
                    Layout.maximumWidth: win.messageTextWidth
                    visible: !win.bypassNeedsRoom
                }
                }
            }
        }
    }

    // Keyboard shortcuts overlay (? toggles, Esc / click closes).
    Rectangle {
        objectName: "helpOverlay"
        anchors.fill: parent
        visible: win.helpVisible
        z: 100
        color: "#cc000000"
        MouseArea {
            anchors.fill: parent
            onClicked: win.helpVisible = false
        }
        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 28, 520)
            height: Math.min(parent.height - 28, 390)
            radius: 4
            color: theme.darkBackground
            border.width: 2
            border.color: theme.accent
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 18
                spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        Layout.fillWidth: true
                        text: "Keyboard Shortcuts"
                        color: theme.brightForeground
                        font.family: theme.fontFamily
                        font.pixelSize: 16
                        font.bold: true
                    }
                    Text {
                        text: "Esc / ?"
                        color: theme.accent
                        font.family: "monospace"
                        font.pixelSize: 11
                    }
                }
                Rectangle { Layout.fillWidth: true; height: 1; color: theme.lighterBackground }
                GridLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    columns: 2
                    columnSpacing: 16
                    rowSpacing: 6
                    Repeater {
                        model: [
                            { k: "Space", d: "Play / stop master transport" },
                            { k: "[ / ] · { / }", d: "Tempo −1/+1 or −5/+5 BPM" },
                            { k: "Ctrl+Z / Ctrl+Shift+Z", d: "Undo / redo" },
                            { k: "Ctrl+Y", d: "Redo" },
                            { k: "?", d: "Show / hide shortcuts" },
                            { k: "Esc", d: "Close shortcuts" }
                        ]
                        RowLayout {
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                Layout.preferredWidth: 150
                                text: modelData.k
                                color: theme.accent
                                font.family: "monospace"
                                font.pixelSize: 11
                                font.bold: true
                            }
                            Text {
                                Layout.fillWidth: true
                                text: modelData.d
                                color: theme.foreground
                                font.family: theme.fontFamily
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }
        }
    }
}
