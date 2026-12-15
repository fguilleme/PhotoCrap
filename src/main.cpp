#include "Application.h"
#include "CanvasItem.h"
#include "CropShadeItem.h"
#include "DashedGuideItem.h"
#include "Document.h"
#include "DocumentManager.h"
#include "LanguageManager.h"
#include "RawImageReader.h"
#include "RecentFilesManager.h"
#include "ShortcutManager.h"
#include "ToolInput.h"
#include "WorkspaceSettings.h"
#include "UpdateChecker.h"
#include "mcp/McpHost.h"
#include "mcp/McpProtocol.h"
#include "ai/AiImageController.h"
#include "controls/ValueScrubber.h"
#include "render/CanvasFonts.h"
#include "render/CurvesGeometry.h"
#include "render/HistogramGeometry.h"
#include "render/PenBandGeometry.h"
#include "storage/ProjectPreview.h"
#include "text/TextEditorController.h"
#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QImageReader>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlFileSelector>
#include <QQuickImageProvider>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTimer>
#ifdef PHOTOCRAP_TESTING
#include "../tests/AiImageSmoke.h"
#include "../tests/BrushCursorSmoke.h"
#include "../tests/BrushTipPreviewSmoke.h"
#include "../tests/CanvasRenderSmoke.h"
#include "../tests/ColorWheelSmoke.h"
#include "../tests/CropOverlaySmoke.h"
#include "../tests/CurvesGraphSmoke.h"
#include "../tests/DisplayPyramidSmoke.h"
#include "../tests/DocumentDropSmoke.h"
#include "../tests/DocumentsSmoke.h"
#include "../tests/FileDialogSmoke.h"
#include "../tests/HistogramRenderSmoke.h"
#include "../tests/LassoGuideSmoke.h"
#include "../tests/LayerImportSmoke.h"
#include "../tests/LayerStackSmoke.h"
#include "../tests/LevelsGraphSmoke.h"
#include "../tests/MeasurementOverlaySmoke.h"
#include "../tests/MixerUiSmoke.h"
#include "../tests/McpUiSmoke.h"
#include "../tests/OperationSmoke.h"
#include "../tests/PenOverlaySmoke.h"
#include "../tests/PresetPreviewSmoke.h"
#include "../tests/ShutdownSmoke.h"
#include "../tests/SliceOverlaySmoke.h"
#include "../tests/SpatialRenderSmoke.h"
#include "../tests/ThresholdGraphSmoke.h"
#include "../tests/ToneRenderSmoke.h"
#include "../tests/UiSmoke.h"
#include "../tests/UpdateUiSmoke.h"
#include "../tests/ViewportRulerSmoke.h"
#include "../tests/WorkspaceReview.h"
#ifdef Q_OS_MACOS
#include "../tests/MacApplicationMenuTest.h"
#include "../tests/MacToolCursorTest.h"
#endif
#endif

