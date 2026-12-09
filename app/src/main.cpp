// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Controller.h"

#include <sailfishapp.h>

#include <gst/gst.h>

#include <QGuiApplication>
#include <QQmlContext>
#include <QQuickView>
#include <QScopedPointer>

int main(int argc, char *argv[])
{
    gst_init(&argc, &argv);

    QScopedPointer<QGuiApplication> app(SailfishApp::application(argc, argv));
    app->setOrganizationName(QStringLiteral("org.isaakrichards"));
    app->setApplicationName(QStringLiteral("harbour-coachman"));

    Controller controller;
    QScopedPointer<QQuickView> view(SailfishApp::createView());
    view->rootContext()->setContextProperty(QStringLiteral("coachman"), &controller);
    view->setSource(SailfishApp::pathToMainQml());
    view->show();
    return app->exec();
}
