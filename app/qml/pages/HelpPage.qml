// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page
    allowedOrientations: Orientation.All

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: col.height + Theme.paddingLarge

        Column {
            id: col
            width: page.width
            spacing: Theme.paddingMedium

            PageHeader { title: qsTr("Help") }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Coachman shows a home screen, a map with spoken turn-by-turn navigation, music controls and the phone on your car's Android Auto display. The call audio and the music play through the car; Coachman only draws the screen and drives the controls.")
            }

            SectionHeader { text: qsTr("Connect over USB") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Turn on Wired (USB) on the main screen, then plug the phone into the car's USB port. Confirm Android Auto on the car if it asks. Turn Wired off again to use the USB port with a computer. While it is on, USB file transfer and developer mode over USB are unavailable.")
            }

            SectionHeader { text: qsTr("Connect wirelessly") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("First pair the phone with the car in the phone's Bluetooth settings. Then tap Connect to car and pick it; the car starts wireless Android Auto and the phone joins its Wi-Fi. Your car must support wireless Android Auto. Turn on automatic connection in Settings to have Coachman reconnect on its own.")
            }

            SectionHeader { text: qsTr("If the car does not accept the phone") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Cars only talk to a phone with a certificate they trust. The default Android Auto certificate works on most newer cars; older head units may need one of the self-signed options in Settings → Phone certificate.")
            }

            SectionHeader { text: qsTr("Try it without a car") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("“Try the car screen here” shows the whole car UI on the phone, voice included. “Connect to test head unit” connects to the coachman-fakehu tool running on a computer on the same Wi-Fi.")
            }

            SectionHeader { text: qsTr("On the car screen") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("The menu has Home, Maps, Music and Phone. The screen is touch, and the steering-wheel media and voice keys work too.")
            }

            SectionHeader { text: qsTr("Maps and navigation") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Say where to go or tap a category or a recent place; before a drive you can pick from a few routes. On the way you get spoken turns, lanes, exits, the speed limit and arrival time. Live traffic and speed-camera warnings are optional in Settings. Set Home and Work on the phone's Maps page. The keyboard only works while the car stands still — use the microphone instead.")
            }

            SectionHeader { text: qsTr("Music") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("The car controls your phone's music player and the music plays through the car's speakers. Keep the phone's own media volume up; the car sets the loudness too.")
            }

            SectionHeader { text: qsTr("Phone") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("The Phone page lists your favourites and all contacts; tap a contact to select it, then tap Call — tapping never dials on its own. You can also dial on the keypad or search by name. Incoming and active calls take over the car screen (answer, decline, mute, hang up); the call audio goes through the car's Bluetooth hands-free, so the phone must be paired with the car.")
            }

            SectionHeader { text: qsTr("Voice") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Tap the microphone on the map, or press the voice button on the wheel, and say a place or “take me home”. Spoken directions use a built-in English voice; download a clearer neural voice for your language in Settings → Voices.")
            }
        }
        VerticalScrollDecorator {}
    }
}
