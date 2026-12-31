import QtQuick 2.0
import Sailfish.Silica 1.0
import "pages"

ApplicationWindow {
    id: app

    ListModel { id: logModel }

    // The car screen takes its accent from the phone's ambience (its dark background stays).
    Binding { target: coachman; property: "carAccent"; value: Theme.highlightColor }

    Connections {
        target: coachman
        onLogLine: {
            logModel.insert(0, { line: line })
            if (logModel.count > 300)
                logModel.remove(300, logModel.count - 300)
        }
    }

    initialPage: Component { MainPage { log: logModel } }
    cover: Qt.resolvedUrl("cover/CoverPage.qml")
    allowedOrientations: defaultAllowedOrientations
}
