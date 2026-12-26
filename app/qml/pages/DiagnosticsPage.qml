import QtQuick 2.0
import Sailfish.Silica 1.0

Page {
    id: page
    property var log

    SilicaListView {
        id: list
        anchors.fill: parent
        model: page.log

        header: Column {
            width: list.width
            spacing: Theme.paddingMedium

            PageHeader { title: qsTr("Diagnostics") }

            DetailItem {
                label: qsTr("Head unit")
                value: coachman.headUnit
                visible: coachman.headUnit.length > 0
            }
            DetailItem {
                label: qsTr("Last touch on car screen")
                value: coachman.lastTouch
                visible: coachman.lastTouch.length > 0
            }

            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Connect to test head unit")
                onClicked: pageStack.push(Qt.resolvedUrl("DirectConnectDialog.qml"))
            }

            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: Theme.paddingMedium
                Button {
                    text: qsTr("Save log")
                    onClicked: {
                        var name = coachman.saveLog()
                        savedLabel.text = name.length ? qsTr("Saved in Documents as %1").arg(name)
                                                      : qsTr("Could not save the log")
                    }
                }
                Button {
                    text: qsTr("Copy log")
                    onClicked: {
                        var lines = []
                        for (var i = page.log.count - 1; i >= 0; --i)
                            lines.push(page.log.get(i).line)
                        Clipboard.text = lines.join("\n")
                    }
                }
            }
            Label {
                id: savedLabel
                x: Theme.horizontalPageMargin
                width: list.width - 2 * Theme.horizontalPageMargin
                visible: text.length > 0
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryHighlightColor
            }

            SectionHeader { text: qsTr("Log") }
        }

        delegate: Label {
            x: Theme.horizontalPageMargin
            width: list.width - 2 * Theme.horizontalPageMargin
            text: model.line
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.secondaryColor
        }

        VerticalScrollDecorator {}
    }
}
