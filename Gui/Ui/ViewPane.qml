import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import "Theme.js" as Theme

Rectangle {
    id: root

    default property alias content: canvas.data
    required property string title
    required property color tint
    required property bool expanded
    property int slices: 0
    property alias slice: slider.value
    signal sliceMoved(int value)
    signal toggleExpanded

    color: "#000000"
    clip: true
    Item {
        id: canvas
        anchors.fill: parent
        anchors.topMargin: root.slices > 0 ? 26 : 0
        anchors.bottomMargin: root.slices > 0 ? 22 : 0
    }
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.leftMargin: 8
        anchors.topMargin: 3
        color: "#cf0a1422"
        radius: 5
        width: caption.implicitWidth + 18
        height: 22
        Row {
            id: caption
            anchors.centerIn: parent
            spacing: 7
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 3
                height: 13
                radius: 1
                color: root.tint
            }
            Label {
                text: root.title
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            Label {
                visible: root.slices > 0
                text: (Math.round(slider.value) + 1) + " / " + root.slices
                color: Theme.secondary
                font.pixelSize: 12
            }
        }
    }
    AppButton {
        anchors.right: parent.right
        anchors.top: root.slices > 0 ? parent.top : undefined
        anchors.bottom: root.slices > 0 ? undefined : parent.bottom
        anchors.rightMargin: 4
        anchors.bottomMargin: 5
        implicitHeight: 26
        symbol: root.expanded ? "restore" : "expand"
        text: root.expanded ? qsTr("Restore layout") : qsTr("Expand %1").arg(root.title)
        display: Button.IconOnly
        onClicked: root.toggleExpanded()
    }
    TrackSlider {
        id: slider
        visible: root.slices > 0
        enabled: root.slices > 1
        Accessible.name: qsTr("%1 slice").arg(root.title)
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 7
        anchors.rightMargin: 7
        tint: root.tint
        from: 0
        to: Math.max(0, root.slices - 1)
        onMoved: root.sliceMoved(Math.round(value))
    }
}
