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
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                text: coachman.certificateInfo
                color: coachman.certificateValid ? Theme.highlightColor : Theme.errorColor
                font.pixelSize: Theme.fontSizeSmall
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: "Make test certificate"
                onClicked: coachman.generateTestCertificate()
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeExtraSmall
                text: "Or load a certificate from a URL. A community certificate works on older head units; most cars from about 2020 on reject it and need one the car already trusts."
            }
            TextField {
                id: certUrlField
                width: parent.width
                label: "Certificate URL"
                text: coachman.certUrl
                placeholderText: "https://…/cert.pem"
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                EnterKey.iconSource: "image://theme/icon-m-enter-next"
                EnterKey.onClicked: keyUrlField.focus = true
            }
            TextField {
                id: keyUrlField
                width: parent.width
                label: "Private key URL (leave blank if the file above holds both)"
                text: coachman.keyUrl
                placeholderText: "https://…/key.pem"
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: "Download and use"
                enabled: certUrlField.text.length > 0
                onClicked: coachman.downloadCertificate(certUrlField.text, keyUrlField.text)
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
