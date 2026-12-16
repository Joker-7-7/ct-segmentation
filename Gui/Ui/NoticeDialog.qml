import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import "Theme.js" as Theme

Dialog {
    id: dialog

    property string message
    property string acceptText: qsTr("OK")
    property bool cancellable: true
    property bool acceptEnabled: true
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: 450
    modal: true
    padding: 22
    closePolicy: Popup.CloseOnEscape
    background: Rectangle {
        color: Theme.panel
        radius: 12
        border.color: Theme.line
    }
    header: Label {
        text: dialog.title
        font.pixelSize: 18
        font.weight: Font.DemiBold
        padding: 22
        bottomPadding: 0
    }
    contentItem: Flickable {
        implicitHeight: Math.min(360, body.implicitHeight)
        contentHeight: body.implicitHeight
        contentWidth: width
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        ScrollBar.vertical: ScrollBar {}
        Label {
            id: body
            width: dialog.availableWidth - 10
            text: dialog.message
            textFormat: Text.PlainText
            color: Theme.secondary
            wrapMode: Text.Wrap
            lineHeight: 1.2
        }
    }
    footer: RowLayout {
        spacing: 6
        Item { Layout.fillWidth: true }
        AppButton {
            text: qsTr("Cancel")
            visible: dialog.cancellable
            onClicked: dialog.reject()
        }
        AppButton {
            text: dialog.acceptText
            enabled: dialog.acceptEnabled
            primary: true
            Layout.bottomMargin: 16
            Layout.topMargin: 16
            Layout.rightMargin: 20
            onClicked: dialog.accept()
        }
    }
}
