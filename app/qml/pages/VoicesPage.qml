import QtQuick 2.0
import Sailfish.Silica 1.0

// Download the neural voices here instead of shipping them with the app.
Page {
    id: page
    allowedOrientations: Orientation.All
    Component.onCompleted: voiceStore.refresh()

    SilicaListView {
        id: list
        anchors.fill: parent
        model: voiceStore.voices

        PullDownMenu {
            MenuItem {
                text: qsTr("Remove all voices")
                onClicked: voiceStore.removeAll()
            }
            MenuItem { text: qsTr("Refresh"); onClicked: voiceStore.refresh() }
        }

        header: Column {
            width: list.width

            PageHeader { title: qsTr("Voices") }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryColor
                text: qsTr("Download the neural voice for your language; it is not shipped with the app. English always works without a download.")
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WrapAnywhere
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: qsTr("Kept in %1 — they stay when the app is updated or removed; use “Remove all voices” to free the space.").arg(voiceStore.location())
            }
            Item { width: 1; height: Theme.paddingMedium }
            Label {
                visible: text !== ""
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.WordWrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.highlightColor
                text: voiceStore.voices.length === 0 && !voiceStore.busy
                      ? (voiceStore.status !== "" ? voiceStore.status : qsTr("No voices yet"))
                      : voiceStore.status
            }
            Item { width: 1; height: Theme.paddingMedium }
        }

        delegate: ListItem {
            id: item
            contentHeight: Theme.itemSizeMedium
            width: list.width

            Label {
                id: nameLabel
                x: Theme.horizontalPageMargin
                anchors { top: parent.top; topMargin: Theme.paddingMedium }
                width: parent.width - 2 * Theme.horizontalPageMargin
                truncationMode: TruncationMode.Fade
                text: modelData.name + (modelData.installed ? "  ✓" : "")
                color: item.highlighted ? Theme.highlightColor : Theme.primaryColor
            }
            Label {
                anchors { left: nameLabel.left; top: nameLabel.bottom }
                width: nameLabel.width
                truncationMode: TruncationMode.Fade
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: modelData.downloading
                    ? (modelData.totalMb > 0
                        ? qsTr("Downloading… %1%").arg(Math.round(modelData.progress * 100))
                          + " (" + modelData.receivedMb.toFixed(0) + "/" + modelData.totalMb.toFixed(0) + " MB)"
                        : qsTr("Downloading… %1 MB").arg(modelData.receivedMb.toFixed(1)))
                    : modelData.installed ? qsTr("Installed")
                    : modelData.size
            }

            menu: ContextMenu {
                MenuItem {
                    visible: !modelData.installed && !modelData.downloading
                    text: qsTr("Download")
                    onClicked: voiceStore.download(modelData.lang)
                }
                MenuItem {
                    visible: modelData.downloading
                    text: qsTr("Cancel")
                    onClicked: voiceStore.cancel()
                }
                MenuItem {
                    visible: modelData.installed
                    text: qsTr("Remove")
                    onClicked: voiceStore.remove(modelData.lang)
                }
            }

            onClicked: if (!modelData.installed && !modelData.downloading) voiceStore.download(modelData.lang)
        }

        VerticalScrollDecorator {}
    }
}
