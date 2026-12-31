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

            PageHeader { title: qsTr("Settings") }

            SectionHeader { text: qsTr("Phone certificate") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Cars only talk to phones that present a certificate they trust. The default downloads the Android Auto certificate the car already trusts; the self-signed options only work on older, lenient head units.")
            }
            ComboBox {
                label: qsTr("Phone certificate")
                currentIndex: coachman.certificateMode
                menu: ContextMenu {
                    MenuItem { text: qsTr("Unique certificate for this phone") }
                    MenuItem { text: qsTr("Shared Coachman certificate") }
                    MenuItem { text: qsTr("Use my own certificate files") }
                    MenuItem { text: qsTr("Android Auto certificate (recommended)") }
                }
                description: currentIndex === 3
                    ? qsTr("Downloads the Android Auto certificate the car trusts, and keeps it up to date. The one option likely to work on newer cars.")
                    : currentIndex === 1
                        ? qsTr("This self-signed certificate is shared by all Coachman installs and does not identify this phone.")
                        : currentIndex === 0
                            ? qsTr("A unique self-signed certificate is generated and kept on this phone.")
                            : qsTr("Choose the PEM certificate and matching private-key files below.")
                onCurrentIndexChanged: coachman.certificateMode = currentIndex
            }
            TextField {
                width: parent.width
                label: qsTr("Certificate (PEM)")
                text: coachman.certificatePath
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                visible: coachman.certificateMode === 2
                onActiveFocusChanged: if (!activeFocus) coachman.certificatePath = text
            }
            TextField {
                width: parent.width
                label: qsTr("Private key (PEM)")
                text: coachman.keyPath
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                visible: coachman.certificateMode === 2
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
                visible: coachman.certificateMode === 2
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Make test certificate")
                onClicked: coachman.generateTestCertificate()
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                visible: coachman.certificateMode === 3
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeExtraSmall
                text: coachman.androidAutoVersion.length > 0
                    ? qsTr("Installed version: %1").arg(coachman.androidAutoVersion)
                    : qsTr("No certificate downloaded yet.")
            }
            Button {
                visible: coachman.certificateMode === 3
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Check for update")
                onClicked: coachman.checkForCertificateUpdate()
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeExtraSmall
                visible: coachman.certificateMode === 2
                text: qsTr("Or load a certificate from a URL. A community certificate works on older head units; many newer cars require one the car already trusts.")
            }
            TextField {
                id: certUrlField
                width: parent.width
                visible: coachman.certificateMode === 2
                label: qsTr("Certificate URL")
                text: coachman.certUrl
                placeholderText: "https://…/cert.pem"
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                EnterKey.iconSource: "image://theme/icon-m-enter-next"
                EnterKey.onClicked: keyUrlField.focus = true
            }
            TextField {
                id: keyUrlField
                width: parent.width
                visible: coachman.certificateMode === 2
                label: qsTr("Private key URL (leave blank if the file above holds both)")
                text: coachman.keyUrl
                placeholderText: "https://…/key.pem"
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            }
            Button {
                visible: coachman.certificateMode === 2
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Download and use")
                enabled: certUrlField.text.length > 0
                onClicked: coachman.downloadCertificate(certUrlField.text, keyUrlField.text)
            }

            SectionHeader {
                text: qsTr("Wireless (Bluetooth)")
                visible: coachman.wirelessAvailable
            }
            TextSwitch {
                visible: coachman.wirelessAvailable
                text: qsTr("Connect to the car automatically")
                description: coachman.autoConnectDevice.length > 0
                    ? qsTr("Keeps trying to reach %1 whenever it is in range.").arg(coachman.autoConnectDevice)
                    : qsTr("Connect to a car once from the main screen; afterwards Coachman reaches it on its own.")
                checked: coachman.autoConnect
                automaticCheck: false
                onClicked: coachman.autoConnect = !coachman.autoConnect
            }

            SectionHeader { text: qsTr("Wired (USB)") }
            ComboBox {
                label: qsTr("Show up to the car as")
                currentIndex: coachman.usbSwitchMode ? 1 : 0
                menu: ContextMenu {
                    // Set from clicks only, so that opening this page cannot change the mode.
                    MenuItem { text: qsTr("Accessory right away"); onClicked: coachman.usbSwitchMode = false }
                    MenuItem { text: qsTr("Phone first, then switch"); onClicked: coachman.usbSwitchMode = true }
                }
                description: qsTr("Phone first is what Android phones do. If the car says nothing, Coachman tries the other by itself.")
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Check this phone's USB support")
                onClicked: {
                    coachman.checkUsbSupport()
                    pageStack.pop()
                }
            }

            SectionHeader { text: qsTr("Car screen") }
            TextSwitch {
                text: qsTr("Menu bar at the bottom")
                description: qsTr("Instead of on the left.")
                checked: coachman.menuAtBottom
                automaticCheck: false
                onClicked: coachman.menuAtBottom = !coachman.menuAtBottom
            }
            TextSwitch {
                text: qsTr("Map and music on the home screen")
                description: qsTr("Side by side. Off: a large clock and the music.")
                checked: coachman.mapOnHome
                automaticCheck: false
                onClicked: coachman.mapOnHome = !coachman.mapOnHome
            }
            ComboBox {
                visible: coachman.mapApps.length > 0
                label: qsTr("Maps on the car screen")
                description: qsTr("Use an Android app instead of Coachman's own map, search and directions.")
                currentIndex: {
                    if (!coachman.mapApp) return 0
                    for (var i = 0; i < coachman.mapApps.length; i++)
                        if (coachman.mapApps[i].package === coachman.mapApp) return i + 1
                    return 0
                }
                menu: ContextMenu {
                    MenuItem { text: qsTr("Coachman's own map"); onClicked: coachman.mapApp = "" }
                    Repeater {
                        model: coachman.mapApps
                        MenuItem { text: modelData.name; onClicked: coachman.mapApp = modelData.package }
                    }
                }
            }
            Slider {
                visible: coachman.mapApp !== ""
                width: parent.width
                label: qsTr("App size on the car screen")
                minimumValue: 100
                maximumValue: 220
                stepSize: 10
                value: coachman.appZoom
                valueText: Math.round(value) + " %"
                // apply on release (down -> up), so the car app rescales once, not during the drag
                onDownChanged: if (!down) coachman.appZoom = Math.round(value)
            }
            TextSwitch {
                text: qsTr("Clock and date on the home screen")
                checked: coachman.clockOnHome
                automaticCheck: false
                onClicked: coachman.clockOnHome = !coachman.clockOnHome
            }

            SectionHeader { text: qsTr("Sound") }
            TextSwitch {
                text: qsTr("Play music in the car")
                description: qsTr("While connected, music comes out of the car instead of the phone. Its loudness also follows the phone's own volume, so keep that up.")
                checked: coachman.carSound
                automaticCheck: false
                onClicked: coachman.carSound = !coachman.carSound
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Check sound without a car")
                onClicked: {
                    coachman.checkSound()
                    pageStack.pop()
                }
            }

            SectionHeader { text: qsTr("Map") }
            TextSwitch {
                text: qsTr("Spoken directions")
                description: qsTr("The voice is made on the phone; nothing is sent for it.")
                checked: navigator.voice
                automaticCheck: false
                onClicked: navigator.voice = !navigator.voice
            }
            TextSwitch {
                text: qsTr("Say street names")
                description: qsTr("Off: speak only the turn (“Turn left”), not the road it leads onto.")
                visible: navigator.voice
                checked: navigator.sayStreets
                automaticCheck: false
                onClicked: navigator.sayStreets = !navigator.sayStreets
            }
            BackgroundItem {
                height: Theme.itemSizeSmall
                Label {
                    x: Theme.horizontalPageMargin
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Voices")
                    color: parent.highlighted ? Theme.highlightColor : Theme.primaryColor
                }
                onClicked: pageStack.push(Qt.resolvedUrl("VoicesPage.qml"))
            }
            TextSwitch {
                text: qsTr("Search by voice with the car's microphone")
                description: qsTr("Off: with the phone's. Either way the app Speech Note (from OpenRepos) turns speech into text on the phone, offline.")
                checked: coachman.carMicrophone
                automaticCheck: false
                onClicked: coachman.carMicrophone = !coachman.carMicrophone
            }
            ComboBox {
                label: qsTr("Colours")
                currentIndex: navigator.colours
                menu: ContextMenu {
                    MenuItem { text: qsTr("By the sun"); onClicked: navigator.colours = 0 }
                    MenuItem { text: qsTr("Always light"); onClicked: navigator.colours = 1 }
                    MenuItem { text: qsTr("Always dark"); onClicked: navigator.colours = 2 }
                }
            }
            TextSwitch {
                text: qsTr("Avoid toll roads")
                description: qsTr("Plans the route around toll roads where possible; if no toll-free route is found, it routes normally.")
                checked: navigator.avoidTolls
                automaticCheck: false
                onClicked: navigator.avoidTolls = !navigator.avoidTolls
            }
            TextSwitch {
                text: qsTr("Choose from alternative routes")
                description: qsTr("Before a drive, offer a few routes to pick from on the car screen. Off: start the fastest one straight away.")
                checked: navigator.routeChoice
                automaticCheck: false
                onClicked: navigator.routeChoice = !navigator.routeChoice
            }
            TextSwitch {
                text: qsTr("Live traffic (experimental)")
                description: qsTr("Adjusts arrival times for current traffic. Reads Google Maps without an account; it may stop working if Google changes, and contacts Google only while navigating.")
                checked: navigator.traffic
                automaticCheck: false
                onClicked: navigator.traffic = !navigator.traffic
            }
            TextSwitch {
                text: qsTr("Speed-camera warnings")
                description: qsTr("A discreet badge and a soft chime when approaching a camera, from OpenStreetMap data. Coverage varies and may be incomplete. Warning about cameras while driving is illegal in some countries — check your local law; you are responsible for using this.")
                checked: navigator.cameras
                automaticCheck: false
                onClicked: navigator.cameras = !navigator.cameras
            }

            SectionHeader { text: qsTr("Last head unit") }
            DetailItem {
                label: qsTr("Certificate fingerprint")
                value: coachman.headUnitFingerprint.length ? coachman.headUnitFingerprint : qsTr("none yet")
            }
        }
        VerticalScrollDecorator {}
    }
}
