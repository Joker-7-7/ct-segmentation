pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQml.Models
import Vtk 1.0 as Vtk
import "Theme.js" as Theme

Rectangle {
    id: root

    required property Vtk.SegmentationAdapter segmentation
    readonly property Vtk.LabelListModel labels: segmentation.labels
    readonly property var active: labels.activeItem
    readonly property bool hasLabel: segmentation.ready && labels.activeLabel !== 0
    readonly property string query: search.text.trim().toLowerCase()

    color: Theme.panel
    enabled: segmentation.ready && !segmentation.busy

    Connections {
        target: root.labels
        function onModelReset() {
            search.clear();
            scroller.contentY = 0;
            structures.collapsed = teeth.collapsed = upper.collapsed = lower.collapsed = pulp.collapsed = false;
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        BrushSettings {
            segmentation: root.segmentation
            Layout.fillWidth: true
            Layout.margins: 16
            Layout.topMargin: 12
            Layout.bottomMargin: 12
        }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.line
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 12
            Layout.topMargin: 6
            Label {
                text: qsTr("Labels")
                font.pixelSize: 16
                font.weight: Font.DemiBold
                Layout.fillWidth: true
            }
            AppButton {
                text: qsTr("Add label")
                symbol: "plus"
                hint: qsTr("Choose a color to add or select a label")
                onClicked: picker.open()
            }
        }
        TextField {
            id: search
            Layout.fillWidth: true
            Layout.margins: 16
            Layout.topMargin: 4
            Layout.bottomMargin: 6
            implicitHeight: 32
            leftPadding: 32
            rightPadding: 32
            placeholderText: qsTr("Search labels")
            onTextChanged: scroller.contentY = 0
            background: Rectangle {
                radius: 6
                color: Theme.field
                border.color: search.activeFocus ? Theme.accent : Theme.line
            }
            Image {
                anchors.left: parent.left
                anchors.leftMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                source: Theme.icon("search")
                sourceSize: Qt.size(15, 15)
            }
            AppButton {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                symbol: "close"
                display: Button.IconOnly
                text: qsTr("Clear search")
                visible: search.text.length > 0
                onClicked: search.clear()
            }
        }

        Flickable {
            id: scroller
            Layout.fillHeight: true
            Layout.fillWidth: true
            contentWidth: width
            contentHeight: groups.height + 12
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: ScrollBar {}

            Column {
                id: groups
                x: 14
                width: parent.width - 28
                spacing: 6
                LabelSection {
                    id: structures
                    title: qsTr("Structures")
                }
                LabelSection {
                    id: teeth
                    title: qsTr("Teeth")
                }
                LabelSection {
                    id: upper
                    title: qsTr("Upper teeth · classes 1–16")
                }
                LabelSection {
                    id: lower
                    title: qsTr("Lower teeth · classes 17–32")
                }
                LabelSection {
                    id: pulp
                    title: qsTr("Pulp and root canals")
                }
                Label {
                    visible: upper.visible || lower.visible
                    width: parent.width
                    color: Theme.muted
                    text: qsTr("Numbers are ToothSeg class IDs. Select a tooth, then choose Auto-segment → Segment root canals.")
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
                Label {
                    width: parent.width
                    topPadding: 14
                    wrapMode: Text.WordWrap
                    color: Theme.muted
                    visible: !root.segmentation.ready || !entries.count || !(structures.visible || teeth.visible || upper.visible || lower.visible || pulp.visible)
                    text: !root.segmentation.ready ? qsTr("Open a CT study to edit labels.") : entries.count ? qsTr("No matching labels") : qsTr("Add a label or run auto-segmentation to start.")
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.line
        }
        ColumnLayout {
            Layout.margins: 12
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            Layout.fillWidth: true
            spacing: 3
            Label {
                text: qsTr("Active label")
                color: Theme.secondary
                font.pixelSize: 12
                font.weight: Font.Medium
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                Rectangle {
                    visible: root.hasLabel
                    implicitWidth: 12
                    implicitHeight: 12
                    radius: 3
                    color: root.active.labelColor ?? "transparent"
                }
                Label {
                    Layout.fillWidth: true
                    Layout.leftMargin: 4
                    text: root.segmentation.ready ? (root.active.caption ?? qsTr("None")) : qsTr("None")
                    textFormat: Text.PlainText
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    ToolTip.visible: truncated && labelHover.hovered
                    ToolTip.text: text
                    HoverHandler { id: labelHover }
                }
                AppButton {
                    enabled: root.hasLabel
                    display: Button.IconOnly
                    symbol: root.active.labelVisible ? "eye" : "eye-off"
                    text: root.active.labelVisible ? qsTr("Hide label") : qsTr("Show label")
                    onClicked: root.labels.setVisible(root.labels.activeLabel, !root.active.labelVisible)
                }
                AppButton {
                    enabled: root.hasLabel
                    display: Button.IconOnly
                    symbol: "edit"
                    text: qsTr("Rename label")
                    onClicked: {
                        newName.text = root.active.caption;
                        renameDialog.open();
                    }
                }
                AppButton {
                    enabled: root.hasLabel
                    display: Button.IconOnly
                    destructive: true
                    symbol: "trash"
                    text: qsTr("Delete label and its voxels")
                    onClicked: deleteDialog.open()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pixelSize: 12
                color: root.hasLabel && !root.active.labelVisible ? Theme.danger : Theme.muted
                text: root.hasLabel && !root.active.labelVisible ? qsTr("Show this label to edit it.")
                    : root.active.pulpForTooth > 0 ? qsTr("Edits affect only this canal layer within the tooth crop.")
                    : root.segmentation.tool === 2 ? qsTr("Eraser removes only the active label.")
                    : qsTr("The brush overwrites other labels.")
            }
        }
    }

    component LabelSection: Column {
        id: section
        required property string title
        property alias entries: flow
        property bool collapsed: false
        readonly property bool anyVisible: flow.children.some(item => item.labelVisible)
        function toggleVisibility() {
            root.labels.setGroupVisible(flow.children.map(item => item.colorIndex), !anyVisible);
        }

        width: groups.width
        spacing: 2
        visible: root.segmentation.ready && flow.children.some(item => item.matches)
        RowLayout {
            width: parent.width
            spacing: 0
            AppButton {
                text: section.title
                symbol: section.collapsed && !root.query ? "right" : "down"
                icon.width: 14
                icon.height: 14
                implicitHeight: 25
                horizontalPadding: 3
                font.pixelSize: 12
                enabled: !root.query
                onClicked: section.collapsed = !section.collapsed
            }
            Item { Layout.fillWidth: true }
            AppButton {
                visible: flow.children.length > 1 && !root.query
                symbol: section.anyVisible ? "eye" : "eye-off"
                display: Button.IconOnly
                text: section.anyVisible ? qsTr("Hide group") : qsTr("Show group")
                implicitHeight: 25
                onClicked: section.toggleVisibility()
            }
        }
        Flow {
            id: flow
            width: parent.width
            spacing: 4
            visible: !section.collapsed || root.query.length > 0
        }
    }

    // One delegate per label. Reparenting only affects presentation, never the mask order.
    Instantiator {
        id: entries
        model: root.labels
        delegate: Button {
            id: entry
            required property string caption
            required property color labelColor
            required property int colorIndex
            required property bool labelVisible
            required property bool isTooth
            required property int toothClass
            required property int pulpForTooth
            readonly property int classNumber: pulpForTooth || toothClass
            readonly property bool compact: classNumber > 0
            readonly property bool current: root.labels.activeLabel === colorIndex
            readonly property LabelSection section: pulpForTooth ? pulp : !isTooth ? structures
                : !compact ? teeth : toothClass <= 16 ? upper : lower
            parent: section.entries
            width: compact ? Math.floor((parent.width - 7 * parent.spacing) / 8) : parent.width
            height: compact ? 29 : 34
            padding: 0
            hoverEnabled: true
            readonly property bool matches: compact && /^\d+$/.test(root.query)
                ? String(classNumber) === root.query : caption.toLowerCase().includes(root.query)
            visible: matches
            Accessible.name: caption
            ToolTip.visible: hovered && (compact || name.truncated)
            ToolTip.delay: 350
            ToolTip.text: toothClass > 0 ? qsTr("%1\nDouble-click to focus").arg(caption) : caption
            onClicked: root.labels.select(colorIndex)
            onDoubleClicked: {
                if (toothClass > 0)
                    root.segmentation.FocusTooth(colorIndex);
            }
            background: Rectangle {
                radius: 6
                color: entry.current ? Theme.selected : entry.hovered ? Theme.hover : entry.compact ? Theme.raised : "transparent"
                border.width: entry.current || entry.visualFocus ? 1 : 0
                border.color: entry.visualFocus ? Theme.bright : Theme.accent
                Behavior on color {
                    ColorAnimation { duration: 90 }
                }
            }
            contentItem: Item {
                Rectangle {
                    color: entry.labelColor
                    opacity: entry.labelVisible ? 1 : 0.3
                    width: entry.compact ? parent.width - 12 : 12
                    height: entry.compact ? 3 : 12
                    radius: entry.compact ? 1 : 3
                    x: entry.compact ? 6 : 10
                    y: entry.compact ? parent.height - 6 : (parent.height - height) / 2
                }
                Label {
                    id: name
                    anchors.fill: parent
                    leftPadding: entry.compact ? 0 : 32
                    rightPadding: entry.compact ? 0 : 37
                    bottomPadding: entry.compact ? 4 : 0
                    verticalAlignment: Text.AlignVCenter
                    horizontalAlignment: entry.compact ? Text.AlignHCenter : Text.AlignLeft
                    text: entry.compact ? entry.classNumber : entry.caption
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: !entry.labelVisible ? Theme.muted : entry.current ? Theme.bright : Theme.text
                    font.weight: entry.current ? Font.DemiBold : Font.Normal
                    font.strikeout: !entry.labelVisible
                }
                AppButton {
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.right: parent.right
                    visible: !entry.compact
                    display: Button.IconOnly
                    symbol: entry.labelVisible ? "eye" : "eye-off"
                    text: entry.labelVisible ? qsTr("Hide label") : qsTr("Show label")
                    onClicked: root.labels.setVisible(entry.colorIndex, !entry.labelVisible)
                }
            }
        }
    }

    LabelPicker {
        id: picker
        labels: root.labels
        onAccepted: {
            search.clear();
            for (let i = 0; i < entries.count; ++i) {
                const entry = entries.objectAt(i);
                if (entry.current) {
                    entry.section.collapsed = false;
                    break;
                }
            }
        }
    }
    NoticeDialog {
        id: renameDialog
        title: qsTr("Rename label")
        acceptText: qsTr("Rename")
        acceptEnabled: newName.text.trim().length > 0
        contentItem: TextField {
            id: newName
            selectByMouse: true
            onAccepted: if (renameDialog.acceptEnabled) renameDialog.accept()
        }
        onOpened: {
            newName.forceActiveFocus();
            newName.selectAll();
        }
        onAccepted: root.labels.rename(root.labels.activeLabel, newName.text)
    }
    NoticeDialog {
        id: deleteDialog
        title: qsTr("Delete label")
        message: qsTr("Delete “%1” and all its voxels?").arg(root.active.caption || "")
        acceptText: qsTr("Delete")
        onAccepted: root.labels.remove(root.labels.activeLabel)
    }
}
