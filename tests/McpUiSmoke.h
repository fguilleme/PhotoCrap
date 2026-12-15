#pragma once
#include "mcp/McpHost.h"
#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest>

inline bool runMcpUiSmoke(QQuickWindow *window, McpHost &host)
{
    const auto require = [](bool ok, const char *message) {
        if (!ok) qWarning("MCP UI check failed: %s", message);
        return ok;
    };
    auto *preferences = window->findChild<QObject *>("preferencesDialog");
    auto *toggle = window->findChild<QQuickItem *>("mcpEnabledCheck");
    auto *codex = window->findChild<QObject *>("copyCodexMcpButton");
    auto *claude = window->findChild<QObject *>("copyClaudeMcpButton");
    auto *indicator = window->findChild<QObject *>("mcpActiveIndicator");
    if (!require(preferences && toggle && codex && claude && indicator && !host.enabled(),
                 "the MCP page and indicator exist and control is off by default"))
        return false;
    window->setProperty("preferencesPage", 6);
    if (!require(QMetaObject::invokeMethod(window, "openPreferences") &&
                     QTest::qWaitFor([&] { return preferences->property("opened").toBool() && toggle->isVisible(); }),
                 "the MCP preferences page opens"))
        return false;
    QTest::mouseClick(window, Qt::LeftButton, {}, toggle->mapToScene({toggle->width()/2, toggle->height()/2}).toPoint());
    if (!require(QTest::qWaitFor([&] { return host.enabled(); }) &&
                     indicator->property("visible").toBool(), "enabling MCP starts the local server and shows its indicator"))
        return false;
    if (!require(host.call("create_document", {{"width", 16}, {"height", 16}}).value("isError").toBool(),
                 "a modal preference panel prevents external edits"))
        return false;
    host.setEnabled(false);
    if (!require(QTest::qWaitFor([&] { return !toggle->property("checked").toBool(); }) &&
                     !indicator->property("visible").toBool(), "disabling MCP updates the control and indicator"))
        return false;
    return require(QMetaObject::invokeMethod(preferences, "close"), "preferences close");
}
