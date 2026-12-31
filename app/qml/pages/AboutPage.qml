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

            PageHeader { title: qsTr("About") }

            Label {
                x: Theme.horizontalPageMargin
                text: "Coachman"
                font.pixelSize: Theme.fontSizeExtraLarge
                color: Theme.highlightColor
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryColor
                text: qsTr("Android Auto for Sailfish OS")
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Coachman puts a Sailfish phone on a car's Android Auto screen. It speaks the Android Auto protocol to the head unit directly, the way the phone side of Android Auto does, with no Google software involved — it shows its own home screen, map, music controls and phone, not apps from the phone.")
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: qsTr("This is a localized version with spoken navigation in more languages, based on the original Coachman by IsaakRichards.")
            }

            SectionHeader { text: qsTr("License") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("GPL-3.0-or-later. Free software — the source is available and may be shared and modified under the same license.")
            }

            SectionHeader { text: qsTr("Credits") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: qsTr("Maps © OpenStreetMap contributors; tiles from OpenFreeMap. Routing by OSRM and Valhalla (FOSSGIS), search by Photon and Nominatim. Voices: Flite (English) and Piper neural voices. Protocol knowledge from the aasdk, aa-proxy-rs and AARE projects; no code is copied from them.")
            }

            SectionHeader { text: qsTr("Trademarks") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: qsTr("Not affiliated with Google. Android Auto is a trademark of Google LLC.")
            }
        }
        VerticalScrollDecorator {}
    }
}
