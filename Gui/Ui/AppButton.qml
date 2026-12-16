import QtQuick
import QtQuick.Controls.Basic
import "Theme.js" as Theme

Button {
    id: control

    property string symbol
    property string hint: display === Button.IconOnly ? text : ""
    property bool primary: false
    property bool hasMenu: false
    property bool destructive: false
    property bool selected: false
    readonly property color ink: !enabled ? Theme.disabled : primary ? "white" : destructive ? Theme.danger : selected ? Theme.bright : hovered ? Theme.text : Theme.secondary

    implicitHeight: 34
    horizontalPadding: display === Button.IconOnly ? 8 : 13
    rightPadding: hasMenu ? 32 : horizontalPadding
    spacing: 7
    font.weight: primary || selected ? Font.DemiBold : Font.Medium
    icon.source: Theme.icon(symbol)
    icon.width: 17
    icon.height: 17
    icon.color: ink
    palette.buttonText: ink
    palette.brightText: ink
    hoverEnabled: true
    ToolTip.visible: hovered && hint.length > 0
    ToolTip.delay: 450
    ToolTip.text: hint

    Image {
        visible: control.hasMenu
        anchors.right: parent.right
        anchors.rightMargin: 9
        anchors.verticalCenter: parent.verticalCenter
        source: control.hasMenu ? Theme.icon("down") : ""
        sourceSize: Qt.size(15, 15)
        opacity: enabled ? 1 : 0.45
    }

    background: Rectangle {
        radius: 6
        color: {
            if (!control.enabled)
                return control.primary ? Theme.raised : "transparent";
            if (control.primary)
                return control.down ? "#1057a6" : control.hovered ? "#1877de" : Theme.primary;
            if (control.down || control.selected)
                return Theme.selected;
            return control.hovered ? Theme.hover : "transparent";
        }
        border.width: control.visualFocus || control.selected ? 1 : 0
        border.color: control.visualFocus ? Theme.bright : "#315c87"
        Behavior on color {
            ColorAnimation { duration: 100 }
        }
    }
}
