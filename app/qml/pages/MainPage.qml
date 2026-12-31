import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page
    property var log

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: content.height + Theme.paddingLarge

        PullDownMenu {
            MenuItem {
                text: qsTr("About")
                onClicked: pageStack.push(Qt.resolvedUrl("AboutPage.qml"))
            }
            MenuItem {
                text: qsTr("Help")
                onClicked: pageStack.push(Qt.resolvedUrl("HelpPage.qml"))
            }
            MenuItem {
                text: qsTr("Settings")
                onClicked: pageStack.push(Qt.resolvedUrl("SettingsPage.qml"))
            }
            MenuItem {
                text: qsTr("Diagnostics")
                onClicked: pageStack.push(Qt.resolvedUrl("DiagnosticsPage.qml"), { log: page.log })
            }
        }

        Column {
            id: content
            width: parent.width
            spacing: Theme.paddingLarge

            PageHeader { title: "Coachman" }

            // --- Hero: the status is the main thing on the screen ---
            Column {
                width: parent.width
                spacing: Theme.paddingMedium

                Label {
                    x: Theme.horizontalPageMargin
                    width: parent.width - 2 * Theme.horizontalPageMargin
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: coachman.status
                    font.pixelSize: Theme.fontSizeExtraLarge
                    color: coachman.streaming ? Theme.highlightColor : Theme.primaryColor
                }
                BusyIndicator {
                    anchors.horizontalCenter: parent.horizontalCenter
                    size: BusyIndicatorSize.Medium
                    running: coachman.busy
                    visible: running
                }
                Button {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: coachman.busy || coachman.streaming
                    text: qsTr("Stop")
                    onClicked: coachman.stop()
                }
            }

            // --- Two tiles: how to connect ---
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                width: parent.width - 2 * Theme.horizontalPageMargin
                spacing: Theme.paddingMedium
                property real tileW: coachman.wirelessAvailable ? (width - Theme.paddingMedium) / 2 : width

                BackgroundItem {
                    id: wireless
                    visible: coachman.wirelessAvailable
                    width: parent.tileW
                    height: Theme.itemSizeHuge
                    onClicked: (coachman.busy || coachman.streaming)
                               ? coachman.stop()
                               : pageStack.push(Qt.resolvedUrl("CarPickerPage.qml"))
                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: Theme.paddingSmall
                        radius: Theme.paddingMedium
                        color: Theme.rgba(wireless.highlighted ? Theme.highlightBackgroundColor
                                                               : Theme.secondaryHighlightColor, 0.18)
                    }
                    Column {
                        anchors.centerIn: parent
                        width: parent.width
                        spacing: Theme.paddingSmall
                        Label {
                            width: parent.width; horizontalAlignment: Text.AlignHCenter
                            text: qsTr("Wireless"); font.pixelSize: Theme.fontSizeLarge
                            color: wireless.highlighted ? Theme.highlightColor : Theme.primaryColor
                        }
                        Label {
                            width: parent.width; horizontalAlignment: Text.AlignHCenter
                            font.pixelSize: Theme.fontSizeSmall; color: Theme.secondaryColor
                            text: coachman.streaming ? qsTr("Connected")
                                  : coachman.busy ? qsTr("Connecting…") : qsTr("Connect")
                        }
                    }
                }

                BackgroundItem {
                    id: usb
                    width: parent.tileW
                    height: Theme.itemSizeHuge
                    onClicked: coachman.wiredState === "stopped"
                               ? coachman.resumeWired()
                               : (coachman.wiredEnabled = !coachman.wiredEnabled)
                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: Theme.paddingSmall
                        radius: Theme.paddingMedium
                        color: Theme.rgba(usb.highlighted ? Theme.highlightBackgroundColor
                                          : coachman.wiredEnabled ? Theme.highlightColor
                                                                  : Theme.secondaryHighlightColor,
                                          usb.highlighted || coachman.wiredEnabled ? 0.18 : 0.18)
                    }
                    Column {
                        anchors.centerIn: parent
                        width: parent.width
                        spacing: Theme.paddingSmall
                        Label {
                            width: parent.width; horizontalAlignment: Text.AlignHCenter
                            text: qsTr("USB cable"); font.pixelSize: Theme.fontSizeLarge
                            color: usb.highlighted ? Theme.highlightColor : Theme.primaryColor
                        }
                        Label {
                            width: parent.width; horizontalAlignment: Text.AlignHCenter
                            font.pixelSize: Theme.fontSizeSmall; color: Theme.secondaryColor
                            text: coachman.wiredState === "stopped" ? qsTr("Connect")
                                  : coachman.wiredEnabled ? qsTr("On") : qsTr("Off")
                        }
                    }
                }
            }

            // Shown only when the phone could not join the car's Wi-Fi by itself.
            Column {
                width: parent.width
                visible: coachman.wifiSsid.length > 0 && !coachman.busy && !coachman.streaming
                spacing: Theme.paddingSmall
                SectionHeader { text: qsTr("Car Wi-Fi") }
                DetailItem { label: qsTr("Network"); value: coachman.wifiSsid }
                DetailItem { label: qsTr("Key"); value: coachman.wifiKey }
                Button {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: qsTr("I've joined it — Continue")
                    onClicked: coachman.continueAfterManualWifi()
                }
            }

            // --- Quick actions ---
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: Theme.paddingMedium
                Button {
                    text: qsTr("Maps")
                    onClicked: pageStack.push(Qt.resolvedUrl("MapsPage.qml"))
                }
                Button {
                    text: qsTr("Preview")
                    onClicked: pageStack.push(Qt.resolvedUrl("PreviewPage.qml"))
                }
            }
        }

        VerticalScrollDecorator {}
    }
}
