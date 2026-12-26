import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page
    property var devices: coachman.pairedDevices()

    SilicaListView {
        anchors.fill: parent
        model: page.devices

        PullDownMenu {
            MenuItem {
                text: qsTr("Refresh")
                onClicked: page.devices = coachman.pairedDevices()
            }
        }

        header: Column {
            width: parent.width
            PageHeader { title: qsTr("Pick your car") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Pair the phone with the car in Bluetooth settings first. Coachman then asks the car to start wireless Android Auto.")
            }
        }

        delegate: ListItem {
            contentHeight: Theme.itemSizeMedium
            onClicked: {
                coachman.connectWireless(modelData.path)
                pageStack.pop()
            }
            Column {
                x: Theme.horizontalPageMargin
                anchors.verticalCenter: parent.verticalCenter
                Label { text: modelData.name || modelData.address }
                Label {
                    text: modelData.address + (modelData.connected ? qsTr(" · connected") : "")
                    font.pixelSize: Theme.fontSizeExtraSmall
                    color: Theme.secondaryColor
                }
            }
        }

        ViewPlaceholder {
            enabled: page.devices.length === 0
            text: qsTr("No paired devices")
            hintText: qsTr("Pair with your car in Settings → Bluetooth")
        }
    }
}
