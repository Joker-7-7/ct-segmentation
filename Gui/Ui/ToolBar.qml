pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as Controls
import QtQuick.Layouts
import Vtk 1.0 as Vtk
import "Theme.js" as Theme

Rectangle {
    id: root

    required property Vtk.SegmentationAdapter segmentation
    property bool largeModel: false
    property int expanded: -1
    readonly property bool supportsCuda: Qt.platform.os !== "osx"
    property bool useGpu: false
    readonly property string device: useGpu ? "cuda" : "cpu"
    readonly property string deviceName: useGpu ? "RTX (CUDA)" : "CPU"
    signal openFolder
    signal openFile
    signal saveProject
    signal saveProjectAs
    signal loadProject
    signal exportSegmentation
    signal importMask
    signal segmentAll
    signal segmentVolume
    signal segmentTeeth
    signal segmentTeethAndPulp
    signal segmentPulp

    implicitHeight: 62
    color: Theme.panel

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 18
        anchors.rightMargin: 18
        spacing: 14
        Image {
            source: Theme.icon("logo")
            sourceSize: Qt.size(30, 30)
        }
        Controls.Label {
            visible: root.width >= 1220
            text: qsTr("CT Segmentation")
            font.pixelSize: 16
            font.weight: Font.DemiBold
            Layout.leftMargin: -6
        }
        Rectangle {
            implicitWidth: 1
            implicitHeight: 26
            color: Theme.line
        }
        AppButton {
            id: openButton
            text: qsTr("Open")
            symbol: "folder"
            hasMenu: true
            enabled: !root.segmentation.busy
            selected: openMenu.visible
            onClicked: openMenu.open()
            AppMenu {
                id: openMenu
                Controls.MenuItem {
                    text: qsTr("Open DICOM folder")
                    icon.source: Theme.icon("folder")
                    onTriggered: root.openFolder()
                }
                Controls.MenuItem {
                    text: qsTr("Open DICOM file")
                    icon.source: Theme.icon("file")
                    onTriggered: root.openFile()
                }
                Controls.MenuSeparator {}
                Controls.MenuItem {
                    text: qsTr("Import ToothSeg mask")
                    icon.source: Theme.icon("import")
                    enabled: root.segmentation.ready && !root.segmentation.busy
                    onTriggered: root.importMask()
                }
            }
        }
        AppButton {
            text: qsTr("Project")
            symbol: "study"
            hasMenu: true
            enabled: root.segmentation.ready && !root.segmentation.busy
            selected: projectMenu.visible
            onClicked: projectMenu.open()
            AppMenu {
                id: projectMenu
                Controls.MenuItem {
                    text: qsTr("Load project…")
                    onTriggered: root.loadProject()
                }
                Controls.MenuSeparator {}
                Controls.MenuItem {
                    text: qsTr("Save project")
                    onTriggered: root.saveProject()
                }
                Controls.MenuItem {
                    text: qsTr("Save project as…")
                    onTriggered: root.saveProjectAs()
                }
                Controls.MenuSeparator {}
                Controls.MenuItem {
                    text: qsTr("Export segmentation…")
                    onTriggered: root.exportSegmentation()
                }
            }
        }
        Row {
            spacing: 3
            AppButton {
                text: qsTr("Undo")
                symbol: "undo"
                display: Controls.Button.IconOnly
                enabled: root.segmentation.ready && !root.segmentation.busy && root.segmentation.canUndo
                onClicked: root.segmentation.Undo()
            }
            AppButton {
                text: qsTr("Redo")
                symbol: "redo"
                display: Controls.Button.IconOnly
                enabled: root.segmentation.ready && !root.segmentation.busy && root.segmentation.canRedo
                onClicked: root.segmentation.Redo()
            }
        }
        Item {
            Layout.fillWidth: true
        }
        Rectangle {
            implicitWidth: toolRow.implicitWidth + 8
            implicitHeight: 42
            color: Theme.field
            radius: 8
            border.color: Theme.line
            Row {
                id: toolRow
                anchors.centerIn: parent
                spacing: 3
                Repeater {
                    model: [qsTr("Navigate"), qsTr("Brush"), qsTr("Eraser")]
                    AppButton {
                        required property int index
                        required property string modelData
                        text: modelData
                        symbol: ["pointer", "brush", "eraser"][index]
                        selected: root.segmentation.tool === index
                        enabled: root.segmentation.ready && !root.segmentation.busy && (index === 0 || root.segmentation.labels.activeLabel !== 0)
                        onClicked: root.segmentation.tool = index
                    }
                }
            }
        }
        Item {
            Layout.fillWidth: true
        }
        Row {
            spacing: 3
            AppButton {
                text: qsTr("Four views")
                display: Controls.Button.IconOnly
                symbol: "grid"
                selected: !root.largeModel && root.expanded < 0
                onClicked: {
                    root.expanded = -1;
                    root.largeModel = false;
                }
            }
            AppButton {
                text: qsTr("Large 3D view with slices")
                display: Controls.Button.IconOnly
                symbol: "focus"
                selected: root.largeModel && root.expanded < 0
                onClicked: {
                    root.expanded = -1;
                    root.largeModel = true;
                }
            }
        }
        Rectangle {
            implicitWidth: 1
            implicitHeight: 26
            color: Theme.line
        }
        AppButton {
            id: autoButton
            text: qsTr("Auto-segment")
            symbol: "scan"
            hasMenu: true
            primary: true
            enabled: root.segmentation.ready && !root.segmentation.busy
            onClicked: autoMenu.open()
            AppMenu {
                id: autoMenu
                width: 280
                x: autoButton.width - width
                Controls.MenuItem {
                    text: qsTr("Segment all structures")
                    icon.source: Theme.icon("scan")
                    onTriggered: root.segmentAll()
                }
                Controls.MenuSeparator {}
                Controls.MenuItem {
                    text: qsTr("Segment whole CT")
                    icon.source: Theme.icon("cube")
                    onTriggered: root.segmentVolume()
                }
                Controls.MenuItem {
                    text: qsTr("Segment individual teeth")
                    icon.source: Theme.icon("teeth")
                    onTriggered: root.segmentTeeth()
                }
                Controls.MenuItem {
                    text: qsTr("Segment teeth and root canals")
                    icon.source: Theme.icon("teeth")
                    onTriggered: root.segmentTeethAndPulp()
                }
                Controls.MenuItem {
                    text: qsTr("Segment root canals")
                    icon.source: Theme.icon("teeth")
                    enabled: (root.segmentation.labels.activeItem.toothClass ?? 0) > 0
                    onTriggered: root.segmentPulp()
                }
                Controls.MenuSeparator {
                    visible: root.supportsCuda
                }
                Controls.MenuItem {
                    visible: root.supportsCuda
                    text: "CPU"
                    checkable: true
                    autoExclusive: true
                    checked: !root.useGpu
                    onTriggered: root.useGpu = false
                }
                Controls.MenuItem {
                    visible: root.supportsCuda
                    text: "RTX (CUDA)"
                    checkable: true
                    autoExclusive: true
                    checked: root.useGpu
                    onTriggered: root.useGpu = true
                }
            }
        }
    }
    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.line
    }
}
