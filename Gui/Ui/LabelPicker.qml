pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Vtk 1.0 as Vtk
import "Theme.js" as Theme

NoticeDialog {
    id: root
    required property Vtk.LabelListModel labels
    property color selectedColor: "#fd0007"

    title: qsTr("Add or select a label")
    acceptText: visible && labels.containsColor(selectedColor) ? qsTr("Select label") : qsTr("Add label")
    width: 364
    contentItem: ColumnLayout {
        spacing: 14
        GridLayout {
            columns: 10
            columnSpacing: 4
            rowSpacing: 4
            Repeater {
                model: root.labels.palette
                AbstractButton {
                    id: swatch
                    required property color modelData
                    implicitWidth: 28
                    implicitHeight: 28
                    hoverEnabled: true
                    Accessible.name: modelData.toString()
                    onClicked: root.selectedColor = modelData
                    background: Rectangle {
                        radius: 5
                        color: swatch.modelData
                        border.width: root.selectedColor === swatch.modelData ? 3 : 1
                        border.color: root.selectedColor === swatch.modelData ? Theme.accent : swatch.hovered || swatch.visualFocus ? "white" : Theme.line
                        Rectangle {
                            anchors.centerIn: parent
                            width: 6
                            height: 6
                            radius: 3
                            visible: root.visible && root.labels.containsColor(swatch.modelData)
                            color: swatch.modelData.hslLightness > 0.5 ? "black" : "white"
                        }
                    }
                }
            }
        }
        Label {
            text: qsTr("Dots mark colors already assigned to labels.")
            color: Theme.secondary
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
    }
    onAccepted: labels.add(selectedColor)
}
