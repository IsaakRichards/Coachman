import QtQuick 2.0
import Sailfish.Silica 1.0

Dialog {
    id: dialog
    canAccept: host.text.length > 0 && parseInt(port.text) > 0

    // Number keypads may offer no period: a space, comma or star does as well.
    onAccepted: coachman.connectDirect(host.text.trim().replace(/[\s,*]+/g, "."), parseInt(port.text))

    Column {
        width: parent.width
        DialogHeader { acceptText: qsTr("Connect") }
        Label {
            x: Theme.horizontalPageMargin
            width: parent.width - 2 * Theme.horizontalPageMargin
            wrapMode: Text.Wrap
            color: Theme.secondaryHighlightColor
            font.pixelSize: Theme.fontSizeSmall
            text: qsTr("Run coachman-fakehu on a computer on the same Wi-Fi, then enter its address. Skips Bluetooth and the car.")
        }
        TextField {
            id: host
            width: parent.width
            label: qsTr("Computer's IP address")
            placeholderText: "192.168.1.20"
            Component.onCompleted: text = coachman.testHost // the last one; typing stays free
            inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            EnterKey.iconSource: "image://theme/icon-m-enter-next"
            EnterKey.onClicked: port.focus = true
        }
        TextField {
            id: port
            width: parent.width
            label: qsTr("Port")
            Component.onCompleted: text = coachman.testPort
            inputMethodHints: Qt.ImhDigitsOnly
        }
    }
}