class ThumbnailProvider : public QQuickImageProvider
{
public:
    explicit ThumbnailProvider(DocumentManager *documents)
        : QQuickImageProvider(Image), m_documents(documents)
    {
    }
    QImage requestImage(const QString &key, QSize *_size, const QSize &_requested) override
    {
        const auto _id        = key.section('/', 1);
        const auto documentId = key.section('/', 0, 0);
        if (_id.startsWith("surfacePreview/")) {
            const auto image = m_documents->surfacePreview(documentId);
            if (_size)
                *_size = image.size();
            return image;
        }
        auto  *m_document = m_documents->document(documentId);
        QImage image;
        if (!m_document) {
            image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            if (_size)
                *_size = image.size();
            return image;
        }
        if (_id.startsWith("colorSelection/")) {
            const QRect region(_id.section('/', 3, 3).toInt(), _id.section('/', 4, 4).toInt(),
                               _id.section('/', 5, 5).toInt(), _id.section('/', 6, 6).toInt());
            image = m_document->colorSelectionPreview(_id.section('/', 1, 1) == "mask", region,
                                                      _requested);
        } else if (_id.startsWith("composite"))
            image = m_document->displayComposite();
        else if (_id.startsWith("vectorMask/"))
            image =
                m_document->vectorMaskImage(_id.section('/', 1, 1).toInt(),
                                            _requested.isValid() ? _requested : QSize(180, 120));
        else if (_id.startsWith("mask/"))
            image = m_document->maskImage(_id.section('/', 1, 1).toInt(),
                                          _requested.isValid() ? _requested : QSize(180, 120));
        else
            image = m_document->layerImage(_id.section('/', 0, 0).toInt(),
                                           _requested.isValid() ? _requested : QSize(180, 120));
        // A removed delegate can finish requesting its thumbnail while the
        // layer list is being reset. Serve a transparent placeholder for it.
        if (image.isNull()) {
            image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
        }
        if (_size)
            *_size = image.size();
        return image.scaled(_requested.isValid() ? _requested : QSize(180, 120),
                            Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

private:
    DocumentManager *m_documents;
};

class RecentThumbnailProvider : public QQuickImageProvider
{
    static QImage projectThumbnail(const QString &_path, const QSize &_bounds)
    {
        const QFileInfo info(_path);
        if (!info.isFile())
            return {};
        const QByteArray identity =
            info.absoluteFilePath().toUtf8() + '\0' + QByteArray::number(info.size()) + '\0' +
            QByteArray::number(info.lastModified().toMSecsSinceEpoch()) + '\0' +
            QByteArray::number(_bounds.width()) + 'x' + QByteArray::number(_bounds.height());
        const QString cacheRoot = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir          cache(cacheRoot + QStringLiteral("/recent-project-thumbnails"));
        const QString cacheFile = cache.filePath(
            QString::fromLatin1(
                QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex()) +
            ".png");
        QImage image;
        if (!cacheRoot.isEmpty() && image.load(cacheFile, "PNG"))
            return image;

        image = PhotoCrap::Preview::read(_path, _bounds);
        // A separate document belongs entirely to the image provider's worker thread.
        // This also supports older projects that do not contain an embedded preview.
        if (image.isNull()) {
            Document document;
            if (!document.openFile(QUrl::fromLocalFile(_path)))
                return {};
            image =
                document.composite().scaled(_bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        const QFileInfo after(_path);
        if (!image.isNull() && !cacheRoot.isEmpty() && after.size() == info.size() &&
            after.lastModified() == info.lastModified() && QDir().mkpath(cache.path())) {
            QSaveFile file(cacheFile);
            if (file.open(QIODevice::WriteOnly) && image.save(&file, "PNG"))
                file.commit();
            // Bound the cache even when files are saved repeatedly.
            const auto entries = cache.entryInfoList({"*.png"}, QDir::Files, QDir::Time);
            for (qsizetype i = 100; i < entries.size(); ++i)
                QFile::remove(entries.at(i).absoluteFilePath());
        }
        return image;
    }

public:
    RecentThumbnailProvider() : QQuickImageProvider(Image)
    {
    }
    QImage requestImage(const QString &_id, QSize *_size, const QSize &_requested) override
    {
        const auto  encoded = QByteArray::fromBase64(_id.toUtf8(), QByteArray::Base64UrlEncoding);
        const QUrl  url(QUrl::fromPercentEncoding(encoded));
        const QSize bounds =
            _requested.isValid() && !_requested.isEmpty() ? _requested : QSize(320, 220);
        QImage image;
        if (url.isLocalFile()) {
            const auto path = url.toLocalFile();
            if (RawImageReader::isRawFile(path))
                image = RawImageReader::embeddedThumbnail(path, bounds);
            else if (QFileInfo(path).suffix().compare("pcr", Qt::CaseInsensitive) == 0)
                image = projectThumbnail(path, bounds);
            else {
                QImageReader reader(path);
                reader.setAutoTransform(true);
                const auto original = reader.size();
                if (original.isValid())
                    reader.setScaledSize(original.scaled(bounds, Qt::KeepAspectRatio));
                image = reader.read();
            }
        }
        if (image.isNull()) {
            image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
        }
        if (_size)
            *_size = image.size();
        if (image.width() > bounds.width() || image.height() > bounds.height())
            image = image.scaled(bounds, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        return image;
    }
};

int main(int argc, char *argv[])
{
    if (argc > 1 && QByteArray(argv[1]) == "--mcp")
        return PhotoCrap::Mcp::runStdioServer(argc, argv, QStringLiteral(PHOTOCRAP_VERSION));
#ifdef PHOTOCRAP_TESTING
    if (qEnvironmentVariableIntValue("PHOTOCRAP_TEST_GL_CORE") == 1) {
        QSurfaceFormat format;
        format.setVersion(3, 3);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
    }
#endif
    Application app(argc, argv);
    app.setApplicationName("PhotoCrap");
#ifdef Q_OS_WIN
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/PhotoCrap.ico")));
#endif
    app.setOrganizationName("PhotoCrap");
    app.setApplicationVersion(PHOTOCRAP_VERSION);
    QQuickStyle::setStyle("Basic");
    const auto args  = app.arguments();
    const bool smoke = args.contains("--smoke-test");
#ifdef PHOTOCRAP_TESTING
    if (args.contains("--file-dialog-test") || args.contains("--layer-import-test") ||
        args.contains("--workspace-review"))
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
#endif
    qmlRegisterType<ToolInput>("PhotoCrap.Native", 1, 0, "ToolInput");
    qmlRegisterType<CanvasItem>("PhotoCrap.Native", 1, 0, "ImageCanvas");
    qmlRegisterType<CropShadeItem>("PhotoCrap.Native", 1, 0, "CropShade");
    qmlRegisterType<DashedGuideItem>("PhotoCrap.Native", 1, 0, "DashedGuide");
    qmlRegisterSingletonType<CanvasFonts>(
        "PhotoCrap.Native", 1, 0, "CanvasFonts",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new CanvasFonts; });
    qmlRegisterSingletonType<CurvesGeometry>(
        "PhotoCrap.Native", 1, 0, "CurvesGeometry",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new CurvesGeometry; });
    qmlRegisterSingletonType<HistogramGeometry>(
        "PhotoCrap.Native", 1, 0, "HistogramGeometry",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new HistogramGeometry; });
    qmlRegisterSingletonType<PenBandGeometry>(
        "PhotoCrap.Native", 1, 0, "PenBandGeometry",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new PenBandGeometry; });
    qmlRegisterType<TextEditorController>("PhotoCrap.Native", 1, 0, "TextFormatting");
    qmlRegisterType<ValueScrubber>("PhotoCrap.Native", 1, 0, "ValueScrubber");
    qmlRegisterUncreatableType<UpdateChecker>("PhotoCrap.Native", 1, 0, "AppUpdates",
                                             "Provided by the application");
    qmlRegisterUncreatableType<Document>("PhotoCrap.Native", 1, 0, "ImageDocument",
                                         "Provided by the application");
    LanguageManager    languageManager(nullptr, !smoke);
    RecentFilesManager recentFilesManager(nullptr, !smoke);
    ShortcutManager    shortcutManager(nullptr, !smoke);
    WorkspaceSettings  workspaceSettings(nullptr, !smoke);
    UpdateChecker      updates(nullptr, !smoke);
    AiSettings         aiSettings(nullptr, !smoke);
    DocumentManager    documents(&aiSettings);
    McpHost            mcpHost(&documents, nullptr, !smoke,
        smoke ? QStringLiteral("photocrap-mcp-ui-test-%1").arg(QCoreApplication::applicationPid()) : QString{});
    Document &         document          = *documents.activeDocument();
    AiImageController &aiImages          = *documents.activeAi();
    const auto         configureDocument = [&](Document *doc) {
        doc->configureScratchCache(
            workspaceSettings.scratchDirectory(),
            smoke ? 0 : qint64(workspaceSettings.scratchDiskGiB()) * 1024 * 1024 * 1024);
        doc->configurePlaneRamMiB(workspaceSettings.planeRamMiB());
        doc->setProperty("fillTolerance", 32);
        doc->setProperty("fillAntialias", true);
        doc->setProperty("gradientNewLayer", true);
        doc->setProperty("gradientMethod", 2);
        doc->setProperty("gradientDither", true);
        QObject::connect(doc, &Document::fileOpened, &recentFilesManager, &RecentFilesManager::add);
        QObject::connect(doc, &Document::rawFileOpened, &recentFilesManager,
                         &RecentFilesManager::add);
        QObject::connect(doc, &Document::projectSaved, &recentFilesManager,
                         &RecentFilesManager::add);
    };
    configureDocument(&document);
    QObject::connect(&documents, &DocumentManager::documentAdded, &documents, configureDocument);
    QObject::connect(&workspaceSettings, &WorkspaceSettings::planeRamChanged, &documents, [&] {
        for (const auto &value : documents.documents())
            documents.document(value.toMap().value("id").toString())
                ->configurePlaneRamMiB(workspaceSettings.planeRamMiB());
    });
    QObject::connect(&workspaceSettings, &WorkspaceSettings::scratchCacheChanged, &documents, [&] {
        for (const auto &value : documents.documents()) {
            auto *doc = documents.document(value.toMap().value("id").toString());
            doc->configureScratchCache(
                workspaceSettings.scratchDirectory(),
                smoke ? 0 : qint64(workspaceSettings.scratchDiskGiB()) * 1024 * 1024 * 1024);
        }
    });
    int                   qmlWarnings = 0;
    QQmlApplicationEngine engine;
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
    // Qt 6.8's Basic fallback breadcrumb has a fixed white background. Select
    // Qt's desktop dialog skins without changing the application's Basic controls.
    QQmlFileSelector dialogSelector(&engine);
    dialogSelector.setExtraSelectors({QStringLiteral("Fusion")});
#endif
    QObject::connect(
        &engine, &QQmlApplicationEngine::warnings, &app,
        [&](const QList<QQmlError> &_waraings) { qmlWarnings += int(_waraings.size()); });
    engine.addImageProvider("layers", new ThumbnailProvider(&documents));
    engine.addImageProvider("recent", new RecentThumbnailProvider);
    engine.rootContext()->setContextProperty("documents", &documents);
    engine.rootContext()->setContextProperty("aiSettings", &aiSettings);
    QObject::connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, &documents, [&] {
        for (const auto &value : documents.documents())
            emit documents.document(value.toMap().value("id").toString())->clipboardChanged();
    });
    engine.rootContext()->setContextProperty("languages", &languageManager);
    engine.rootContext()->setContextProperty("recentFiles", &recentFilesManager);
    engine.rootContext()->setContextProperty("updates", &updates);
    engine.rootContext()->setContextProperty("mcpHost", &mcpHost);
    engine.rootContext()->setContextProperty("showWelcomeAtStartup",
                                             !smoke && !args.contains("--demo") &&
                                                 (args.size() == 1 || args[1].startsWith("--")));
    engine.rootContext()->setContextProperty("shortcuts", &shortcutManager);
    engine.rootContext()->setContextProperty("workspaceSettings", &workspaceSettings);
    QObject::connect(&languageManager, &LanguageManager::languageChanged, &engine, [&] {
        engine.retranslate();
        emit shortcutManager.shortcutsChanged();
    });
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("PhotoCrap", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;
    app.setMainWindow(qobject_cast<QWindow *>(engine.rootObjects().first()));
    app.setFileOpenHandler([window =
                                QPointer<QObject>(engine.rootObjects().first())](const QUrl &url) {
        if (window)
            QMetaObject::invokeMethod(window, "openNativeDocument", Q_ARG(QVariant, QVariant(url)));
    });
    if (args.contains("--demo") || (smoke && !args.contains("--documents-test")))
        document.createDemo();
    else if (args.size() > 1 && !args[1].startsWith("--")) {
        const QUrl url = QUrl::fromLocalFile(args[1]);
        QMetaObject::invokeMethod(engine.rootObjects().first(), "openNativeDocument",
                                  Q_ARG(QVariant, QVariant(url)));
    }
    if (smoke) {
        QTimer::singleShot(1200, &app, [&] {
            auto window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
#ifdef PHOTOCRAP_TESTING
            bool passed = false;
            if (args.contains("--mcp-ui-test")) {
                passed = window && runMcpUiSmoke(window, mcpHost);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--update-ui-test")) {
                passed = window && runUpdateUiSmoke(window, updates);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            const int review = args.indexOf("--workspace-review");
            if (review >= 0) {
                passed = review + 2 < args.size() && captureWorkspaceReview(
                    window, document, args[review + 1], args[review + 2]);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--pen-stroke-test")) {
                passed = window && runPenStrokeVisibilitySmoke(window, document);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--preset-preview-test")) {
                passed = window && runPresetPreviewSmoke(window, document);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--tone-render-test")) {
                passed = window && runToneRenderSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--canvas-render-test")) {
                passed = window && runCanvasRenderSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--stack-render-test")) {
                passed = window && runLayerStackSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--display-pyramid-test")) {
                passed = window && runDisplayPyramidSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--operation-test")) {
                passed = window && runOperationSmoke(window, document, documents);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--spatial-render-test")) {
                passed = window && runSpatialRenderSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--color-wheel-test")) {
                passed = window && runColorWheelSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--brush-tip-preview-test")) {
                passed = window && runBrushTipPreviewSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--curves-graph-test")) {
                passed = window && runCurvesGraphSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--levels-graph-test")) {
                passed = window && runLevelsGraphSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--threshold-graph-test")) {
                passed = window && runThresholdGraphSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--viewport-ruler-test")) {
                passed = window && runViewportRulerSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--histogram-render-test")) {
                passed = window && runHistogramRenderSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--measurement-overlay-test")) {
                passed = window && runMeasurementOverlaySmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--brush-cursor-test")) {
                passed = window && runBrushCursorSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--pen-overlay-test")) {
                passed = window && runPenOverlaySmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--lasso-guide-test")) {
                passed = window && runLassoGuideSmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--slice-overlay-test")) {
                passed = window && runSliceOverlaySmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--ai-image-test")) {
                passed = window && runAiImageSmoke(window, document, aiSettings, aiImages);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--documents-test")) {
                passed = window && runDocumentsSmoke(window, documents, aiSettings);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--document-drop-test")) {
                passed = window && runDocumentDropSmoke(window, documents);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--layer-import-test")) {
                passed = window && runLayerImportSmoke(window, document);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--layer-merge-test")) {
                passed = window && runLayerMergeSmoke(window, document);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--tool-layer-test")) {
                passed = window && runToolLayerSmoke(window, document, workspaceSettings);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--crop-overlay-test")) {
                passed = window && runCropOverlaySmoke(window);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--file-dialog-test")) {
                passed = window && runFileDialogSmoke(window, document);
                app.exit(passed && !qmlWarnings ? 0 : 3);
                return;
            }
            if (args.contains("--shutdown-test")) {
                if (qmlWarnings) {
                    app.exit(2);
                    return;
                }
                startShutdownSmoke(window, document, workspaceSettings,
                                   args.contains("--shutdown-save"),
                                   args.contains("--shutdown-clean"));
                return;
            }
            if (args.contains("--marquee-test")) {
                passed = window && runMarqueeUiSmoke(window, document);
            } else if (args.contains("--mixer-test")) {
                passed = window && runMixerUiSmoke(window, document);
            } else if (args.contains("--brush-settings-test")) {
                passed = window && runBrushSettingsSmoke(window, document);
            } else {
#ifdef Q_OS_MACOS
                if (window && args.contains("--native-menu-test"))
                    passed = runMacApplicationMenuTest(window);
                else if (window && args.contains("--native-cursor-test"))
                    passed = runMacToolCursorTest(window);
                else if (window && args.contains("--native-pen-test"))
                    passed = runMacPenInputTest(window, document);
                else
#endif
                    passed = window && runUiSmoke(window, document, recentFilesManager,
                                                  workspaceSettings, shortcutManager);
            }
            if (!passed) {
                app.exit(3);
                return;
            }
#endif
            const auto frame = window ? window->grabWindow() : QImage{};
            const int  index = args.indexOf("--screenshot");
            bool       saved = true;
            if (index >= 0 && index + 1 < args.size())
                saved = frame.save(args[index + 1]);
            if (frame.isNull() || !saved || qmlWarnings) {
                qWarning("QML smoke test failed (%d warnings)", qmlWarnings);
                app.exit(2);
            } else {
                qInfo("QML smoke test passed: %dx%d", frame.width(), frame.height());
                app.exit(0);
            }
        });
    }
    if (!smoke)
        QTimer::singleShot(2000, &updates, &UpdateChecker::checkAutomatically);
    const int result = app.exec();
#ifdef PHOTOCRAP_TESTING
    if (args.contains("--shutdown-test") && !app.property("shutdownChecksPassed").toBool())
        return 3;
#endif
    return result;
}
