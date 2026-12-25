pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Dialogs
import Vtk 1.0 as Vtk
import "qrc:/Gui" as App
import "Theme.js" as Theme

ApplicationWindow {
    id: root

    width: 1400
    height: 900
    minimumWidth: 1120
    minimumHeight: 700
    visible: true
    title: (adapter.modified ? "* " : "") + qsTr("CT Segmentation")
    color: Theme.window
    font.pixelSize: 13
    palette.window: Theme.panel
    palette.windowText: Theme.text
    palette.base: Theme.field
    palette.text: Theme.text
    palette.placeholderText: Theme.muted
    palette.button: Theme.raised
    palette.buttonText: Theme.text
    palette.highlight: Theme.selected
    palette.highlightedText: Theme.bright
    palette.mid: Theme.line
    palette.light: Theme.hover
    palette.midlight: Theme.selected
    palette.dark: Theme.field
    palette.toolTipBase: Theme.raised
    palette.toolTipText: Theme.text

    property var dimensions: [1, 1, 1]
    readonly property var activeLabelDetails: adapter.labels.activeItem
    readonly property bool hasLabel: adapter.ready && adapter.labels.activeLabel !== 0
    readonly property bool historyShortcutsEnabled: adapter.ready && !adapter.busy && !root.Overlay.overlay.visible && !(activeFocusItem instanceof TextInput) && !(activeFocusItem instanceof TextEdit)
    readonly property bool showProgress: adapter.projectRunning || adapter.dentalRunning || adapter.exportRunning
    property bool discardOnClose: false

    function confirmReplacement(action) {
        if (adapter.modified) {
            discardDialog.pending = action;
            discardDialog.open();
        } else {
            action();
        }
    }

    function saveProject() {
        if (adapter.projectFile.toString().length === 0)
            saveFile.open();
        else
            adapter.SaveProject(adapter.projectFile);
    }

    function exportSegmentation(destination: url): void {
        adapter.ExportSegmentation(destination, exportDialog.suffix, exportDialog.scope);
    }

    function showSlices(x: int, y: int, z: int): void {
        emptyToothHint.stop();
        axialPane.slice = z;
        coronalPane.slice = y;
        sagittalPane.slice = x;
        axial.OnSliderChanged(z);
        coronal.OnSliderChanged(y);
        sagittal.OnSliderChanged(x);
        bar.expanded = -1;
    }

    onActiveLabelDetailsChanged: emptyToothHint.stop()
    onShowProgressChanged: emptyToothHint.stop()
    onClosing: function (close) {
        if (adapter.busy && adapter.ready && !adapter.dentalRunning) {
            close.accepted = false;
        } else if (adapter.modified && !discardOnClose) {
            close.accepted = false;
            root.confirmReplacement(function () {
                root.discardOnClose = true;
                root.close();
            });
        }
    }

    Timer {
        id: emptyToothHint
        interval: 2500
    }

    header: App.ToolBar {
        id: bar
        segmentation: adapter
        onOpenFolder: folder.open()
        onOpenFile: file.open()
        onSaveProject: root.saveProject()
        onSaveProjectAs: saveFile.open()
        onLoadProject: projectFile.open()
        onExportSegmentation: exportDialog.open()
        onImportMask: toothMaskFile.open()
        onSegmentAll: allStructuresDialog.open()
        onSegmentVolume: replaceDialog.open()
        onSegmentTeeth: toothSegDialog.open()
        onSegmentTeethAndPulp: teethAndPulpDialog.open()
        onSegmentPulp: pulpDialog.open()
    }

    Shortcut {
        id: undoShortcut
        sequences: [StandardKey.Undo]
        enabled: root.historyShortcutsEnabled && adapter.canUndo
        onActivated: adapter.Undo()
    }
    Shortcut {
        id: redoShortcut
        sequences: [StandardKey.Redo]
        enabled: root.historyShortcutsEnabled && adapter.canRedo
        onActivated: adapter.Redo()
    }
    Shortcut {
        sequences: [StandardKey.Save]
        enabled: adapter.ready && !adapter.busy && !discardDialog.visible && !exportDialog.visible
        onActivated: root.saveProject()
    }
    Shortcut {
        sequences: [StandardKey.SaveAs]
        enabled: adapter.ready && !adapter.busy && !discardDialog.visible && !exportDialog.visible
        onActivated: saveFile.open()
    }
    Shortcut {
        sequence: "Escape"
        enabled: bar.expanded >= 0
        onActivated: bar.expanded = -1
    }

    RowLayout {
        anchors.fill: parent
        spacing: 1

        Rectangle {
            id: workspace
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: Theme.line

            // The scene drains the adapter's render queue. Keep all four VTK items live,
            // even when a single pane covers the others.
            function paneBounds(index: int): rect {
                const gap = 2;
                if (bar.expanded === index)
                    return Qt.rect(0, 0, width, height);
                if (bar.largeModel) {
                    const left = Math.floor((width - gap) * 0.65);
                    const row = Math.floor((height - 2 * gap) / 3);
                    const top = index * (row + gap);
                    if (index === 3)
                        return Qt.rect(0, 0, left, height);
                    return Qt.rect(left + gap, top, width - gap - left, index === 2 ? height - top : row);
                }
                const col = Math.floor((width - gap) / 2);
                const row = Math.floor((height - gap) / 2);
                const right = index % 2 === 1;
                const bottom = index >= 2;
                return Qt.rect(right ? col + gap : 0, bottom ? row + gap : 0, right ? width - gap - col : col, bottom ? height - gap - row : row);
            }

            StudyPane {
                id: axialPane
                paneIndex: 0
                title: qsTr("Axial")
                tint: "#5fd7dd"
                slices: root.dimensions[2]
                onSliceMoved: value => axial.OnSliderChanged(value)
                Vtk.AxialSliceItem {
                    id: axial
                    anchors.fill: parent
                    mainScene: scene
                }
            }
            StudyPane {
                id: coronalPane
                paneIndex: 1
                title: qsTr("Coronal")
                tint: "#f4b670"
                slices: root.dimensions[1]
                onSliceMoved: value => coronal.OnSliderChanged(value)
                Vtk.CoronalSliceItem {
                    id: coronal
                    anchors.fill: parent
                    mainScene: scene
                }
            }
            StudyPane {
                id: sagittalPane
                paneIndex: 2
                title: qsTr("Sagittal")
                tint: "#b79bff"
                slices: root.dimensions[0]
                onSliceMoved: value => sagittal.OnSliderChanged(value)
                Vtk.SagittalSliceItem {
                    id: sagittal
                    anchors.fill: parent
                    mainScene: scene
                }
            }
            StudyPane {
                paneIndex: 3
                title: qsTr("3D labels")
                tint: Theme.text
                Vtk.SceneVtkItem {
                    id: scene
                    anchors.fill: parent
                    axialScene: axial
                    TapHandler {
                        enabled: adapter.tool === 0
                        acceptedButtons: Qt.LeftButton
                        acceptedModifiers: Qt.NoModifier
                        gesturePolicy: TapHandler.DragThreshold
                        onTapped: point => adapter.PickLabel(point.position)
                    }
                }
            }

            Rectangle {
                anchors.fill: parent
                visible: !adapter.ready
                z: 2
                color: Theme.window
                ColumnLayout {
                    anchors.centerIn: parent
                    spacing: 12
                    Image {
                        visible: !adapter.busy
                        Layout.alignment: Qt.AlignHCenter
                        source: Theme.icon("study")
                        sourceSize: Qt.size(192, 144)
                    }
                    BusyIndicator {
                        running: adapter.busy
                        visible: running
                        Layout.alignment: Qt.AlignHCenter
                    }
                    Label {
                        text: adapter.busy ? qsTr("Opening DICOM…") : qsTr("Open a CT study")
                        font.pixelSize: 25
                        font.weight: Font.DemiBold
                        Layout.alignment: Qt.AlignHCenter
                    }
                    Label {
                        visible: !adapter.busy
                        text: qsTr("Open a DICOM series or file to start or resume a project.")
                        color: Theme.secondary
                        font.pixelSize: 14
                        Layout.alignment: Qt.AlignHCenter
                    }
                    RowLayout {
                        visible: !adapter.busy
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: 12
                        spacing: 10
                        AppButton {
                            text: qsTr("Open folder")
                            symbol: "folder"
                            implicitHeight: 40
                            primary: true
                            onClicked: folder.open()
                        }
                        AppButton {
                            text: qsTr("Open file")
                            symbol: "file"
                            implicitHeight: 40
                            onClicked: file.open()
                        }
                    }
                }
            }
        }
        SegmentationsBrowser {
            id: browser
            Layout.preferredWidth: 306
            Layout.fillHeight: true
            segmentation: adapter
        }
    }

    component StudyPane: ViewPane {
        required property int paneIndex
        readonly property rect bounds: workspace.paneBounds(paneIndex)
        expanded: bar.expanded === paneIndex
        x: bounds.x
        y: bounds.y
        width: bounds.width
        height: bounds.height
        z: expanded ? 1 : 0
        enabled: adapter.ready && !adapter.busy && (bar.expanded < 0 || expanded)
        onToggleExpanded: bar.expanded = expanded ? -1 : paneIndex
    }

    footer: Rectangle {
        color: Theme.panel
        implicitHeight: root.showProgress ? 52 : 36
        Rectangle {
            width: parent.width
            height: 1
            color: Theme.line
        }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            spacing: 10
            Rectangle {
                visible: !root.showProgress
                implicitWidth: 10
                implicitHeight: 10
                radius: 5
                color: adapter.ready ? (root.activeLabelDetails.labelColor ?? Theme.muted) : Theme.muted
            }
            BusyIndicator {
                visible: running
                running: root.showProgress
                Layout.preferredWidth: 28
                Layout.preferredHeight: 28
            }
            Label {
                visible: !root.showProgress
                text: !adapter.ready ? qsTr("No study open") : (root.activeLabelDetails.caption ?? qsTr("No label selected"))
                textFormat: Text.PlainText
                elide: Text.ElideRight
                Layout.maximumWidth: 240
                font.weight: Font.Medium
            }
            Label {
                visible: root.hasLabel && !root.showProgress
                color: root.activeLabelDetails.labelVisible ? Theme.secondary : Theme.danger
                text: !root.activeLabelDetails.labelVisible ? qsTr("Hidden · editing disabled") : adapter.tool === 0 ? qsTr("Navigate") : (adapter.tool === 1 ? qsTr("Brush") : qsTr("Eraser")) + "  ·  " + adapter.brushRadius + qsTr(" vox  ·  Wheel adjusts radius")
            }
            Label {
                text: {
                    if (!adapter.ready)
                        return "";
                    if (emptyToothHint.running)
                        return qsTr("This tooth label is empty.");
                    return adapter.dentalStatus;
                }
                textFormat: Text.PlainText
                color: root.showProgress ? Theme.bright : Theme.secondary
                elide: Text.ElideRight
                Layout.fillWidth: true
                horizontalAlignment: root.showProgress ? Text.AlignLeft : Text.AlignRight
                ToolTip.visible: statusHover.hovered && truncated
                ToolTip.text: text
                HoverHandler {
                    id: statusHover
                }
            }
            AppButton {
                text: qsTr("Cancel")
                symbol: "close"
                visible: adapter.dentalRunning || adapter.exportRunning
                onClicked: {
                    if (adapter.exportRunning)
                        adapter.CancelExport();
                    else
                        adapter.CancelDentalSegmentation();
                }
            }
            AppButton {
                text: bar.deviceName
                symbol: "cpu"
                hint: bar.supportsCuda ? qsTr("Switch between CPU and RTX (CUDA)") : ""
                enabled: bar.supportsCuda && !adapter.busy
                onClicked: bar.useGpu = !bar.useGpu
            }
        }
    }

    Vtk.SegmentationAdapter {
        id: adapter
        axialSlice: axial
        coronalSlice: coronal
        sagittalSlice: sagittal
        mainScene: scene
        onVolumeOpened: function (size) {
            root.dimensions = size;
            const [x, y, z] = size;
            root.showSlices(Math.floor(x / 2), Math.floor(y / 2), Math.floor(z / 2));
        }
        onToothFocused: (x, y, z) => root.showSlices(x, y, z)
        onToothEmpty: emptyToothHint.restart()
        onErrorOccurred: function (message) {
            errorDialog.message = message;
            errorDialog.open();
        }
    }
    FolderDialog {
        id: folder
        onAccepted: root.confirmReplacement(() => adapter.OpenDicom(folder.selectedFolder.toString(), true))
    }
    FileDialog {
        id: file
        nameFilters: [qsTr("DICOM files (*.dcm)"), qsTr("All files (*)")]
        onAccepted: root.confirmReplacement(() => adapter.OpenDicom(file.selectedFile.toString(), false))
    }
    FileDialog {
        id: saveFile
        title: qsTr("Save segmentation project")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "ctseg"
        nameFilters: [qsTr("CT segmentation projects (*.ctseg)")]
        onAccepted: adapter.SaveProject(selectedFile)
    }
    FileDialog {
        id: projectFile
        title: qsTr("Load project for the open CT")
        nameFilters: [qsTr("CT segmentation projects (*.ctseg)")]
        onAccepted: root.confirmReplacement(() => adapter.LoadProject(projectFile.selectedFile))
    }
    ExportDialog {
        id: exportDialog
        hasLabel: root.hasLabel
        activeName: root.activeLabelDetails.caption ?? ""
        onAccepted: {
            if (exportDialog.single)
                exportFile.open();
            else
                exportFolder.open();
        }
    }
    FileDialog {
        id: exportFile
        title: qsTr("Export active label")
        fileMode: FileDialog.SaveFile
        defaultSuffix: exportDialog.suffix
        nameFilters: [exportDialog.nameFilter]
        onAccepted: root.exportSegmentation(selectedFile)
    }
    FolderDialog {
        id: exportFolder
        title: qsTr("Choose a parent folder for the export")
        onAccepted: root.exportSegmentation(selectedFolder)
    }
    NoticeDialog {
        id: discardDialog
        property var pending
        title: qsTr("Unsaved segmentation")
        message: qsTr("Discard your changes? To keep them, cancel and choose Project → Save project.")
        acceptText: qsTr("Discard changes")
        onAccepted: {
            const action = pending;
            pending = null;
            action();
        }
        onRejected: pending = null
    }
    FileDialog {
        id: toothMaskFile
        nameFilters: [qsTr("NIfTI masks (*.nii.gz *.nii)")]
        onAccepted: importMaskDialog.open()
    }
    NoticeDialog {
        id: importMaskDialog
        title: qsTr("Import ToothSeg mask")
        message: qsTr("Importing replaces tooth labels, root canal layers and their edits. All other labels keep their voxels.")
        acceptText: qsTr("Import mask")
        onAccepted: adapter.ImportToothSegMask(toothMaskFile.selectedFile.toString())
    }
    readonly property string pythonNotice: Qt.platform.os === "osx" ? qsTr("Requires the optional ToothSeg Python environment and model weights.") : qsTr("The first run may install Python dependencies.")
    NoticeDialog {
        id: allStructuresDialog
        title: qsTr("Segment all structures")
        message: qsTr("Segment the jaws, mandibular canal, individual teeth, pulp and root canals on %1? A successful run replaces all labels and manual edits. Teeth without a usable canal prediction keep their tooth mask.").arg(bar.deviceName) + " " + root.pythonNotice
        acceptText: qsTr("Segment all")
        onAccepted: adapter.RunDentalSegmentation(bar.device, true)
    }
    NoticeDialog {
        id: toothSegDialog
        title: qsTr("Segment individual teeth")
        message: qsTr("Run ToothSeg on %1? This replaces tooth labels, root canal layers and their edits. Other labels keep their voxels.").arg(bar.deviceName) + " " + root.pythonNotice
        acceptText: qsTr("Segment teeth")
        onAccepted: adapter.RunToothSeg(bar.device)
    }
    NoticeDialog {
        id: teethAndPulpDialog
        title: qsTr("Segment teeth and root canals")
        message: qsTr("Run ToothSeg on %1, then find the pulp and canals in each detected tooth? This replaces tooth and canal layers and their edits. Other labels are preserved. Teeth without a usable canal prediction keep only their tooth mask.").arg(bar.deviceName)
        acceptText: qsTr("Segment all teeth")
        onAccepted: adapter.RunTeethAndPulp(bar.device)
    }
    NoticeDialog {
        id: pulpDialog
        title: qsTr("Segment root canals")
        message: qsTr("Run EndoPlanner on %1 for tooth class %2? The pulp chamber and canals share one editable layer. A successful run replaces any previous canal edits for this tooth. Review the result on the CT slices.").arg(bar.deviceName).arg(root.activeLabelDetails.toothClass ?? "")
        acceptText: qsTr("Segment canals")
        onAccepted: adapter.RunPulpSegmentation(bar.device)
    }
    NoticeDialog {
        id: replaceDialog
        title: qsTr("Segment whole CT")
        message: qsTr("Run segmentation on %1? A successful result replaces all labels and the current mask. Cancellation or failure preserves them.").arg(bar.deviceName)
        acceptText: qsTr("Segment CT")
        onAccepted: adapter.RunDentalSegmentation(bar.device)
    }
    NoticeDialog {
        id: errorDialog
        title: qsTr("Segmentation error")
        cancellable: false
    }
}
