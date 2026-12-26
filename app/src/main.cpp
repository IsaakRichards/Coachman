// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Controller.h"
#include "Navigator.h"
#include "ScreenPreview.h"
#include "VoiceStore.h"

#include <sailfishapp.h>

#include <QGuiApplication>
#include <QLocale>
#include <QQmlContext>
#include <QQuickView>
#include <QScopedPointer>
#include <QTranslator>
#include <qqml.h>

int main(int argc, char *argv[])
{
    QScopedPointer<QGuiApplication> app(SailfishApp::application(argc, argv));
    app->setOrganizationName(QStringLiteral("org.isaakrichards"));
    app->setApplicationName(QStringLiteral("harbour-coachman"));

    // UI translations: load harbour-coachman-<lang>.qm for the device locale, if present.
    QTranslator translator;
    if (translator.load(QLocale(), QStringLiteral("harbour-coachman"), QStringLiteral("-"),
                        SailfishApp::pathTo(QStringLiteral("translations")).toLocalFile()))
        app->installTranslator(&translator);

    qmlRegisterType<ScreenPreview>("harbour.coachman", 1, 0, "ScreenPreview");
    Controller controller;
    ScreenPreview::setScreen(controller.screen());
    VoiceStore voiceStore;
    QScopedPointer<QQuickView> view(SailfishApp::createView());
    view->rootContext()->setContextProperty(QStringLiteral("coachman"), &controller);
    view->rootContext()->setContextProperty(QStringLiteral("navigator"), controller.navigator());
    view->rootContext()->setContextProperty(QStringLiteral("voiceStore"), &voiceStore);
    view->setSource(SailfishApp::pathToMainQml());
    view->show();
    return app->exec();
}
