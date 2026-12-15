#pragma once

#include "UpdateChecker.h"
#include <QCoreApplication>
#include <QQuickWindow>
#include <QtTest>

inline bool runUpdateUiSmoke(QQuickWindow *window, UpdateChecker &updates)
{
    const auto require = [](bool ok, const char *message) {
        if (!ok)
            qWarning("Update UI check failed: %s", message);
        return ok;
    };
    auto *dialog = window->findChild<QObject *>("updateDialog");
    auto *version = window->findChild<QObject *>("installedUpdateVersionLabel");
    auto *download = window->findChild<QObject *>("downloadUpdateButton");
    auto *automatic = window->findChild<QObject *>("automaticUpdatesCheck");
    if (!require(dialog && version && download && automatic &&
                     window->findChild<QObject *>("checkUpdatesMenuItem"),
                 "the Help command, dialog and preference are present"))
        return false;
    if (!require(version->property("text").toString().contains(QCoreApplication::applicationVersion()),
                 "the installed version is shown"))
        return false;
    // Opening the dialog alone must not start a network request. The menu
    // command starts the controller explicitly; HTTP behavior has local tests.
    if (!require(QMetaObject::invokeMethod(dialog, "open") &&
                     QTest::qWaitFor([&] { return dialog->property("opened").toBool(); }) &&
                     updates.state() == UpdateChecker::Idle &&
                     !download->property("visible").toBool() &&
                     window->property("blockingModalOpen").toBool(),
                 "the dialog opens safely before any network result"))
        return false;
    updates.setAutomaticChecks(false);
    if (!require(QTest::qWaitFor([&] { return !automatic->property("checked").toBool(); }),
                 "the setting reflects disabled automatic checks"))
        return false;
    updates.setAutomaticChecks(true);
    if (!require(QTest::qWaitFor([&] { return automatic->property("checked").toBool(); }),
                 "the setting reflects enabled automatic checks"))
        return false;
    return require(QMetaObject::invokeMethod(dialog, "close") &&
                       QTest::qWaitFor([&] { return !dialog->property("visible").toBool(); }),
                   "the dialog closes");
}
