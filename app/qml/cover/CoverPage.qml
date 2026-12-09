import QtQuick 2.0
import Sailfish.Silica 1.0

CoverBackground {
    Column {
        anchors.centerIn: parent
        width: parent.width - 2 * Theme.paddingLarge
        spacing: Theme.paddingMedium
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: "Coachman"
            color: Theme.highlightColor
        }
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            text: coachman.status
            font.pixelSize: Theme.fontSizeSmall
        }
    }

    CoverActionList {
        enabled: coachman.busy || coachman.streaming
        CoverAction {
            iconSource: "image://theme/icon-cover-cancel"
            onTriggered: coachman.stop()
        }
    }
}
