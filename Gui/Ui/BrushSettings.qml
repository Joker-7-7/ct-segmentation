import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Vtk 1.0 as Vtk
import "Theme.js" as Theme

ColumnLayout {
    id: root
    required property Vtk.SegmentationAdapter segmentation

    spacing: 8
    RowLayout {
        Label {
            text: root.segmentation.tool === 2 ? qsTr("Eraser") : qsTr("Brush")
            font.pixelSize: 15
            font.weight: Font.DemiBold
            Layout.fillWidth: true
        }
        Image {
            source: Theme.icon("tune")
            sourceSize: Qt.size(17, 17)
        }
    }
    RowLayout {
        Label {
            text: qsTr("Shape")
            color: Theme.secondary
            Layout.fillWidth: true
        }
        ComboBox {
            id: shape
            Accessible.name: qsTr("Brush shape")
            Layout.preferredWidth: 158
            implicitHeight: 32
            model: [qsTr("Circle"), qsTr("Square"), qsTr("Adaptive 2D"), qsTr("Sphere"), qsTr("Cube"), qsTr("Adaptive 3D")]
            currentIndex: root.segmentation.brushShape
            onActivated: root.segmentation.brushShape = currentIndex
            indicator: Image {
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: 8
                source: Theme.icon("down")
                sourceSize: Qt.size(16, 16)
            }
            background: Rectangle {
                radius: 5
                color: Theme.field
                border.color: shape.visualFocus || shape.hovered ? Theme.accent : Theme.line
            }
        }
    }
    RowLayout {
        spacing: 8
        Label {
            text: qsTr("Radius")
            color: Theme.secondary
        }
        TrackSlider {
            Layout.fillWidth: true
            Accessible.name: qsTr("Brush radius in voxels")
            from: radius.from
            to: radius.to
            value: root.segmentation.brushRadius
            onMoved: root.segmentation.brushRadius = Math.round(value)
        }
        SpinBox {
            id: radius
            Accessible.name: qsTr("Brush radius in voxels")
            Layout.preferredWidth: 90
            implicitHeight: 30
            leftPadding: 26
            rightPadding: 26
            topPadding: 2
            bottomPadding: 2
            from: 1
            to: 32
            editable: true
            value: root.segmentation.brushRadius
            onValueModified: root.segmentation.brushRadius = value
            background: Rectangle {
                color: Theme.field
                border.color: radius.activeFocus ? Theme.accent : Theme.line
                radius: 5
            }
            down.indicator: Label {
                width: 26
                height: parent.height
                text: "−"
                color: radius.down.hovered ? Theme.bright : Theme.secondary
                font.pixelSize: 17
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            up.indicator: Label {
                x: parent.width - width
                width: 26
                height: parent.height
                text: "+"
                color: radius.up.hovered ? Theme.bright : Theme.secondary
                font.pixelSize: 17
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
        }
        Label {
            text: qsTr("vox")
            color: Theme.muted
            font.pixelSize: 12
        }
    }
}
