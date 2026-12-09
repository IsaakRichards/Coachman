import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height

        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingMedium

            PageHeader { title: "Settings" }

            SectionHeader { text: "Phone certificate" }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeSmall
                text: "Cars only talk to phones that present a certificate they trust. Coachman ships none. Point it at your own certificate and key (PEM files), or make a test one for the test head unit."
            }
            TextField {
                width: parent.width
                label: "Certificate (PEM)"
                text: coachman.certificatePath
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                onActiveFocusChanged: if (!activeFocus) coachman.certificatePath = text
            }
            TextField {
                width: parent.width
                label: "Private key (PEM)"
                text: coachman.keyPath
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                onActiveFocusChanged: if (!activeFocus) coachman.keyPath = text
            }
            Label {
                x: Theme.horizontalPageMargin
                text: coachman.haveCertificate ? "Certificate and key found" : "Files not found"
                color: coachman.haveCertificate ? Theme.highlightColor : Theme.errorColor
                font.pixelSize: Theme.fontSizeSmall
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: "Make test certificate"
                onClicked: coachman.generateTestCertificate()
            }

            SectionHeader { text: "Wired (USB)" }
            ComboBox {
                label: "Show up to the car as"
                currentIndex: coachman.usbSwitchMode ? 1 : 0
                menu: ContextMenu {
                    MenuItem { text: "Accessory right away" }
                    MenuItem { text: "Phone first, then switch" }
                }
                description: "Try the other one if the car does not react when you plug in."
                onCurrentIndexChanged: coachman.usbSwitchMode = currentIndex === 1
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: "Check this phone's USB support"
                onClicked: {
                    coachman.checkUsbSupport()
                    pageStack.pop()
                }
            }

            SectionHeader { text: "Last head unit" }
            DetailItem {
                label: "Certificate fingerprint"
                value: coachman.headUnitFingerprint.length ? coachman.headUnitFingerprint : "none yet"
            }
        }
        VerticalScrollDecorator {}
    }
}
