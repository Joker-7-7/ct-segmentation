import QtQuick
import QtQuick.Controls.Basic
import "Theme.js" as Theme

Slider {
    id: control

    property color tint: Theme.accent
    stepSize: 1
    snapMode: Slider.SnapAlways
    implicitHeight: 22
    horizontalPadding: 6
    hoverEnabled: true
    background: Rectangle {
        x: control.leftPadding
        y: Math.round((control.height - height) / 2)
        width: control.availableWidth
        height: 3
        radius: 2
        color: Theme.line
        Rectangle {
            width: control.visualPosition * parent.width
            height: parent.height
            radius: parent.radius
            color: control.enabled ? control.tint : Theme.disabled
        }
    }
    handle: Rectangle {
        width: control.hovered || control.pressed ? 14 : 11
        height: width
        radius: width / 2
        x: control.leftPadding + control.visualPosition * control.availableWidth - width / 2
        y: (control.height - height) / 2
        color: control.enabled ? control.tint : Theme.disabled
        border.width: control.visualFocus ? 2 : 0
        border.color: Theme.text
    }
}
