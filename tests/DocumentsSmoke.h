#pragma once
#include "DocumentManager.h"
#include "ai/AiSettings.h"
#include <QKeySequence>
#include <QQuickItem>
#include <QQuickWindow>
#include <QWheelEvent>
#include <QtTest>
#include <functional>

inline bool runDocumentsSmoke(QQuickWindow *window, DocumentManager &manager, AiSettings &settings)
{
    const auto require = [](bool ok, const char *message) {
        if (!ok)
            qWarning("Documents UI check failed: %s", message);
        return ok;
    };
    auto *first = manager.activeDocument();
    auto *startupArtboard = window->findChild<QQuickItem *>("artboard");
    if (!require(manager.documents().isEmpty() && first->layers().isEmpty() &&
                     first->width() == 0 && !window->property("hasDocument").toBool() &&
                     startupArtboard && !startupArtboard->isVisible() &&
                     window->title() == "PhotoCrap",
                 "startup has no image, background layer or untitled tab"))
        return false;
    first->newDocument(200, 140, true, 16);
    first->setBackgroundEditThreshold(-1);
    first->setColor(Qt::red);
    first->fillWithColor(true);
    first->selectAll();
    auto *viewport = window->findChild<QObject *>("viewport");
    if (!require(viewport, "viewport exists"))
        return false;
    QTest::qWait(80);
    window->setProperty("zoom", 2.);
    viewport->setProperty("contentX", 80.);
    viewport->setProperty("contentY", 60.);
    if (!require(manager.newDocument(64, 48, true, 8), "create second tab"))
        return false;
    auto *second = manager.activeDocument();
    second->setBackgroundEditThreshold(-1);
    second->setColor(Qt::blue);
    second->fillWithColor(true);
    QTest::qWait(80);
    const std::function<QQuickItem *(QQuickItem *, const QString &)> findVisual =
        [&](QQuickItem *parent, const QString &name) -> QQuickItem * {
        if (parent->objectName() == name)
            return parent;
        for (auto *child : parent->childItems())
            if (auto *found = findVisual(child, name))
                return found;
        return nullptr;
    };
    auto *firstTab  = findVisual(window->contentItem(), "documentTab_" + first->documentId());
    auto *secondTab = findVisual(window->contentItem(), "documentTab_" + second->documentId());
    if (!require(qvariant_cast<Document *>(window->property("editor")) == second && firstTab &&
                     secondTab && firstTab->isVisible() && secondTab->isVisible(),
                 "tabs and editor target the active independent document"))
        return false;
    const auto canvasColor = [&] {
        auto *     area  = window->findChild<QQuickItem *>("drawingArea");
        const auto frame = window->grabWindow();
        if (!area || frame.isNull())
            return QColor{};
        const auto   point = area->mapToScene(QPointF(area->width() / 2, area->height() / 2));
        const qreal  scale = qreal(frame.width()) / window->width();
        const QPoint pixel(qRound(point.x() * scale), qRound(point.y() * scale));
        return frame.rect().contains(pixel) ? frame.pixelColor(pixel) : QColor{};
    };
    if (!require(QTest::qWaitFor(
                     [&] {
                         const auto c = canvasColor();
                         return c.blue() > 200 && c.red() < 50;
                     },
                     2000),
                 "the canvas displays the second document pixels"))
        return false;
    auto *drawingArea = window->findChild<QQuickItem *>("drawingArea");
    if (!require(drawingArea, "drawing area exists in the new document"))
        return false;
    second->setTool("pen");
    window->setProperty("zoom", 4.);
    QTest::qWait(40);
    const auto penClick = [&](qreal x, qreal y) {
        const auto zoom = window->property("zoom").toReal();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          drawingArea->mapToScene(QPointF(x * zoom, y * zoom)).toPoint());
    };
    penClick(8, 8);
    penClick(40, 8);
    penClick(40, 36);
    penClick(8, 8);
    if (!require(second->penPaths().size() == 1 &&
                     second->penPaths()[0].toMap()["closed"].toBool() &&
                     second->penPaths()[0].toMap()["points"].toList().size() == 3 &&
                     first->penPaths().isEmpty(),
                 "Pen clicks create a closed path in the new tab rather than its neighbor"))
        return false;
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      firstTab->mapToScene(QPointF(15, 16)).toPoint());
    QTest::qWait(100);
    if (!require(manager.activeDocument() == first && first->hasSelection() &&
                     qAbs(window->property("zoom").toDouble() - 2.) < .001 &&
                     qAbs(viewport->property("contentX").toDouble() - 80.) < 1 &&
                     qAbs(viewport->property("contentY").toDouble() - 60.) < 1,
                 "tab switching restores selection, zoom and scroll"))
        return false;
    if (!require(QTest::qWaitFor(
                     [&] {
                         const auto c = canvasColor();
                         return c.red() > 200 && c.blue() < 50;
                     },
                     2000),
                 "switching tabs renders the first document rather than a stale cached image"))
        return false;
    auto *split     = window->findChild<QQuickItem *>("sideBySideButton");
    auto *peer      = window->findChild<QQuickItem *>("peerPane");
    auto *peerImage = window->findChild<QQuickItem *>("peerImage");
    if (!require(split && peer && peerImage && split->isEnabled(), "two tabs enable comparison"))
        return false;
    const auto clickCenter = [&](QQuickItem *item) {
        QTest::mouseClick(
            window, Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
    };
    clickCenter(split);
    if (!require(QTest::qWaitFor([&] {
                     if (!peer->isVisible() || !peerImage->width() || canvasColor().red() < 200)
                         return false;
                     const auto frame = window->grabWindow();
                     const auto point = peerImage->mapToScene(
                         QPointF(peerImage->width() / 2, peerImage->height() / 2));
                     const auto pixel =
                         (point * (qreal(frame.width()) / window->width())).toPoint();
                     return frame.rect().contains(pixel) && frame.pixelColor(pixel).blue() > 200 &&
                            frame.pixelColor(pixel).red() < 50;
                 }),
                 "comparison displays both documents' pixels"))
        return false;
    const auto rightEdge = peer->mapToScene(QPointF()).x();
    auto *link = window->findChild<QQuickItem *>("linkViewsButton");
    if (!require(link && link->isVisible(), "split view offers linked navigation"))
        return false;
    clickCenter(link);
    window->setProperty("zoom", 2.);
    viewport->setProperty("contentX", 150.);
    viewport->setProperty("contentY", 70.);
    const auto peerCenter = [&] {
        auto *area = peerImage->parentItem();
        return QPointF(area->width() / 2 - peerImage->x(), area->height() / 2 - peerImage->y());
    };
    if (!require(qAbs(peerImage->width() - 128.) < .01 &&
                     QLineF(peerCenter(), QPointF(48, 24)).length() < .01,
                 "different-sized documents share zoom and normalized image centre"))
        return false;
    const auto peerPoint = peerImage->mapToScene({peerImage->width()/2, peerImage->height()/2}).toPoint();
    QTest::mousePress(window, Qt::LeftButton, {}, peerPoint);
    QTest::mouseMove(window, peerPoint + QPoint(16, 10));
    QTest::mouseRelease(window, Qt::LeftButton, {}, peerPoint + QPoint(16, 10));
    if (!require(manager.activeDocument() == first &&
                     QLineF(peerCenter(), QPointF(32, 14)).length() < 1 &&
                     qAbs(viewport->property("contentX").toDouble() - 100.) < 1,
                 "dragging the reference pans both images without selecting another tab"))
        return false;
    QWheelEvent wheel(peerPoint, window->mapToGlobal(peerPoint), {}, {0, 120},
                      Qt::NoButton, Qt::ControlModifier, Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(window, &wheel);
    const auto linkedScale = window->property("zoom").toDouble();
    if (!require(qAbs(linkedScale - 2.3) < .001 && qAbs(peerImage->width() - 64 * linkedScale) < .01,
                 "control-wheel on the reference zooms both images"))
        return false;
    clickCenter(link);
    const auto unlinked = peerCenter();
    window->setProperty("zoom", 2.);
    viewport->setProperty("contentX", 180.);
    if (!require(peerCenter() == unlinked && qAbs(peerImage->width() - 64 * linkedScale) < .01,
                 "unlink preserves the reference framing"))
        return false;
    clickCenter(link);
    const auto expectedCentre = peerCenter();
    clickCenter(peer);
    if (!require(QTest::qWaitFor([&] {
                     return manager.activeDocument() == second &&
                            peer->mapToScene(QPointF()).x() < rightEdge &&
                            canvasColor().blue() > 200;
                 }),
                 "clicking the right pane activates it in place"))
        return false;
    if (!require(QTest::qWaitFor([&] {
                     return qAbs(window->property("zoom").toDouble() - 2.) < .001 &&
                            qAbs(viewport->property("contentX").toDouble() - expectedCentre.x()) < 1;
                 }),
                 "activating the linked peer preserves the displayed framing"))
        return false;
    clickCenter(link);
    clickCenter(peer);
    if (!require(manager.activeDocument() == first, "clicking the left pane restores its tools"))
        return false;
    clickCenter(split);
    if (!require(!peer->isVisible() && manager.count() == 2,
                 "leaving comparison preserves both tabs"))
        return false;
    clickCenter(split);
    if (!require(manager.newDocument(80, 120, true) && peer->isVisible() &&
                     window->property("peerId").toString() == second->documentId(),
                 "opening a third document keeps the other pane in place"))
        return false;
    if (!require(manager.closeDocument(manager.activeId(), true) && !peer->isVisible() &&
                     manager.activate(first->documentId()),
                 "closing the active pane returns to the surviving document"))
        return false;
    auto *guard   = window->findChild<QObject *>("unsavedDialog");
    auto *cancel  = window->findChild<QObject *>("unsavedCancelButton");
    auto *discard = window->findChild<QObject *>("unsavedDiscardButton");
    if (!require(guard && cancel && discard, "save guard controls exist"))
        return false;
    QMetaObject::invokeMethod(window, "guard", Q_ARG(QVariant, QVariant("close")));
    QTest::qWait(80);
    if (!require(guard->property("visible").toBool() && manager.count() == 2,
                 "quit asks about the first dirty document"))
        return false;
    QMetaObject::invokeMethod(discard, "clicked");
    QTest::qWait(80);
    if (!require(guard->property("visible").toBool() && manager.activeDocument() == second &&
                     manager.count() == 2,
                 "quit checks the second dirty tab without destroying the first"))
        return false;
    QMetaObject::invokeMethod(cancel, "clicked");
    QTest::qWait(80);
    if (!require(!guard->property("visible").toBool() && manager.count() == 2 &&
                     window->isVisible(),
                 "canceling quit leaves every tab open"))
        return false;
    QMetaObject::invokeMethod(window, "closeDocument",
                              Q_ARG(QVariant, QVariant(second->documentId())));
    QTest::qWait(60);
    if (!require(guard->property("visible").toBool(), "closing a dirty tab asks for confirmation"))
        return false;
    QMetaObject::invokeMethod(discard, "clicked");
    QTest::qWait(80);
    if (!require(manager.count() == 1 && manager.activeDocument() == first,
                 "discarding one tab preserves its neighbor"))
        return false;
    const auto profile = settings.saveProvider(settings.newProvider("falEsrgan"));
    auto *     dialog  = window->findChild<QObject *>("aiImageDialog");
    QMetaObject::invokeMethod(dialog, "chooseProvider", Q_ARG(QVariant, QVariant(profile)));
    QMetaObject::invokeMethod(dialog, "start");
    QTest::qWait(100);
    auto *destination = window->findChild<QObject *>("aiResultDestination");
    if (!require(destination && destination->property("currentIndex").toInt() == 1,
                 "upscales default to a native-size new document"))
        return false;
    QMetaObject::invokeMethod(dialog, "reject");
    QTest::qWait(80);
    for (int i = 0; i < 10; ++i)
        if (!require(manager.newDocument(16, 12, true, 8), "create overflow tab"))
            return false;
    QTest::qWait(100);
    auto *     tabs    = window->findChild<QQuickItem *>("documentTabs");
    auto *     lastTab = findVisual(window->contentItem(), "documentTab_" + manager.activeId());
    const bool revealed =
        tabs && lastTab && tabs->property("contentX").toReal() > 0 &&
        lastTab->mapToItem(tabs, QPointF()).x() >= -1 &&
        lastTab->mapToItem(tabs, QPointF(lastTab->width(), 0)).x() <= tabs->width() + 1;
    if (!revealed && tabs && lastTab)
        qWarning() << "Tab strip" << tabs->width() << tabs->property("contentWidth")
                   << tabs->property("contentX") << lastTab->mapToItem(tabs, QPointF())
                   << lastTab->width();
    if (!require(revealed, "the active tab stays visible when the tab strip overflows"))
        return false;
    window->contentItem()->forceActiveFocus();
    const auto next = QKeySequence::keyBindings(QKeySequence::NextChild);
    if (!require(!next.isEmpty(), "platform defines next-document shortcut"))
        return false;
    QTest::keyClick(window, next.first()[0].key(), next.first()[0].keyboardModifiers());
    QTest::qWait(80);
    if (!require(manager.activeDocument() == first,
                 "the configurable next-document shortcut wraps from last tab to first"))
        return false;
    while (manager.count() > 1)
        if (!require(manager.closeDocument(manager.activeId(), true), "close remaining tabs"))
            return false;
    if (!require(manager.closeDocument(manager.activeId(), true), "close the last document"))
        return false;
    if (!require(manager.documents().isEmpty() && manager.activeDocument()->layers().isEmpty() &&
                     !window->property("hasDocument").toBool() && window->title() == "PhotoCrap",
                 "closing the last document leaves no canvas, layers or untitled tab"))
        return false;
    auto *newDialog = window->findChild<QObject *>("newDialog");
    auto *welcome = window->findChild<QObject *>("welcomeDialog");
    if (!require(newDialog && welcome && QTest::qWaitFor([&] {
            return newDialog->property("visible").toBool();
        }), "closing the last document offers new document options"))
        return false;
    QMetaObject::invokeMethod(newDialog, "reject");
    QTest::qWait(100);
    if (!require(!newDialog->property("visible").toBool(), "canceling creation keeps the dialog closed"))
        return false;
    QMetaObject::invokeMethod(welcome, "open");
    QTest::qWait(80);
    QMetaObject::invokeMethod(welcome, "close");
    if (!require(QTest::qWaitFor([&] { return newDialog->property("visible").toBool(); }),
                 "closing welcome without a document offers creation options"))
        return false;
    QMetaObject::invokeMethod(newDialog, "accept");
    QTest::qWait(100);
    if (!require(!manager.needsNewDocument() && manager.count() == 1,
                 "accepting options creates a document in the placeholder tab"))
        return false;
    QMetaObject::invokeMethod(welcome, "open");
    QTest::qWait(80);
    QMetaObject::invokeMethod(welcome, "close");
    QTest::qWait(100);
    return require(!newDialog->property("visible").toBool(),
                   "closing welcome with a real document preserves the workspace");
}
