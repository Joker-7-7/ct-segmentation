pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import "Theme.js" as Theme

NoticeDialog {
    id: root

    required property bool hasLabel
    required property string activeName
    readonly property string suffix: format.currentValue ?? "nii.gz"
    readonly property string nameFilter: format.currentText
    readonly property string scope: selection.currentValue ?? "active"
    readonly property bool single: scope === "active"
    readonly property bool nifti: suffix === "nii.gz" || suffix === "nii"

    title: qsTr("Export segmentation")
    acceptText: single ? qsTr("Choose file…") : qsTr("Choose folder…")
    acceptEnabled: !single || hasLabel
    onAboutToShow: {
        if (single && !hasLabel)
            selection.currentIndex = 1;
    }
    contentItem: ColumnLayout {
        spacing: 8
        Label {
            id: formatTitle
            text: qsTr("Format")
            color: Theme.secondary
        }
        ComboBox {
            id: format
            Layout.fillWidth: true
            Accessible.name: formatTitle.text
            textRole: "title"
            valueRole: "suffix"
            model: [
                {
                    title: qsTr("NIfTI mask (*.nii.gz)"),
                    suffix: "nii.gz"
                },
                {
                    title: qsTr("NIfTI mask (*.nii)"),
                    suffix: "nii"
                },
                {
                    title: qsTr("STL surface (*.stl)"),
                    suffix: "stl"
                },
                {
                    title: qsTr("PLY surface with color (*.ply)"),
                    suffix: "ply"
                }
            ]
        }
        Label {
            id: selectionTitle
            Layout.topMargin: 8
            text: qsTr("Labels")
            color: Theme.secondary
        }
        ComboBox {
            id: selection
            Layout.fillWidth: true
            Accessible.name: selectionTitle.text
            textRole: "title"
            valueRole: "scope"
            model: [
                {
                    title: qsTr("Active label"),
                    scope: "active"
                },
                {
                    title: qsTr("Visible labels"),
                    scope: "visible"
                },
                {
                    title: qsTr("All labels, including hidden"),
                    scope: "all"
                }
            ]
        }
        Label {
            visible: root.single
            Layout.fillWidth: true
            text: root.hasLabel ? root.activeName : qsTr("No label selected")
            textFormat: Text.PlainText
            color: root.hasLabel ? Theme.bright : Theme.danger
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            Layout.topMargin: 8
            color: Theme.secondary
            wrapMode: Text.WordWrap
            text: {
                if (!root.nifti)
                    return qsTr("One surface per label in DICOM patient coordinates (LPS, mm).");
                if (root.single)
                    return qsTr("A binary mask (0 or 1) on the full CT grid.");
                return qsTr("One mask with label IDs on the full CT grid. Each root canal layer gets a separate binary mask to preserve overlap with teeth.");
            }
        }
        Label {
            visible: !root.single
            Layout.fillWidth: true
            color: Theme.secondary
            wrapMode: Text.WordWrap
            text: qsTr("Creates a new subfolder with labels.json. Empty labels are skipped.")
        }
    }
}
