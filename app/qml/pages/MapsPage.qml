import QtQuick 2.0
import Sailfish.Silica 1.0

// Search for a place and start driving there; the map itself is on the car's screen.
Page {
    id: page

    Component.onCompleted: coachman.setMapPageOpen(true)
    Component.onDestruction: coachman.setMapPageOpen(false)

    property bool showResults: searchField.text.length > 1

    Timer {
        id: delay
        interval: 700
        onTriggered: navigator.search(searchField.text, false)
    }

    SilicaListView {
        id: list
        anchors.fill: parent
        currentIndex: -1 // keeps the keyboard's focus in the search field
        model: page.showResults ? navigator.results : navigator.places

        PullDownMenu {
            MenuItem {
                text: navigator.demo ? qsTr("Turn demo drive off") : qsTr("Turn demo drive on")
                onClicked: navigator.demo = !navigator.demo
            }
            MenuItem {
                text: qsTr("End route")
                visible: navigator.destination.length > 0
                onClicked: navigator.stop()
            }
        }

        header: Item {
            width: list.width
            height: top.height
            Column {
                id: top
                width: parent.width
                PageHeader {
                    title: qsTr("Maps")
                    description: navigator.hasFix ? "" : qsTr("Waiting for GPS")
                }
                Label {
                    x: Theme.horizontalPageMargin
                    width: parent.width - 2 * Theme.horizontalPageMargin
                    visible: text.length > 0
                    wrapMode: Text.Wrap
                    color: Theme.highlightColor
                    text: navigator.message.length ? navigator.message
                                                   : navigator.navigating ? qsTr("Driving to %1").arg(navigator.destination) : ""
                }
                Label {
                    x: Theme.horizontalPageMargin
                    width: parent.width - 2 * Theme.horizontalPageMargin
                    visible: navigator.demo
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.fontSizeSmall
                    color: Theme.secondaryHighlightColor
                    text: qsTr("Demo drive: the map follows the route by itself, without the car moving.")
                }
                Item { width: 1; height: searchField.height } // the field lies here
            }
        }

        delegate: ListItem {
            id: item
            property var place: modelData
            contentHeight: Theme.itemSizeMedium
            onClicked: {
                navigator.go(place)
                searchField.text = ""
                searchField.focus = false
            }
            menu: ContextMenu {
                MenuItem { text: qsTr("Save as Home"); onClicked: navigator.save("home", item.place) }
                MenuItem { text: qsTr("Save as Work"); onClicked: navigator.save("work", item.place) }
                MenuItem {
                    text: qsTr("Forget")
                    visible: !page.showResults
                    onClicked: navigator.forget(item.place)
                }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                Label {
                    width: parent.width
                    truncationMode: TruncationMode.Fade
                    color: item.highlighted ? Theme.highlightColor : Theme.primaryColor
                    text: (item.place.kind === "home" ? qsTr("Home: ") : item.place.kind === "work" ? qsTr("Work: ") : "") + item.place.name
                }
                Label {
                    width: parent.width
                    truncationMode: TruncationMode.Fade
                    font.pixelSize: Theme.fontSizeExtraSmall
                    color: Theme.secondaryColor
                    text: (item.place.distance ? item.place.distance + "  " : "") + (item.place.detail || "")
                }
            }
        }

        ViewPlaceholder {
            enabled: list.count === 0 && !navigator.searching
            text: page.showResults ? navigator.searchMessage : qsTr("Where to?")
            hintText: page.showResults ? "" : qsTr("Search for a place. Hold one to save it as Home or Work.")
        }
        BusyIndicator {
            anchors.centerIn: parent
            running: navigator.searching && list.count === 0
        }
        VerticalScrollDecorator {}

        SearchField {
            id: searchField
            parent: list.contentItem
            // A header is made anew when the list changes, and would lose the focus.
            y: list.headerItem ? list.headerItem.y + list.headerItem.height - height : 0
            width: list.width
            placeholderText: qsTr("Place or address")
            inputMethodHints: Qt.ImhNoPredictiveText
            onTextChanged: text.length > 1 ? delay.restart() : navigator.search("")
            EnterKey.iconSource: "image://theme/icon-m-search"
            EnterKey.onClicked: {
                delay.stop()
                navigator.search(text)
                focus = false
            }
        }
    }
}
