import QtQuick 2.0
import Sailfish.Silica 1.0
import harbour.coachman 1.0

// What the car would show, to try without one. Best with the phone on its side.
Page {
    id: page
    allowedOrientations: Orientation.All
    backNavigation: !preview.active || !isLandscape

    Component.onCompleted: coachman.setPreview(true)
    Component.onDestruction: coachman.setPreview(false)

    ScreenPreview {
        id: preview
        anchors.centerIn: parent
        width: parent.width
        height: Math.min(parent.height, width * 0.6)
        active: !coachman.streaming && page.status !== PageStatus.Inactive
    }

    Label {
        anchors {
            bottom: preview.top
            bottomMargin: Theme.paddingLarge
            horizontalCenter: parent.horizontalCenter
        }
        width: parent.width - 2 * Theme.horizontalPageMargin
        visible: page.isPortrait
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: Theme.secondaryHighlightColor
        font.pixelSize: Theme.fontSizeSmall
        text: coachman.streaming ? qsTr("The car shows this now.") : qsTr("The car's screen. Touch it, or turn the phone for a larger one.")
    }

    TextSwitch {
        anchors {
            top: preview.bottom
            topMargin: Theme.paddingLarge
        }
        visible: page.isPortrait
        text: qsTr("Demo drive")
        description: qsTr("Follows a route by itself, with the voice, while you stand still.")
        checked: navigator.demo
        automaticCheck: false
        onClicked: navigator.demo = !navigator.demo
    }
}
