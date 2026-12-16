import QtQuick
import QtQuick.Controls.Basic
import "Theme.js" as Theme

Menu {
    y: parent.height + 5
    width: 246
    padding: 5
    margins: 8
    background: Rectangle {
        radius: 8
        color: Theme.raised
        border.color: Theme.line
    }
}
