import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page
    property var log

    SilicaListView {
        id: list
        anchors.fill: parent
        model: page.log

        PullDownMenu {
            MenuItem {
                text: "Settings"
                onClicked: pageStack.push(Qt.resolvedUrl("SettingsPage.qml"))
            }
            MenuItem {
                text: "Connect to test head unit"
                onClicked: pageStack.push(Qt.resolvedUrl("DirectConnectDialog.qml"))
            }
            MenuItem {
                text: coachman.busy || coachman.streaming ? "Stop" : "Connect to car"
                onClicked: {
                    if (coachman.busy || coachman.streaming)
                        coachman.stop()
                    else
                        pageStack.push(Qt.resolvedUrl("CarPickerPage.qml"))
                }
            }
        }

        header: Column {
            width: list.width
            spacing: Theme.paddingMedium

            PageHeader { title: "Coachman" }

            Row {
                x: Theme.horizontalPageMargin
                spacing: Theme.paddingMedium
                BusyIndicator {
                    size: BusyIndicatorSize.Small
                    running: coachman.busy
                    visible: running
                    anchors.verticalCenter: parent.verticalCenter
                }
                Label {
                    text: coachman.status
                    color: Theme.highlightColor
                    font.pixelSize: Theme.fontSizeLarge
                    wrapMode: Text.Wrap
                    width: page.width - 2 * Theme.horizontalPageMargin - (coachman.busy ? Theme.itemSizeSmall : 0)
                }
            }

            TextSwitch {
                text: "Wired (USB)"
                description: coachman.wiredEnabled
                             ? (coachman.wiredDetail.length ? coachman.wiredDetail : "Starting…")
                             : "Plug into the car's USB port. Turn this off to use USB with a computer again."
                checked: coachman.wiredEnabled
                automaticCheck: false
                busy: coachman.wiredEnabled && coachman.wiredState === "off"
                onClicked: coachman.wiredEnabled = !coachman.wiredEnabled
            }

            DetailItem {
                label: "Head unit"
                value: coachman.headUnit
                visible: coachman.headUnit.length > 0
            }
            DetailItem {
                label: "Last touch on car screen"
                value: coachman.lastTouch
                visible: coachman.lastTouch.length > 0
            }

            // Shown when the phone could not join the car's Wi-Fi by itself.
            Column {
                width: parent.width
                visible: coachman.wifiSsid.length > 0 && !coachman.busy && !coachman.streaming
                spacing: Theme.paddingSmall
                SectionHeader { text: "Car Wi-Fi" }
                DetailItem { label: "Network"; value: coachman.wifiSsid }
                DetailItem { label: "Key"; value: coachman.wifiKey }
                Button {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "I've joined it — Continue"
                    onClicked: coachman.continueAfterManualWifi()
                }
            }

            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !coachman.busy && !coachman.streaming
                text: "Connect to car"
                onClicked: pageStack.push(Qt.resolvedUrl("CarPickerPage.qml"))
            }

            SectionHeader { text: "Log" }
        }

        delegate: Label {
            x: Theme.horizontalPageMargin
            width: list.width - 2 * Theme.horizontalPageMargin
            text: model.line
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.secondaryColor
        }

        VerticalScrollDecorator {}
    }
}
