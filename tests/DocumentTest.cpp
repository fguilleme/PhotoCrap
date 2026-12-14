#include "Document.h"
#include "DocumentStorage.h"
#include "ImageAlpha.h"
#include "ImagePixels.h"
#include "ImageUtils.h"
#include "ProjectFixture.h"
#include "RawTestImage.h"
#include "RecentFilesManager.h"
#include "ShortcutManager.h"
#include "WorkspaceSettings.h"
#include "filters/BlackWhiteFilter.h"
#include "filters/BlendMath.h"
#include "filters/BrightnessContrastFilter.h"
#include "filters/ChannelMixerFilter.h"
#include "filters/ColorFilter.h"
#include "filters/ColorLookupFilter.h"
#include "filters/CurvesFilter.h"
#include "filters/ExposureFilter.h"
#include "filters/GradientMapFilter.h"
#include "filters/HueSaturationFilter.h"
#include "filters/InvertFilter.h"
#include "filters/LevelsFilter.h"
#include "filters/LightFilter.h"
#include "filters/PhotoFilterFilter.h"
#include "filters/portrait/PortraitRetouch.h"
#include "filters/PosterizeFilter.h"
#include "filters/SelectiveColorFilter.h"
#include "filters/ThresholdFilter.h"
#include "filters/VibranceFilter.h"
#include "storage/ProjectPayloadDevice.h"
#include "storage/ProjectReadIndex.h"
#include "storage/ScratchImageCache.h"
#include "tools/ColorFlood.h"
#include "tools/FloodFill.h"
#include "tools/LayerTransform.h"
#include "tools/RegionHealing.h"
#include "tools/SelectionMove.h"
#include <QBitArray>
#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSettings>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QtTest>
#include <cmath>
#include <limits>

namespace
{
QByteArray filterReference(const char *_accelerate, const char *_portable,
                           const char *_portableX86 = nullptr, const char *_intelMac = nullptr,
                           const char *_accelerateX86 = nullptr)
{
    // Whole-image fixtures capture Qt raster rounding and the existing noise
    // channel order. Keep exact references for the backends that differ.
#if defined(Q_PROCESSOR_X86_64) && defined(PHOTOCRAP_TEST_ACCELERATE)
    if (_accelerateX86)
        return QByteArray(_accelerateX86);
#endif
    Q_UNUSED(_accelerateX86);
#if defined(Q_PROCESSOR_X86_64) && !defined(PHOTOCRAP_TEST_ACCELERATE)
#if defined(Q_OS_MACOS)
    if (_intelMac)
        return QByteArray(_intelMac);
#else
    if (_portableX86)
        return QByteArray(_portableX86);
#endif
#endif
    Q_UNUSED(_portableX86);
    Q_UNUSED(_intelMac);
#ifdef PHOTOCRAP_TEST_ACCELERATE
    Q_UNUSED(_portable);
    return QByteArray(_accelerate);
#else
    Q_UNUSED(_accelerate);
    return QByteArray(_portable);
#endif
}
void compareRasterDigest(const QByteArray &actual, const QByteArray &expected,
                         const char *alternateX86, const char *alternateIntelMac = nullptr)
{
#if defined(Q_PROCESSOR_X86_64) && defined(Q_OS_MACOS) && defined(PHOTOCRAP_TEST_ACCELERATE)
    // Accelerate/Qt raster rounding also differs on Intel binaries under Rosetta.
    if (alternateIntelMac && actual == alternateIntelMac)
        return;
#endif
    Q_UNUSED(alternateIntelMac);
#if defined(Q_PROCESSOR_X86_64) && !defined(Q_OS_MACOS)
    // Hosted x86-64 runners can select different Qt raster routines. Keep
    // both observed exact outputs without weakening the per-pixel ROI checks.
    if (actual == alternateX86)
        return;
#else
    Q_UNUSED(alternateX86);
#endif
    QCOMPARE(actual, expected);
}

QRegion referenceColorFlood(const QImage &_source, const QPoint &_seed, int _tolerance,
                            bool _contiguous)
{
    const QImage image   = _source.convertToFormat(QImage::Format_ARGB32);
    const QRgb   target  = image.pixel(_seed);
    const auto   matches = [&](int _index) {
        const QRgb pixel = image.pixel(_index % image.width(), _index / image.width());
        return qAbs(qRed(pixel) - qRed(target)) <= _tolerance &&
               qAbs(qGreen(pixel) - qGreen(target)) <= _tolerance &&
               qAbs(qBlue(pixel) - qBlue(target)) <= _tolerance &&
               qAbs(qAlpha(pixel) - qAlpha(target)) <= _tolerance;
    };
    QBitArray selected(image.width() * image.height());
    if (_contiguous) {
        QBitArray    seen(selected.size());
        QVector<int> pending{_seed.y() * image.width() + _seed.x()};
        seen.setBit(pending.first());
        while (!pending.isEmpty()) {
            const int index = pending.takeLast();
            if (!matches(index))
                continue;
            selected.setBit(index);
            const int x = index % image.width(), y = index / image.width();
            for (const QPoint next :
                 {QPoint(x - 1, y), QPoint(x + 1, y), QPoint(x, y - 1), QPoint(x, y + 1)})
                if (image.rect().contains(next)) {
                    const int neighbour = next.y() * image.width() + next.x();
                    if (!seen.testBit(neighbour)) {
                        seen.setBit(neighbour);
                        pending.append(neighbour);
                    }
                }
        }
    } else
        for (int i = 0; i < selected.size(); ++i)
            selected.setBit(i, matches(i));
    QRegion result;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width();) {
            while (x < image.width() && !selected.testBit(y * image.width() + x))
                ++x;
            const int first = x;
            while (x < image.width() && selected.testBit(y * image.width() + x))
                ++x;
            if (first < x)
                result |= QRect(first, y, x - first, 1);
        }
    return result;
}
} // namespace

class DocumentTest : public QObject
{
    Q_OBJECT
private slots:
    void transformRetainsNativePixelsAndUndo_data()
    {
        QTest::addColumn<int>("bits");
        QTest::newRow("8-bit") << 8;
        QTest::newRow("16-bit") << 16;
    }
    void transformRetainsNativePixelsAndUndo()
    {
        QFETCH(int, bits);
        Document   d;
        const auto format = bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32;
        QImage     source(96, 72, format);
        source.fill(Qt::transparent);
        const QColor color = QColor::fromRgba64(31337, 10461, 24499, 65535);
        for (int y = 18; y < 42; ++y)
            for (int x = 12; x < 34; ++x)
                source.setPixelColor(x, y, color);
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto path = files.filePath("transform.png");
        QVERIFY(source.save(path));
        QVERIFY(d.newDocument(96, 72, true, bits));
        QVERIFY(d.importLayer(QUrl::fromLocalFile(path)));
        const int  index    = d.activeLayer();
        const auto old      = d.layerImage(index);
        const auto history  = d.historyIndex();
        const auto original = old.pixelColor(22, 30);
        if (bits == 16)
            QCOMPARE(original.rgba64().red(), quint16(31337));
        QVERIFY(d.beginTransform());
        const qreal x = d.transformOptions()["x"].toReal();
        d.setTransformParameter("x", x + 12.);
        QCOMPARE(d.layerImage(index), old);
        d.cancelTransform();
        QCOMPARE(d.historyIndex(), history);
        QVERIFY(d.beginTransform());
        d.setTransformParameter("x", x + 12.);
        QVERIFY(d.applyTransform());
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layerImage(index).pixelColor(34, 30), original);
        QCOMPARE(d.layerImage(index).pixelColor(14, 30).alpha(), 0);
        QVERIFY(d.canRepeatTransform());
        QVERIFY(d.repeatTransform(true));
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.layerImage(d.activeLayer()).pixelColor(46, 30), original);
        d.undo();
        QCOMPARE(d.layers().size(), 2);
        d.undo();
        QCOMPARE(d.layerImage(index), old);
    }
    void transformSelectionAndMask()
    {
        Document d;
        QVERIFY(d.newDocument(120, 90, false));
        d.setTool("ellipticalSelect");
        d.beginStroke(18, 20);
        d.continueStroke(64, 68);
        d.endStroke();
        QVERIFY(d.hasSelection());
        const auto bounds = d.selection();
        const auto image  = d.layerImage(d.activeLayer());
        QVERIFY(d.beginTransform("free", false, true));
        const qreal x = d.transformOptions()["x"].toReal();
        d.setTransformParameter("x", x + 23.);
        QVERIFY(d.applyTransform());
        QCOMPARE(d.selection(), bounds.translated(23, 0));
        QCOMPARE(d.layerImage(d.activeLayer()), image);
        d.undo();
        QCOMPARE(d.selection(), bounds);

        d.deselect();
        d.addLayerMask(false);
        d.setEditingMask(true);
        d.setTool("brush");
        d.setBrushSize(18);
        d.setBrushHardness(1.);
        d.setColor(Qt::white);
        d.beginStroke(42, 43);
        d.endStroke();
        const int index = d.activeLayer();
        QVERIFY(d.maskImage(index).pixelColor(42, 43).red() > 240);
        QVERIFY(d.beginTransform());
        d.setTransformParameter("x", d.transformOptions()["x"].toReal() + 35.);
        QVERIFY(d.applyTransform());
        QCOMPARE(d.maskImage(index).pixelColor(42, 43).red(), 0);
        QVERIFY(d.maskImage(index).pixelColor(77, 43).red() > 240);
        QCOMPARE(d.layerImage(index), image);
    }
    void transformWarpHandlesAndProjectiveGeometry()
    {
        using namespace PhotoCrap::Transform;
        Mapping mapping;
        mapping.source = {0., 0., 100., 100.};
        mapping.quad   = corners(mapping.source);
        mapping.mesh.reset(1, 1);
        QVERIFY(mapping.unchanged());
        mapping.mesh.moveHandle(0, 1, {.33, -.4});
        QVERIFY(!mapping.unchanged());
        QVERIFY(mapping.mesh.sample(.4, 0.).y() < -.1);
        const QPointF sample = mapping.mesh.sample(.4, 0.);
        mapping.mesh.split({.5, .5}, true, true);
        QCOMPARE(mapping.mesh.points.size(), 9);
        QVERIFY(QLineF(mapping.mesh.sample(.4, 0.), sample).length() < .002);
        mapping.mesh.remove(4);
        QCOMPARE(mapping.mesh.points.size(), 4);

        auto quad = dragQuad(mapping.quad, {0., 0.}, {25., 0.}, {50., 50.}, 0, "perspective", true,
                             false, false);
        QCOMPARE(quad[0], QPointF(25., 0.));
        QCOMPARE(quad[1], QPointF(75., 0.));
        QCOMPARE(quad[2], QPointF(100., 100.));
        mapping.mesh = {};
        mapping.quad = quad;
        QTransform matrix;
        QVERIFY(mapping.matrix(matrix));
        QVERIFY(!matrix.isAffine());

        const auto pixel = QRgba64::fromRgba64(31337, 10461, 24499, 65535);
        QImage     native(100, 100, QImage::Format_RGBA64_Premultiplied);
        native.fill(QColor::fromRgba64(pixel));
        QVector<Layer> layers{Layer("Test", native)};
        Job            warp;
        warp.layers         = {0};
        warp.mapping.source = QRectF(native.rect());
        warp.mapping.quad   = corners(warp.mapping.source);
        warp.mapping.mesh.reset(1, 1);
        warp.mapping.mesh.moveHandle(0, 1, {.33, .75});
        QVERIFY(applyLayers(layers, native.size(), native.size(), warp, false));
        const auto warped = layers[0].image.region(native.rect());
        QCOMPARE(warped.format(), native.format());
        QCOMPARE(warped.pixelColor(52, 68).rgba64(), pixel);
        QCOMPARE(warped.pixelColor(52, 5).alpha(), 0);
    }
    void newDocumentsStartWithLogicalUniformPixels_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("transparent");
        QTest::addColumn<QSize>("size");
        for (int bits : {8, 16})
            for (bool transparent : {false, true})
                for (const QSize size : {QSize(1, 1), QSize(517, 523), QSize(6000, 4000)})
                    QTest::newRow(qPrintable(QString("%1-%2-%3-%4")
                                                 .arg(bits)
                                                 .arg(transparent)
                                                 .arg(size.width())
                                                 .arg(size.height())))
                        << bits << transparent << size;
    }
    void newDocumentsStartWithLogicalUniformPixels()
    {
        QFETCH(int, bits);
        QFETCH(bool, transparent);
        QFETCH(QSize, size);
        Document      d;
        QElapsedTimer timer;
        timer.start();
        QVERIFY(d.newDocument(size.width(), size.height(), transparent, bits));
        const auto elapsed = timer.nsecsElapsed();
        if (size == QSize(6000, 4000) && qEnvironmentVariableIsSet("PHOTOCRAP_NEW_DOCUMENT_PROBE"))
            qInfo() << "New 24 MP document bits, transparent, ns:" << bits << transparent
                    << elapsed;
        QCOMPARE(d.width(), size.width());
        QCOMPARE(d.height(), size.height());
        QCOMPARE(d.channelBits(), bits);
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.activeLayer(), 0);
        QCOMPARE(d.historyIndex(), 0);
        QVERIFY(!d.modified());
        QVERIFY(d.projectUrl().isEmpty());
        QCOMPARE(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0));
        const QColor background(transparent ? Qt::transparent : Qt::white);
        const QPoint corner(size.width() - 1, size.height() - 1);
        d.setEyedropperSource(1);
        QCOMPARE(d.sampleToolColor(0, 0), background);
        QCOMPARE(d.sampleToolColor(corner.x(), corner.y()), background);
        const auto stack = d.gpuLayerStack();
        QVERIFY(stack.valid);
        d.setTool("pencil");
        d.setBrushSize(5);
        d.setColor(Qt::blue);
        d.beginStroke(corner.x() + .5, corner.y() + .5);
        d.endStroke();
        QCOMPARE(d.sampleToolColor(corner.x(), corner.y()), QColor(Qt::blue));
        QVERIFY(d.modified());
        QCOMPARE(d.historyIndex(), 1);
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() <= 256 * 256 * (bits == 16 ? 8 : 4));
        d.undo();
        QVERIFY(!d.modified());
        QCOMPARE(d.sampleToolColor(corner.x(), corner.y()), background);
        d.redo();
        QCOMPARE(d.sampleToolColor(corner.x(), corner.y()), QColor(Qt::blue));
        if (!transparent) {
            const auto plane = stack.layers.first().image;
            QCOMPARE(plane.region({corner, QSize(1, 1)}).pixelColor(0, 0), background);
        }
        if (size.width() < 6000) {
            QTemporaryDir directory;
            QVERIFY(directory.isValid());
            const auto url = QUrl::fromLocalFile(directory.filePath("new.pcr"));
            QVERIFY(d.saveProject(url));
            Document loaded;
            QVERIFY(loaded.openFile(url));
            QCOMPARE(loaded.layerImage(0), d.layerImage(0));
            QCOMPARE(loaded.channelBits(), bits);
        }
    }

    void optimizationMemoryAndLatencyProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_OPTIMIZATION_PROBES"))
            QSKIP("Opt-in CPU tools, history and streaming I/O latency/RAM probe.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(2048, 2048, false, bits));
            d.setTool("gradient");
            d.setColor(QColor(25, 72, 186));
            d.setSecondaryColor(QColor(224, 151, 37));
            QElapsedTimer timer;
            timer.start();
            d.beginStroke(0, 0);
            d.continueStroke(2047, 2047);
            d.endStroke();
            const double gradientMs = timer.nsecsElapsed() / 1e6;
            const auto reference = d.gpuLayerStack().layers.first().image.region({0, 0, 256, 256});
            d.setTool("move");
            timer.restart();
            d.beginStroke(0, 0);
            d.continueStroke(17, 19);
            d.cancelStroke();
            const double moveMs = timer.nsecsElapsed() / 1e6;
            d.setTool("pencil");
            d.setBrushSize(3);
            d.setBrushSmoothing(0);
            timer.restart();
            for (int i = 0; i < 40; ++i) {
                d.setColor(QColor((i * 41) % 256, (i * 71) % 256, (i * 103) % 256));
                d.beginStroke(20 + (i % 10) * 12, 20 + (i / 10) * 12);
                d.endStroke();
            }
            const double historyMs = timer.nsecsElapsed() / 1e6;
            const auto   memory    = d.memoryUsage();
            for (int i = 0; i < 40; ++i)
                d.undo();
            QCOMPARE(d.gpuLayerStack().layers.first().image.region({0, 0, 256, 256}), reference);
            for (int i = 0; i < 40; ++i)
                d.redo();
            const auto png =
                QUrl::fromLocalFile(directory.filePath(QString("native-%1.png").arg(bits)));
            timer.restart();
            QVERIFY(d.exportImage(png));
            const double pngMs = timer.nsecsElapsed() / 1e6;
            const auto   project =
                QUrl::fromLocalFile(directory.filePath(QString("native-%1.pcr").arg(bits)));
            timer.restart();
            QVERIFY(d.saveProject(project));
            const double saveMs = timer.nsecsElapsed() / 1e6;
            Document     reopened;
            timer.restart();
            QVERIFY(reopened.openFile(project));
            const double openMs = timer.nsecsElapsed() / 1e6;
            QCOMPARE(reopened.gpuLayerStack().layers.first().image.region({0, 0, 256, 256}),
                     d.gpuLayerStack().layers.first().image.region({0, 0, 256, 256}));
            QJsonObject probe{{"kind", "cpu-tools-history-io"},
                              {"bits", bits},
                              {"width", 2048},
                              {"height", 2048},
                              {"gradient_ms", gradientMs},
                              {"move_cancel_ms", moveMs},
                              {"forty_history_edits_ms", historyMs},
                              {"png_export_ms", pngMs},
                              {"pcr_save_ms", saveMs},
                              {"pcr_open_ms", openMs},
                              {"png_bytes", double(QFileInfo(png.toLocalFile()).size())},
                              {"pcr_bytes", double(QFileInfo(project.toLocalFile()).size())},
                              {"memory_after_edits", QJsonObject::fromVariantMap(memory)}};
            qInfo().noquote() << "PHOTOCRAP_PROBE"
                              << QJsonDocument(probe).toJson(QJsonDocument::Compact);
        }
    }
    void denseOpaqueCoverSkipsHiddenUnsupportedLayers()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(517, 523, false, bits));
            d.addAdjustmentLayer("invert");
            d.setLayerBlend(d.activeLayer(), 1);
            QVERIFY(!d.gpuLayerStack().valid);
            d.addLayer();
            const auto layer = d.activeLayer();
            d.setTool("gradient");
            d.setColor(Qt::red);
            d.setSecondaryColor(Qt::blue);
            d.beginStroke(0, 0);
            d.continueStroke(516, 522);
            d.endStroke();
            auto stack = d.gpuLayerStack();
            QVERIFY(stack.valid);
            QCOMPARE(stack.layers.size(), 1);
            QVERIFY(stack.layers.first().image.knownOpaque());
            QCOMPARE(d.composite(), d.layerImage(layer));
            d.setLayerOpacity(layer, .5);
            QVERIFY(!d.gpuLayerStack().valid);
            d.setLayerOpacity(layer, 1.);
            QVERIFY(d.gpuLayerStack().valid);
            d.addLayerMask();
            d.setEditingMask(true);
            d.setColor(Qt::gray);
            d.fillWithColor(true);
            d.setEditingMask(false);
            QVERIFY(!d.gpuLayerStack().valid);
            d.setMaskEnabled(false);
            QVERIFY(d.gpuLayerStack().valid);
        }
    }
    void gpuBlendTablesKeepDiscontinuousNativeDecisions()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(1200, 128, false, bits));
            const int maximum = bits == 16 ? 65535 : 255;
            for (int mode : {1, 18}) {
                d.setLayerBlend(0, mode);
                d.setLayerOpacity(0, .63);
                const auto stack = d.gpuLayerStack();
                QVERIFY(stack.valid);
                const auto table = QImage(stack.layers.first().blendTable);
                QCOMPARE(table.format(), QImage::Format_RGBA32FPx4);
                QCOMPARE(table.size(), QSize(256, bits == 16 ? 256 : 1));
                const auto key = stack.layers.first().blendTable.cacheKey();
                QCOMPARE(d.gpuLayerStack().layers.first().blendTable.cacheKey(), key);
                const auto upload = table.convertToFormat(QImage::Format_RGBA32FPx4);
                for (int i = 0; i <= maximum; ++i) {
                    const auto raw =
                        reinterpret_cast<const float *>(upload.constScanLine(i / 256)) +
                        4 * (i % 256);
                    const auto stored = table.pixelColor(i % 256, i / 256).rgba64();
                    QCOMPARE(qRound(raw[0] * 65535), int(stored.red()));
                    QCOMPARE(qRound(raw[1] * 65535), int(stored.green()));
                    QCOMPARE(qRound(raw[2] * 65535), int(stored.blue()));
                    QCOMPARE(qRound(raw[3] * 65535), int(stored.alpha()));
                    const double source = (bits == 16 ? i / 257. : double(i)) / 255.;
                    const double base =
                        (bits == 16 ? (maximum - i) / 257. : double(maximum - i)) / 255.;
                    const auto value = table.pixelColor(i % 256, i / 256).rgba64().red();
                    if (mode == 1)
                        QCOMPARE(value, quint16(quint32(source * .63 * 65535.)));
                    else
                        QCOMPARE(value,
                                 quint16(PhotoCrap::Filters::blendChannel(base, source, 18) > .0
                                             ? 65535
                                             : 0));
                }
            }
            d.addAdjustmentLayer("invert");
            d.addLayer();
            d.setColor(Qt::red);
            d.fillWithColor(true);
            d.setLayerBlend(d.activeLayer(), 18);
            QVERIFY(!d.gpuLayerStack().valid); // Never amplify an approximate tonal intermediate.
        }
    }
    void gpuStreamedInputsBoundDeepStackWorkingSet()
    {
        PhotoCrap::Render::LayerStack stack;
        stack.size = {1200, 128};
        stack.bits = 16;
        QImage image(stack.size, QImage::Format_RGBA64_Premultiplied);
        image.fill(Qt::white);
        PhotoCrap::Render::StackLayer layer;
        layer.image   = image;
        layer.opacity = .5;
        for (int i = 0; i < 64; ++i)
            stack.layers.append(layer);
        const QRect visible(QPoint{}, stack.size);
        const auto  retained = PhotoCrap::Render::stackWorkingBytes(stack, visible);
        stack.streamInputs   = true;
        const auto streamed  = PhotoCrap::Render::stackWorkingBytes(stack, visible);
        QVERIFY(streamed * 4 < retained);
        for (int i = 0; i < 64; ++i)
            stack.layers.append(layer);
        QCOMPARE(PhotoCrap::Render::stackWorkingBytes(stack, visible) - streamed,
                 qint64(3 * 64 * 256)); // Only the layer uniforms grow.
    }
    void gpuSharedScratchBoundsLowZoomWorkingSet()
    {
        PhotoCrap::Render::LayerStack stack;
        stack.size         = {6000, 4000};
        stack.bits         = 16;
        stack.displayLevel = 3;
        stack.streamInputs = true;
        PhotoCrap::Render::StackLayer layer;
        layer.image =
            PixelPlane::uniform(stack.size, QImage(1, 1, QImage::Format_RGBA64_Premultiplied));
        stack.layers.append(layer);
        const QRect visible(QPoint{}, stack.size);
        const auto  separate = PhotoCrap::Render::stackWorkingBytes(stack, visible);
        stack.shareScratch   = true;
        const auto shared    = PhotoCrap::Render::stackWorkingBytes(stack, visible);
        QVERIFY(shared * 3 < separate);
        QVERIFY(shared < 320LL * 1024 * 1024);
    }
    void gpuUniformNativePlanesNeedOneTexel()
    {
        using namespace PhotoCrap::Render;
        LayerStack stack;
        stack.size = {128, 64};
        stack.bits = 16;
        QImage image(stack.size, QImage::Format_RGBA64_Premultiplied);
        QImage mask(stack.size, QImage::Format_Grayscale8);
        image.fill(Qt::blue);
        mask.fill(127);
        StackLayer layer;
        layer.image = image;
        layer.mask  = mask;
        stack.layers.append(layer);
        const QRect visible(QPoint{}, stack.size);
        const auto  dense     = stackWorkingBytes(stack, visible);
        stack.layers[0].image = PixelPlane::uniform(stack.size, image.copy(0, 0, 1, 1));
        stack.layers[0].mask  = PixelPlane::uniform(stack.size, mask.copy(0, 0, 1, 1));
        const auto   compact  = stackWorkingBytes(stack, visible);
        const qint64 pixels   = qint64(stack.size.width()) * stack.size.height();
        QCOMPARE(dense - compact, (pixels - 1) * 17);
        // Ping-pong color, display pyramid, two input texels and
        // fixed per-tile buffers. No tone or blend lookup tables are present.
        QCOMPARE(compact, pixels * 32 + (120 * 64 + 2720) * 16 + 17 + 1344);
        stack.layers[0].clipped = true;
        QCOMPARE(stackWorkingBytes(stack, visible), compact + pixels * 2);
        stack.layers[0].clipped = false;
        stack.streamInputs = true;
        QCOMPARE(stackWorkingBytes(stack, visible), compact);
        stack.layers[0].image = image;
        QCOMPARE(stackWorkingBytes(stack, visible), compact + (pixels - 1) * 16);

        stack.size            = {1024, 64};
        stack.layers[0].image = PixelPlane::uniform(stack.size, image.copy(0, 0, 1, 1));
        stack.layers[0].mask  = PixelPlane::uniform(stack.size, mask.copy(0, 0, 1, 1));
        const QRect whole(QPoint{}, stack.size);
        const QRect first(0, 0, 512, 64), second(512, 0, 512, 64);
        // Both tiles have the same horizontal target sizes at every zoom level.
        const qint64 sharedReduction = qint64(272 + 136 + 68 + 34) * 64 * 16;
        QCOMPARE(stackWorkingBytes(stack, first) + stackWorkingBytes(stack, second) -
                     stackWorkingBytes(stack, whole),
                 64 + sharedReduction);
        stack.streamInputs = false;
        QCOMPARE(stackWorkingBytes(stack, first) + stackWorkingBytes(stack, second) -
                     stackWorkingBytes(stack, whole),
                 64 + sharedReduction + 17);
    }
    void gpuMotionBlurBudgetsOneSpatialTarget()
    {
        using namespace PhotoCrap::Render;
        LayerStack stack;
        stack.size = {128, 64};
        StackLayer layer;
        layer.spatial.type = SpatialFilter::Motion;
        stack.layers       = {layer};
        const QRect  visible(QPoint{}, stack.size);
        const qint64 pixels = qint64(visible.width()) * visible.height();
        for (int bits : {8, 16}) {
            stack.bits                   = bits;
            stack.layers[0].spatial.type = SpatialFilter::Motion;
            const auto motion            = stackWorkingBytes(stack, visible);
            stack.layers[0].spatial.type = SpatialFilter::Box;
            QCOMPARE(stackWorkingBytes(stack, visible) - motion,
                     pixels * (bits == 16 ? 16 : 4) + 96);
        }
    }
    void gpuRetainedTablesAreBudgetedOncePerCanvas()
    {
        using namespace PhotoCrap::Render;
        LayerStack stack;
        stack.size = {1537, 96};
        stack.bits = 16;
        StackLayer layer;
        layer.tonal  = true;
        stack.layers = {layer, layer};
        const QRect visible(QPoint{}, stack.size);
        const auto  baseline = stackWorkingBytes(stack, visible);
        QImage      table(256, 256, QImage::Format_RGBA64_Premultiplied);
        QImage      blend(256, 256, QImage::Format_RGBA32FPx4);
        stack.layers[0].toneTable = stack.layers[1].toneTable = table;
        stack.layers[0].blendTable = stack.layers[1].blendTable = blend;
        QCOMPARE(stackWorkingBytes(stack, visible) - baseline, 2 * 256 * 256 * qint64(16));
    }
    void gpuStackSnapshotsKeepPixelsAndRejectUnsupportedEffects()
    {
        Document d;
        QVERIFY(d.newDocument(1200, 128, false, 16));
        const auto initial = d.gpuLayerStack();
        QVERIFY(initial.valid);
        QCOMPARE(initial.bits, 16);
        const auto oldKey = initial.layers.first().image.regionKey({0, 0, 256, 128});
        d.setTool("pencil");
        d.setBrushSize(4);
        d.setColor(Qt::red);
        d.beginStroke(12, 12);
        d.endStroke();
        const auto changed = d.gpuLayerStack();
        QCOMPARE(initial.layers.first().image.regionKey({0, 0, 256, 128}), oldKey);
        QVERIFY(changed.layers.first().image.regionKey({0, 0, 256, 128}) != oldKey);
        QCOMPARE(changed.layers.first().image.regionKey({512, 0, 256, 128}),
                 initial.layers.first().image.regionKey({512, 0, 256, 128}));
        QVERIFY(PhotoCrap::Render::stackWorkingBytes(changed, {0, 0, 512, 128}) > 0);
        QCOMPARE(PhotoCrap::Render::stackWorkingBytes(changed, {}), qint64(0));
        d.addAdjustmentLayer("solidColor");
        QVERIFY(d.gpuLayerStack().valid);
        d.addAdjustmentLayer("boxBlur");
        QVERIFY(d.gpuLayerStack().valid);
        QVERIFY(d.gpuLayerStack().halo > 0);
        d.addAdjustmentLayer("invert");
        d.setLayerBlend(d.activeLayer(), 1);
        QVERIFY(!d.gpuLayerStack().valid);
        d.setLayerVisible(d.activeLayer(), false);
        QVERIFY(d.gpuLayerStack().valid);
        d.setDisplayChannel(1);
        QVERIFY(!d.gpuLayerStack().valid);
    }

    void gpuChannelTablesPreserveNativePrecisionAndCache()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(16, 16, false, bits));
            d.addAdjustmentLayer("invert");
            const auto table = d.gpuLayerStack().layers.last().toneTable;
            QCOMPARE(table.size(), QSize(256, bits == 16 ? 256 : 1));
            const auto native = table.pixelColor(200, 0).rgba64();
            QCOMPARE(native.red(), ushort(bits == 16 ? 65535 - 200 : (255 - 200) * 257));
            const auto key = table.cacheKey();
            d.setLayerOpacity(d.activeLayer(), .42);
            QCOMPARE(d.gpuLayerStack().layers.last().toneTable.cacheKey(), key);
            d.addAdjustmentLayer("exposure");
            QVERIFY(!d.gpuLayerStack().layers.last().toneTable.isNull());
            d.undo();
            QCOMPARE(d.gpuLayerStack().layers.last().toneTable.cacheKey(), key);
            d.addAdjustmentLayer("channelMixer");
            const auto analytic = d.gpuLayerStack().layers.last();
            QVERIFY(analytic.tonal);
            QVERIFY(!analytic.needsColorInput());
            QVERIFY(analytic.toneTable.isNull());
        }
    }

    void emptyLayersDoNotCreateGpuPasses()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16, false));
        for (int i = 0; i < 30; ++i)
            d.addLayer();
        QCOMPARE(d.gpuLayerStack().layers.size(), qsizetype(1));
        QVERIFY(d.newDocument(16, 16, true));
        QCOMPARE(d.gpuLayerStack().layers.size(), qsizetype(1));
        QVERIFY(d.gpuLayerStack().layers.first().reset);
    }

    void clippedAdjustmentsWithoutABaseKeepTheGpuStack()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32, false));
        d.addLayer();
        d.setColor(QColor(84, 103, 218, 170));
        d.fillWithColor(true);
        d.addAdjustmentLayer("invert");
        d.setLayerBlend(d.activeLayer(), 1);
        d.setClippingMask(true);
        QVERIFY(!d.gpuLayerStack().valid);
        d.setLayerVisible(1, false);
        const auto stack = d.gpuLayerStack();
        QVERIFY(stack.valid);
        QCOMPARE(stack.layers.size(), qsizetype(1));
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
    }

    void initTestCase()
    {
        // Match the smallest GitHub runners and catch nested global-pool waits.
        QThreadPool::globalInstance()->setMaxThreadCount(2);
    }

    void equalSizeImportsPreserveNativeTransparentPixels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            QImage image(113, 79,
                         bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                    : QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor(37, 129, 201, 117));
            image.setPixelColor(55, 30, Qt::transparent);
            image.setColorSpace(QColorSpace::SRgb);
            const auto url =
                QUrl::fromLocalFile(directory.filePath(QString("import-%1.png").arg(bits)));
            QVERIFY(image.save(url.toLocalFile()));
            // PNG's premultiplication round-trip is the independent input reference.
            const auto decoded = QImage(url.toLocalFile()).convertToFormat(image.format());
            Document   d;
            QVERIFY(d.newDocument(image.width(), image.height(), true, bits));
            QVERIFY(d.importLayer(url));
            QCOMPARE(d.channelBits(), bits);
            const auto actual = d.layerImage(d.activeLayer());
            QCOMPARE(actual.format(), image.format());
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    QCOMPARE(actual.pixelColor(x, y), decoded.pixelColor(x, y));
            d.setColor(Qt::red);
            d.setBrushSize(8);
            d.beginStroke(20, 20);
            d.endStroke();
            d.undo();
            QCOMPARE(d.layerImage(d.activeLayer()), actual);
        }
    }

    void denseTwentyFourMegapixelPlanesSurviveOffloadAndReload()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_DENSE_MEMORY_TEST"))
            QSKIP("Set PHOTOCRAP_DENSE_MEMORY_TEST=1 for the four-plane 24 MP memory benchmark.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QStorageInfo(directory.path()).bytesAvailable() > 4LL * 1024 * 1024 * 1024);
        QImage source(6000, 4000, QImage::Format_RGBA64_Premultiplied);
        for (int y = 0; y < source.height(); ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(source.scanLine(y));
            for (int x = 0; x < source.width(); ++x)
                row[x] = QRgba64::fromRgba64(ushort(1000 + (x * 13 + y * 7) % 60000),
                                             ushort(2000 + (x * 5 + y * 19) % 60000),
                                             ushort(3000 + (x * 3 + y * 11) % 60000), 65535);
        }
        auto       expected = source.copy({90, 90, 20, 20});
        const auto url      = QUrl::fromLocalFile(directory.filePath("dense.png"));
        QVERIFY(source.save(url.toLocalFile()));
        source = {};
        Document d;
        QVERIFY(d.openFile(url));
        QCOMPARE(d.channelBits(), 16);
        for (int i = 0; i < 3; ++i)
            QVERIFY(d.importLayer(url));
        QCOMPARE(d.layers().size(), 4);
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() > 700LL * 1024 * 1024);
        const auto original = d.gpuLayerStack();
        QVERIFY(original.valid);
        const auto imported = original.layers.last().image.region({90, 90, 20, 20});
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x)
                QCOMPARE(imported.pixelColor(x, y), expected.pixelColor(x, y));
        // Compare the stored plane's metadata as well as pixels across offload,
        // rather than assuming the PNG loader leaves untagged metadata unchanged.
        expected = imported;
        d.configureScratchCache(directory.path(), 2LL * 1024 * 1024 * 1024);
        d.configurePlaneRamMiB(0);
        QTRY_COMPARE_WITH_TIMEOUT(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0), 120000);
        qInfo() << "Dense 24 MP x 4 offloaded planes" << d.memoryUsage() << d.scratchCacheUsage();
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() <= 1024LL * 1024);
        QCOMPARE(d.gpuLayerStack().layers.last().image.region({100, 100, 1, 1}).pixelColor(0, 0),
                 QColor(Qt::red));
        d.undo();
        QCOMPARE(d.gpuLayerStack().layers.last().image.region({90, 90, 20, 20}), expected);
        d.redo();
        QCOMPARE(d.gpuLayerStack().layers.last().image.region({100, 100, 1, 1}).pixelColor(0, 0),
                 QColor(Qt::red));
        QCOMPARE(original.layers.last().image.region({90, 90, 20, 20}), expected);
        const auto project = QUrl::fromLocalFile(directory.filePath("dense.pcr"));
        QVERIFY(d.saveProject(project));
        d.clearScratchCache();
        Document loaded;
        QVERIFY(loaded.openFile(project));
        QCOMPARE(loaded.layers().size(), 4);
        QCOMPARE(loaded.channelBits(), 16);
        const auto planes = loaded.gpuLayerStack();
        QVERIFY(planes.valid);
        QCOMPARE(planes.layers.size(), 1); // Only the edited opaque cover needs rendering.
        QCOMPARE(planes.layers.last().image.region({100, 100, 1, 1}).pixelColor(0, 0),
                 QColor(Qt::red));
        // Inspect the saved lower plane too: render snapshots deliberately omit
        // layers hidden behind the dense opaque cover.
        for (int i = 1; i < 4; ++i)
            loaded.setLayerVisible(i, false);
        const auto bottom = loaded.gpuLayerStack();
        QVERIFY(bottom.valid);
        QCOMPARE(bottom.layers.first().image.region({90, 90, 20, 20}), expected);
        loaded.setLayerVisible(3, true);
        QCOMPARE(
            loaded.gpuLayerStack().layers.last().image.region({100, 100, 1, 1}).pixelColor(0, 0),
            QColor(Qt::red));
    }

    void denseProjectPhaseProbe()
    {
        const QString phase = qEnvironmentVariable("PHOTOCRAP_PROJECT_BAND_PHASE");
        const QString path  = qEnvironmentVariable("PHOTOCRAP_PROJECT_BAND_PATH");
        if ((phase != "save" && phase != "open") || path.isEmpty())
            QSKIP("Run from the dense optimization probe.");
        const auto project = QUrl::fromLocalFile(path);
        Document   document;
        document.setBackgroundEditThreshold(-1);
        QElapsedTimer timer;
        if (phase == "save") {
            QVERIFY(document.newDocument(6000, 4000, false, 16));
            document.setTool("gradient");
            document.setColor(QColor(110, 70, 25));
            document.setSecondaryColor(QColor(25, 80, 165));
            document.beginStroke(10, 10);
            document.continueStroke(5900, 3900);
            document.endStroke();
            document.setTool("pencil");
            document.setBrushSize(7);
            for (int i = 0; i < 3; ++i) {
                document.duplicateLayer();
                document.setColor(QColor(200 + i, 25 + i, 30));
                document.beginStroke(100, 100);
                document.endStroke();
            }
            QCOMPARE(document.layers().size(), 4);
            timer.start();
            QVERIFY(document.saveProject(project));
        } else {
            timer.start();
            QVERIFY(document.openFile(project));
        }
        const double ms = timer.nsecsElapsed() / 1e6;
        QCOMPARE(document.layers().size(), 4);
        QCOMPARE(document.channelBits(), 16);
        const auto stack = document.gpuLayerStack();
        QVERIFY(stack.valid && !stack.layers.isEmpty());
        QCOMPARE(stack.layers.constLast().image.region({100, 100, 1, 1}).pixelColor(0, 0),
                 QColor(202, 27, 30));
        const QJsonObject probe{{"kind", "project-phase"},
                                {"phase", phase},
                                {"elapsed_ms", ms},
                                {"file_bytes", double(QFileInfo(path).size())},
                                {"memory", QJsonObject::fromVariantMap(document.memoryUsage())}};
        qInfo().noquote() << "PHOTOCRAP_PROBE"
                          << QJsonDocument(probe).toJson(QJsonDocument::Compact);
    }

    void tiledHistorySurvivesEvictionAndCacheClearing()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(2048, 1024, false, 16));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        const QImage painted = d.composite();
        QVERIFY(d.memoryUsage()["historyBytes"].toLongLong() <= 256LL * 256 * 8);
        d.configureScratchCache(directory.path(), 64LL * 1024 * 1024);
        d.configurePlaneRamMiB(0);
        QTRY_VERIFY_WITH_TIMEOUT(d.scratchCacheUsage()["diskBytes"].toLongLong() > 0, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0), 10000);
        d.clearScratchCache();
        d.undo();
        QCOMPARE(d.composite().pixelColor(100, 100), QColor(Qt::white));
        d.redo();
        QCOMPARE(d.composite(), painted);
        const auto url = QUrl::fromLocalFile(directory.filePath("tiled.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        QCOMPARE(loaded.composite(), painted);
        d.beginStroke(200, 100);
        d.endStroke();
        QVERIFY(d.composite() != painted);
        d.undo();
        QCOMPARE(d.composite(), painted);
    }
    void onePixelDocumentCanBePaintedRepeatedly()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(1, 1, true, bits));
            d.setTool("brush");
            d.setBrushHardness(1);
            d.setBrushSize(10);
            d.setColor(Qt::red);
            d.beginStroke(0, 0);
            d.endStroke();
            const auto red = d.composite();
            QCOMPARE(red.pixelColor(0, 0), QColor(Qt::red));
            d.setColor(Qt::blue);
            d.beginStroke(0, 0);
            d.endStroke();
            const auto blue = d.composite();
            QCOMPARE(blue.pixelColor(0, 0), QColor(Qt::blue));
            QCOMPARE(d.historyIndex(), 2);
            d.undo();
            QCOMPARE(d.composite(), red);
            d.redo();
            QCOMPARE(d.composite(), blue);
        }
    }
    void largeEditablePlanesAllocateOnlyTouchedTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.beginStroke(100, 100);
        d.endStroke();
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 256LL * 256 * 8);
        d.addLayerMask();
        d.setColor(Qt::black);
        d.beginStroke(100, 100);
        d.endStroke();
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 256LL * 256 * 9);
        d.undo();
        d.redo();
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 256LL * 256 * 9);
    }
    void regionalLayerImportMatchesIndependentFullCanvasPainting()
    {
        QTemporaryDir directory;
        for (int documentBits : {8, 16})
            for (int imageBits : {8, 16})
                for (bool retina : {false, true})
                    for (const QSize size : {QSize(1, 1), QSize(33, 27), QSize(80, 60),
                                             QSize(139, 97), QSize(800, 600)}) {
                        QImage source(size, imageBits == 16 ? QImage::Format_RGBA64_Premultiplied
                                                            : QImage::Format_ARGB32_Premultiplied);
                        source.setColorSpace(QColorSpace::DisplayP3);
                        for (int y = 0; y < size.height(); ++y)
                            for (int x = 0; x < size.width(); ++x)
                                source.setPixelColor(
                                    x, y,
                                    QColor::fromRgba64(ushort(x * 439), ushort(y * 587),
                                                       ushort(x * 217 + y * 113),
                                                       ushort(25000 + (x + y) % 40000)));
                        const auto path =
                            directory.filePath(retina ? "import@2x.png" : "import.png");
                        QVERIFY(source.save(path));
                        QImageReader reader(path);
                        reader.setAutoTransform(true);
                        QImage decoded = reader.read();
                        QVERIFY(!decoded.isNull());
                        decoded.convertToColorSpace(QColorSpace::SRgb);
                        decoded.convertTo(ImageUtils::workingFormat(decoded));
                        if (retina)
                            QCOMPARE(decoded.devicePixelRatio(), 2.);
                        const auto format   = qMax(documentBits, imageBits) == 16
                                                  ? QImage::Format_RGBA64_Premultiplied
                                                  : QImage::Format_ARGB32_Premultiplied;
                        QImage     expected = ImageUtils::blank({80, 60}, format);
                        QPainter   painter(&expected);
                        painter.drawImage((80 - decoded.width()) / 2, (60 - decoded.height()) / 2,
                                          decoded);
                        painter.end();
                        Document d;
                        d.setBackgroundEditThreshold(-1);
                        QVERIFY(d.newDocument(80, 60, true, documentBits));
                        QVERIFY(d.importLayer(QUrl::fromLocalFile(path)));
                        QCOMPARE(d.layerImage(d.activeLayer()), expected);
                        QCOMPARE(d.historyIndex(), 1);
                        d.undo();
                        QCOMPARE(d.layers().size(), 1);
                        d.redo();
                        QCOMPARE(d.layerImage(d.activeLayer()), expected);
                    }
    }
    void smallImportIntoLargeDocumentAllocatesOnlyItsNativeTiles()
    {
        QTemporaryDir directory;
        const auto    path = directory.filePath("small.png");
        QImage        source(33, 27, QImage::Format_RGBA64_Premultiplied);
        source.fill(QColor::fromRgba64(14321, 32123, 54321, 41234));
        source.setColorSpace(QColorSpace::SRgb);
        QVERIFY(source.save(path));
        Document d;
        d.setBackgroundEditThreshold(-1);
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        QVERIFY(d.importLayer(QUrl::fromLocalFile(path)));
        const auto usage = d.memoryUsage();
        qInfo() << "Small imported image in 24 MP / 16 bit:" << usage;
        QVERIFY(usage["layerBytes"].toLongLong() <= 256LL * 256 * 8 + 32);
        QVERIFY(usage["tileHeapBytes"].toLongLong() <= 256LL * 256 * 8);
        QCOMPARE(d.historyIndex(), 1);
        d.undo();
        QCOMPARE(d.layers().size(), 1);
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 32);
        d.redo();
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 256LL * 256 * 8 + 32);
    }
    void sparseDocumentDepthChangesKeepNativeTileFootprintsAndMasks()
    {
        Document d;
        d.setBackgroundEditThreshold(-1);
        QVERIFY(d.newDocument(6000, 4000, true, 8));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        for (int i = 0; i < 5; ++i)
            d.addLayer();
        d.setColor(Qt::blue);
        d.beginStroke(400, 100);
        d.endStroke();
        d.addLayerMask();
        d.setColor(Qt::black);
        d.beginStroke(400, 100);
        d.endStroke();
        d.setEditingMask(false);
        const auto before  = d.gpuLayerStack();
        const auto maskKey = before.layers.last().mask.cacheKey();
        const int  history = d.historyIndex();
        QVERIFY(d.setChannelBits(16));
        const auto converted = d.gpuLayerStack();
        QVERIFY(converted.valid);
        QCOMPARE(d.channelBits(), 16);
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(converted.layers.size(), before.layers.size());
        QCOMPARE(converted.layers.last().mask.cacheKey(), maskKey);
        for (int i = 0; i < converted.layers.size(); ++i)
            for (const QRect area :
                 {QRect(90, 90, 32, 32), QRect(390, 90, 32, 32), QRect(5000, 3000, 1, 1)})
                QCOMPARE(converted.layers[i].image.region(area),
                         before.layers[i].image.region(area).convertToFormat(
                             QImage::Format_RGBA64_Premultiplied));
        qInfo() << "Sparse 24 MP depth conversion:" << d.memoryUsage();
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 2LL * 256 * 256 * 8 + 256 * 256 + 64);
        d.undo();
        QCOMPARE(d.channelBits(), 8);
        QCOMPARE(d.gpuLayerStack().layers.last().image.cacheKey(),
                 before.layers.last().image.cacheKey());
        d.redo();
        QCOMPARE(d.channelBits(), 16);
        QCOMPARE(d.gpuLayerStack().layers.last().image.cacheKey(),
                 converted.layers.last().image.cacheKey());
        QVERIFY(d.setChannelBits(8));
        QCOMPARE(d.gpuLayerStack().layers.last().mask.cacheKey(), maskKey);
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 2LL * 256 * 256 * 4 + 256 * 256 + 64);
    }
    void sparseLargeProjectReloadPreservesCompactTileFootprints()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.setTool("brush");
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.setColor(Qt::red);
        d.beginStroke(100, 100);
        d.endStroke();
        d.addLayerMask();
        d.setColor(Qt::black);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto   expectedMask = d.maskImage(0);
        const auto   expected     = d.composite();
        const qint64 budget       = 256LL * 256 * 9;
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= budget);
        const auto url = QUrl::fromLocalFile(directory.filePath("sparse.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        qInfo() << "Reloaded 24 MP / 16 bit with painted white mask:" << loaded.memoryUsage();
        QVERIFY(loaded.memoryUsage()["layerBytes"].toLongLong() <= budget);
        QCOMPARE(loaded.composite(), expected);
        QCOMPARE(loaded.maskImage(0), expectedMask);
        QCOMPARE(loaded.channelBits(), 16);
        loaded.configureScratchCache(directory.filePath("scratch"), 8 * 1024 * 1024);
        loaded.configurePlaneRamMiB(0);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0),
                                  10000);
        loaded.clearScratchCache();
        loaded.setEditingMask(true);
        loaded.setTool("brush");
        loaded.setBrushSize(12);
        loaded.setColor(Qt::black);
        loaded.beginStroke(400, 100);
        loaded.endStroke();
        QVERIFY(loaded.maskImage(0) != expectedMask);
        loaded.undo();
        QCOMPARE(loaded.maskImage(0), expectedMask);
        loaded.redo();
        QVERIFY(loaded.maskImage(0) != expectedMask);
        QVERIFY(loaded.memoryUsage()["layerBytes"].toLongLong() <= budget + 256LL * 256);
    }
    void refusedTileOffloadKeepsEditableHistoryInMemory()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(1024, 512, false, 16));
        d.setColor(Qt::red);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto painted = d.composite();
        d.configureScratchCache(directory.path(), 1);
        d.configurePlaneRamMiB(0);
        QTRY_VERIFY_WITH_TIMEOUT(!d.scratchCacheUsage()["error"].toString().isEmpty(), 10000);
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() > 0);
        QCOMPARE(d.composite(), painted);
        d.undo();
        QCOMPARE(d.composite().pixelColor(100, 100), QColor(Qt::white));
        d.redo();
        QCOMPARE(d.composite(), painted);
    }
    void layerStorageDistinguishesColorPixelsSourcesAndMasks()
    {
        constexpr qint64 pixels = 6000LL * 4000;
        QCOMPARE(DocumentStorage::estimateBytes(6000, 4000, 3, 1, 16), pixels * 25);
        QCOMPARE(DocumentStorage::estimateBytes(6000, 4000, 3, 1, 8), pixels * 13);
        // Fifty adjustments hold masks, not fifty full RGBA64 images.
        QVERIFY(DocumentStorage::estimateBytes(6000, 4000, 1, 50, 16) <
                DocumentStorage::MaxLayerBytes);
        QCOMPARE(DocumentStorage::estimateBytes(3, 2, 0, 1, 16), qint64(8));
        QCOMPARE(DocumentStorage::estimateBytes(8192, 4096, 8, 0, 16),
                 DocumentStorage::MaxLayerBytes);
        QVERIFY(DocumentStorage::estimateBytes(8192, 4096, 8, 1, 16) >
                DocumentStorage::MaxLayerBytes);
    }
    void largeSixteenBitFrequencyLayersCanBeDuplicatedAndMasked()
    {
        Document   d;
        QSignalSpy errors(&d, &Document::errorOccurred);
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.addFrequencySeparation(4);
        QCOMPARE(d.layers().size(), 3);
        d.duplicateLayer();
        QCOMPARE(d.layers().size(), 4);
        d.addLayerMask();
        QVERIFY(d.layers().first().toMap().value("hasMask").toBool());
        QVERIFY(errors.isEmpty());
        d.undo();
        QVERIFY(!d.layers().first().toMap().value("hasMask").toBool());
        d.undo();
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.channelBits(), 16);
    }
    void layerStorageLimitRejectsBeforeChangingDocument()
    {
        Document d;
        QVERIFY(d.newDocument(8192, 4096, true, 16));
        for (int i = 1; i < 8; ++i)
            d.duplicateLayer();
        QCOMPARE(d.layers().size(), 8);
        const auto history = d.history();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.duplicateLayer();
        QCOMPARE(d.layers().size(), 8);
        QCOMPARE(errors.size(), 1);
        QVERIFY(errors.last().first().toString().contains("2304"));
        QVERIFY(errors.last().first().toString().contains("2048"));
        d.addLayerMask();
        QVERIFY(d.layers().first().toMap().value("hasMask").toBool());
        QCOMPARE(errors.size(), 1); // A uniform mask needs no full-sized plane.
        const auto compactHistory = d.history();
        d.setTool("brush");
        d.setColor(Qt::black);
        d.beginStroke(10, 10);
        d.endStroke();
        QCOMPARE(errors.size(), 2); // Materializing it must respect the budget.
        QCOMPARE(d.history(), compactHistory);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 1);
        d.undo();
        QCOMPARE(d.history().mid(0, history.size()), history);
        // Replacing the large document must not inherit its storage budget.
        QVERIFY(d.newDocument(8, 8));
        d.addLayer();
        QCOMPARE(d.layers().size(), 2);
    }
    void projectStoragePreflightCountsPlanesAndPreservesOpenDocument()
    {
        QTemporaryDir dir;
        Document      d;
        QVERIFY(d.newDocument(8, 8));
        const auto original = d.composite();
        QSignalSpy errors(&d, &Document::errorOccurred);
        auto       writeProject = [&](const QJsonArray &_layers) {
            QFile file(dir.filePath("budget.pcr"));
            if (!file.open(QIODevice::WriteOnly))
                return QUrl{};
            const QJsonObject root{{"format", "PhotoCrap"}, {"version", 6},
                                   {"width", 8192},         {"height", 4096},
                                   {"channelBits", 16},     {"layers", _layers}};
            file.write(QJsonDocument(root).toJson());
            return QUrl::fromLocalFile(file.fileName());
        };
        QJsonArray pixels;
        for (int i = 0; i < 9; ++i)
            pixels.append(QJsonObject{{"kind", "pixel"}, {"png", "not-a-png"}});
        QVERIFY(!d.openFile(writeProject(pixels)));
        QCOMPARE(errors.size(), 1);
        // Storage rejection precedes decoding the deliberately invalid images.
        QVERIFY(errors.last().first().toString().contains("2304"));
        QCOMPARE(d.composite(), original);
        QCOMPARE(d.channelBits(), 8);
        QJsonArray groups;
        for (int i = 0; i < 512; ++i)
            groups.append(QJsonObject{
                {"kind", "group"}, {"opacity", 1}, {"blend", 0}, {"groupId", QString::number(i)}});
        QVERIFY(d.openFile(writeProject(groups)));
        QCOMPARE(d.layers().size(), 512);
        QVERIFY(d.setChannelBits(8));
        QVERIFY(d.setChannelBits(16));
        d.addLayer();
        QCOMPARE(d.layers().size(), 512);
        QVERIFY(errors.last().first().toString().contains("513"));
    }

    void populatedLayerStackComposition_data()
    {
        QTest::addColumn<int>("bits");
        QTest::newRow("8-bit") << 8;
        QTest::newRow("16-bit") << 16;
    }
    void populatedLayerStackComposition()
    {
        QFETCH(int, bits);
        Document d;
        QVERIFY(d.newDocument(1024, 512, true, bits));
        constexpr int layerCount = 64;
        for (int i = 0; i < layerCount; ++i) {
            if (i)
                d.addLayer();
            d.fillSelectedWithColor(
                QColor::fromRgba64(1234 + i * 997, 63212 - i * 691, 9247 + i * 811, 43111));
            d.setLayerOpacity(i, .2 + (i % 7) * .1);
            if (i % 2 == 0) {
                d.addLayerMask();
                d.setEditingMask(false);
            }
        }
        const qint64 planeBytes = qint64(d.width()) * d.height() * bits / 2;
        QCOMPARE(d.memoryUsage()["reservedLayerBytes"].toLongLong(), planeBytes * layerCount);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), layerCount / 2);
        const auto reference = [&] {
            QImage   expected = ImageUtils::blank(QSize(d.width(), d.height()),
                                                  bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                                             : QImage::Format_ARGB32_Premultiplied);
            QPainter painter(&expected);
            for (int i = 0; i < layerCount; ++i) {
                const auto layer = d.layers()[layerCount - 1 - i].toMap();
                painter.setOpacity(layer["opacity"].toDouble());
                painter.drawImage(0, 0, d.layerImage(i));
            }
            painter.end();
            return expected;
        };
        const QImage  source      = d.layerImage(layerCount - 1);
        const auto    sourceKey   = d.layerPixelVersion(layerCount - 1);
        const auto    exportedKey = source.cacheKey();
        QElapsedTimer timer;
        timer.start();
        const QImage before = d.composite();
        qInfo() << layerCount << "populated layers /" << bits << "bit: composition"
                << timer.elapsed() << "ms, stored bytes" << d.memoryUsage()["layerBytes"];
        QCOMPARE(before, reference());
        QCOMPARE(d.layerPixelVersion(layerCount - 1), sourceKey);
        d.setTool("brush");
        d.setBrushSize(11);
        d.setBrushHardness(1);
        d.setColor(QColor("#f35a21"));
        d.beginStroke(510, 250);
        d.endStroke();
        const QImage after = d.composite();
        QCOMPARE(after, reference());
        QCOMPARE(source.cacheKey(), exportedKey);
        QVERIFY(d.layerPixelVersion(layerCount - 1) != sourceKey);
        d.undo();
        QCOMPARE(d.composite(), before);
        d.redo();
        QCOMPARE(d.composite(), after);
    }
    void hundredsOfLargeLayersStayCompactAfterReload()
    {
        QTemporaryDir dir;
        Document      d;
        QSignalSpy    errors(&d, &Document::errorOccurred);
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        const qint64  baseBytes       = d.memoryUsage()["layerBytes"].toLongLong();
        const qint64  baseReservation = d.memoryUsage()["reservedLayerBytes"].toLongLong();
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 150; ++i) {
            d.addLayer();
            d.addLayerMask();
        }
        for (int i = 0; i < 150; ++i) {
            d.addAdjustmentLayer("light");
            d.setLayerVisible(d.activeLayer(), false);
        }
        QCOMPARE(d.layers().size(), 301);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 450);
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() < baseBytes + 16 * 1024);
        QCOMPARE(d.memoryUsage()["reservedLayerBytes"].toLongLong(), baseReservation);
        QCOMPARE(d.memoryUsage()["historyBytes"].toLongLong(), qint64(0));
        QVERIFY(errors.isEmpty());
        qInfo() << "301 layers / 24 MP / 16 bit: creation" << timer.elapsed() << "ms, stored bytes"
                << d.memoryUsage()["layerBytes"];
        const auto project = QUrl::fromLocalFile(dir.filePath("many.pcr"));
        QVERIFY(d.saveProject(project));
        QVERIFY(QFileInfo(project.toLocalFile()).size() < 2 * 1024 * 1024);
        Document loaded;
        QVERIFY(loaded.openFile(project));
        QCOMPARE(loaded.layers().size(), 301);
        QCOMPARE(loaded.channelBits(), 16);
        // The uniform full-size background is compacted on save as well.
        QCOMPARE(loaded.memoryUsage()["compactPlanes"].toInt(), 451);
        QVERIFY(loaded.memoryUsage()["layerBytes"].toLongLong() < baseBytes + 16 * 1024);
        QCOMPARE(loaded.maskImage(1, QSize(12, 12)).pixelColor(5, 5), QColor(Qt::white));
        QCOMPARE(loaded.layerImage(1, QSize(12, 12)).pixelColor(5, 5).alpha(), 0);
    }
    void simplePaintToolsUseSparseCoverage_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("mask");
        for (const auto &tool :
             {QStringLiteral("brush"), QStringLiteral("pencil"), QStringLiteral("eraser")})
            for (int bits : {8, 16})
                for (bool mask : {false, true})
                    QTest::newRow(qPrintable(QString("%1-%2-%3").arg(tool).arg(bits).arg(mask)))
                        << tool << bits << mask;
    }
    void simplePaintToolsUseSparseCoverage()
    {
        QFETCH(QString, tool);
        QFETCH(int, bits);
        QFETCH(bool, mask);
        Document d;
        QVERIFY(d.newDocument(1024, 768, true, bits));
        d.addLayer();
        if (tool == "eraser")
            d.fillSelectedWithColor(Qt::blue);
        if (mask)
            d.addLayerMask(tool != "eraser");
        d.setTool(tool);
        d.setColor(mask ? QColor(Qt::black) : QColor(Qt::red));
        d.setBrushSize(13);
        d.setBrushFlow(.45);
        d.setBrushOpacity(.7);
        const auto image = [&] {
            return mask ? d.maskImage(d.activeLayer()) : d.layerImage(d.activeLayer());
        };
        const QImage before  = image();
        const int    history = d.historyIndex();
        d.beginStroke(255.5, 255.5);
        d.continueStroke(301.5, 280.5);
        QCOMPARE(d.memoryUsage()["strokeCoverageTiles"].toInt(), 4);
        QVERIFY(d.memoryUsage()["strokeCoverageBytes"].toLongLong() <= 4LL * 256 * 256 * bits / 2);
        d.cancelStroke();
        QCOMPARE(image(), before);
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
        d.beginStroke(255.5, 255.5);
        d.continueStroke(301.5, 280.5);
        d.endStroke();
        const QImage after = image();
        QVERIFY(after != before);
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.memoryUsage()["strokeCoverageTiles"].toInt(), 0);
        d.undo();
        QCOMPARE(image(), before);
        d.redo();
        QCOMPARE(image(), after);
    }
    void tinyMaskStrokeAtTwentyFourMegapixelsAvoidsAFullCoveragePlane()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.addLayerMask();
        d.setTool("brush");
        d.setColor(Qt::black);
        d.setBrushSize(9);
        d.beginStroke(120, 120);
        QCOMPARE(d.memoryUsage()["strokeCoverageTiles"].toInt(), 1);
        QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(256 * 256 * 8));
        d.endStroke();
        QVERIFY(d.maskImage(0).pixelColor(120, 120).red() < 255);
        d.undo();
        QCOMPARE(d.maskImage(0).pixelColor(120, 120).red(), 255);
    }
    void paintingMaterializesOnlyTheEditedPlane()
    {
        Document d;
        QVERIFY(d.newDocument(128, 96, true, 16));
        for (int i = 0; i < 80; ++i) {
            d.addLayer();
            d.addLayerMask();
        }
        const auto   initial = d.memoryUsage();
        const QImage before  = d.composite();
        d.setTool("brush");
        d.setColor(Qt::black);
        d.setBrushSize(9);
        d.setBrushHardness(1);
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 159);
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <
                initial["layerBytes"].toLongLong() + 128 * 96 + 16);
        QVERIFY(d.maskImage(d.activeLayer()).pixelColor(50, 40).red() < 255);
        d.undo();
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 160);
        QCOMPARE(d.composite(), before);
        d.setEditingMask(false);
        d.setColor(Qt::red);
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 159);
        QCOMPARE(d.layerImage(d.activeLayer()).pixelColor(50, 40), QColor(Qt::red));
        d.undo();
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 160);
        d.selectAll();
        d.cropToSelection();
        d.resizeImage(96, 64);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 160);
        QCOMPARE(d.maskImage(d.activeLayer()).size(), QSize(96, 64));
    }
    void layerCountLimitAllowsFiveHundredAndTwelveCompactLayers()
    {
        Document d;
        QVERIFY(d.newDocument(8, 8));
        for (int i = 1; i < 512; ++i)
            d.addLayer();
        QCOMPARE(d.layers().size(), 512);
        QSignalSpy errors(&d, &Document::errorOccurred);
        const int  history = d.historyIndex();
        d.addLayer();
        QCOMPARE(d.layers().size(), 512);
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(errors.size(), 1);
        QVERIFY(errors.last().first().toString().contains("513"));
    }
    void cachedHighFrequencyDoesNotRebuildAnEvictedLowBand()
    {
        Document d;
        d.setBackgroundEditThreshold(-1); // This test drives the native band LRU directly.
        QVERIFY(d.newDocument(4096, 2048, false));
        for (int i = 0; i < 4; ++i) {
            d.setActiveLayer(d.layers().size() - 1);
            d.addFrequencySeparation(i + 1);
        }
        const QImage high = d.layerImage(2);
        QVERIFY(!high.isNull());
        const auto highKey = high.cacheKey();
        // Each native band occupies 32 MiB. Three other low bands evict
        // the first low band while its high band still fits in the 128 MiB LRU.
        for (const int index : {3, 5, 7})
            QVERIFY(!d.layerImage(index).isNull());
        QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), 128LL * 1024 * 1024);
        QCOMPARE(d.layerImage(2).cacheKey(), highKey);
        QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), 128LL * 1024 * 1024);
    }
    void frequencyWorkersReuseDiskBlocksAcrossPreviewRenders_data()
    {
        QTest::addColumn<bool>("cacheAvailable");
        QTest::newRow("disk-cache") << true;
        QTest::newRow("unavailable-disk-falls-back-to-rendering") << false;
    }
    void frequencyWorkersReuseDiskBlocksAcrossPreviewRenders()
    {
        QFETCH(bool, cacheAvailable);
        QTemporaryDir root;
        Document      d;
        QVERIFY(d.newDocument(2048, 2048));
        QString directory = root.path();
        if (!cacheAvailable) {
            directory = root.filePath("not-a-directory");
            QFile blocker(directory);
            QVERIFY(blocker.open(QIODevice::WriteOnly));
        }
        d.configureScratchCache(directory, 128LL * 1024 * 1024);
        // Uniform frequency bands now need no disk blocks. Put a small detail
        // in every tile so this test still exercises real disk reuse/failure.
        QImage source(2048, 2048, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor("#4a6a8b"));
        for (int y = 128; y < source.height(); y += 256)
            for (int x = 128; x < source.width(); x += 256)
                source.setPixelColor(x, y, Qt::white);
        const auto input = root.filePath("textured.png");
        QVERIFY(source.save(input));
        source = {};
        QVERIFY(d.openFile(QUrl::fromLocalFile(input)));
        d.addFrequencySeparation(3);
        d.addLayerMask(); // Prevent the untouched pair shortcut from hiding the bands.
        d.setEditingMask(false);
        d.setPreviewSize(320, 320);
        QSignalSpy rendered(&d, &Document::imageChanged);
        d.addAdjustmentLayer("brightnessContrast");
        QTRY_VERIFY_WITH_TIMEOUT(rendered.count() >= 3, 20000);
        const auto usage = d.scratchCacheUsage();
        if (cacheAvailable) {
            QVERIFY2(usage["entries"].toInt() >= 2, qPrintable(usage["error"].toString()));
            QVERIFY(usage["diskBytes"].toLongLong() >= 32LL * 1024 * 1024);
        } else {
            QCOMPARE(usage["entries"].toInt(), 0);
            QVERIFY(!usage["error"].toString().isEmpty());
        }
        const int beforeHistory = d.historyIndex();
        rendered.clear();
        d.beginLayerPreview();
        d.previewLayerParameter("brightness", 10);
        d.finishLayerPreview();
        QTRY_VERIFY_WITH_TIMEOUT(rendered.count() >= 2, 20000);
        if (cacheAvailable)
            QVERIFY(d.scratchCacheUsage()["hits"].toULongLong() >= 2);
        QCOMPARE(d.historyIndex(), beforeHistory + 1);
        const QColor color = d.composite().pixelColor(100, 100);
        QVERIFY(color.red() > 74 && color.green() > 106 && color.blue() > 139);
        d.setActiveLayer(2);
        QVERIFY(d.prepareFrequencyRetouch());
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 20000);
        QCOMPARE(d.scratchCacheUsage()["mappedBytes"].toLongLong(), qint64(0));
        const QImage pixels = d.layerImage(0);
        d.clearScratchCache();
        QTRY_COMPARE_WITH_TIMEOUT(d.scratchCacheUsage()["entries"].toInt(), 0, 5000);
        QCOMPARE(d.layerImage(0), pixels);
        QVERIFY(d.newDocument(24, 16));
        QCOMPARE(d.scratchCacheUsage()["diskBytes"].toLongLong(), qint64(0));
    }
    void frequencyCacheIsByteBoundedAndThumbnailsAvoidNativeRendering()
    {
        Document d;
        QVERIFY(d.newDocument(4096, 2048, false));
        for (int i = 0; i < 3; ++i) {
            d.setActiveLayer(0);
            d.addFrequencySeparation(i + 1);
        }
        QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), qint64(0));
        const auto thumb = d.layerImage(1, QSize(96, 96));
        QCOMPARE(thumb.size(), QSize(96, 48));
        QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), qint64(0));
        for (int i = 1; i <= 6; ++i) {
            QVERIFY(!d.layerImage(i).isNull());
            QVERIFY(d.memoryUsage()["frequencyCacheBytes"].toLongLong() <= 128LL * 1024 * 1024);
        }
    }
    void compactProjectFlagsCannotBypassDimensionValidation()
    {
        QTemporaryDir dir;
        Document      d;
        QVERIFY(d.newDocument(32, 24));
        d.setTool("pencil");
        d.setColor(Qt::black);
        d.setBrushSize(8);
        d.beginStroke(5, 5);
        d.endStroke();
        d.addLayer();
        d.addLayerMask();
        const auto path = QUrl::fromLocalFile(dir.filePath("compact.pcr"));
        QVERIFY(d.saveProject(path));
        QFile input(path.toLocalFile());
        QVERIFY(input.open(QIODevice::ReadOnly));
        auto root = legacyProjectFixture(input);
        input.close();
        QCOMPARE(root["version"].toInt(), 9);
        auto layers    = root["layers"].toArray();
        QVERIFY(!layers[0].toObject()["compactPixels"].toBool());
        auto compact   = layers[1].toObject();
        compact["png"] = layers[0].toObject()["png"]; // Full image with a compact flag.
        layers[1]      = compact;
        root["layers"] = layers;
        QFile output(path.toLocalFile());
        QVERIFY(output.open(QIODevice::WriteOnly));
        output.write(QJsonDocument(root).toJson());
        output.close();
        const auto before = d.layers();
        QVERIFY(!d.openFile(path));
        QCOMPARE(d.layers(), before);
    }
    void uniformMasksKeepTheirCoverageAndSurviveGeometryChanges()
    {
        Document d;
        QVERIFY(d.newDocument(40, 30, false));
        d.addAdjustmentLayer("invert");
        QCOMPARE(d.composite().pixelColor(20, 15), QColor(Qt::black));
        d.addLayerMask();
        d.fillMaskWithColor(QColor(128, 128, 128));
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 1);
        QVERIFY(qAbs(d.composite().pixelColor(20, 15).red() - 127) <= 1);
        d.invertLayerMask();
        QVERIFY(qAbs(d.composite().pixelColor(20, 15).red() - 128) <= 1);
        d.beginLayerPreview();
        d.previewLayerParameter("_maskFeather", 3);
        d.finishLayerPreview();
        d.resizeImage(25, 20);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 1);
        QVERIFY(qAbs(d.composite().pixelColor(10, 10).red() - 128) <= 1);
        d.toggleMaskOnlyView(d.activeLayer());
        QCOMPARE(d.displayComposite().size(), QSize(25, 20));
        QCOMPARE(d.displayComposite().pixelColor(10, 10).red(), 127);
    }
    void largeLiveDocumentDoesNotEvictMetadataUndo()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        for (int i = 0; i < 12; ++i)
            d.renameLayer(0, QString("Rename %1").arg(i));
        QCOMPARE(d.historyIndex(), 13);
        for (int i = 0; i < 12; ++i)
            d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(0, 0), QColor(Qt::red));
        d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(0, 0).alpha(), 0);
    }

    void rawEmbeddedThumbnailOrientation_data()
    {
        QTest::addColumn<int>("orientation");
        QTest::addColumn<bool>("bitmap");
        for (bool bitmap : {false, true})
            for (int orientation = 1; orientation <= 8; ++orientation)
                QTest::newRow(qPrintable(QString("%1-%2").arg(bitmap ? "bitmap" : "jpeg").arg(orientation)))
                    << orientation << bitmap;
    }

    void rawEmbeddedThumbnailOrientation()
    {
        QFETCH(int, orientation);
        QFETCH(bool, bitmap);
        QTemporaryDir dir;
        const auto write = [&](const QString &name, int value) {
            const auto path = dir.filePath(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly))
                return QString{};
            file.write(RawTestImage::dngWithThumbnail(value, bitmap));
            return path;
        };
        const auto basePath = write("base.dng", 1);
        const auto path = write("rotated.dng", orientation);
        const auto base = RawImageReader::embeddedThumbnail(basePath);
        QVERIFY(!base.isNull());
        QTransform transform;
        switch (orientation) {
        case 2: transform.scale(-1, 1); break;
        case 3: transform.rotate(180); break;
        case 4: transform.scale(1, -1); break;
        case 5: transform = QTransform(0, 1, 1, 0, 0, 0); break;
        case 6: transform.rotate(90); break;
        case 7: transform = QTransform(0, -1, -1, 0, 0, 0); break;
        case 8: transform.rotate(270); break;
        }
        const auto expected = base.transformed(transform).convertToFormat(QImage::Format_RGB32);
        const auto actual = RawImageReader::embeddedThumbnail(path);
        QCOMPARE(actual.convertToFormat(QImage::Format_RGB32), expected);
        const QSize bounds(18, 30);
        const auto scaled = RawImageReader::embeddedThumbnail(path, bounds);
        QCOMPARE(scaled.size(), expected.size().scaled(bounds, Qt::KeepAspectRatio));
    }

    void rawDecoderDevelopsSixteenBitSensorData()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QString::fromUtf8("échantillon.DNG"));
        QFile         file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(RawTestImage::dng());
        file.close();
        QVERIFY(RawImageReader::isRawFile(path));
        QVERIFY(RawImageReader::embeddedThumbnail(path).isNull());
        QVERIFY(RawImageReader::embeddedThumbnail(dir.filePath("missing.dng")).isNull());
        QFile withPreview(dir.filePath(QString::fromUtf8("aperçu 50%.dng")));
        QVERIFY(withPreview.open(QIODevice::WriteOnly));
        const auto fixture = RawTestImage::dngWithThumbnail();
        QVERIFY(!fixture.isEmpty());
        QCOMPARE(withPreview.write(fixture), qint64(fixture.size()));
        withPreview.close();
        const auto preview =
            RawImageReader::embeddedThumbnail(withPreview.fileName(), QSize(24, 24));
        QVERIFY(!preview.isNull());
        QVERIFY(preview.width() <= 24 && preview.height() <= 24);
        QVERIFY(preview.pixelColor(5, 5).red() > 200);
        const auto result = RawImageReader::read(path);
        QVERIFY2(!result.image.isNull(), qPrintable(result.error));
        QCOMPARE(result.image.format(), QImage::Format_RGBA64_Premultiplied);
        QCOMPARE(result.image.size(), QSize(128, 96));
        bool finePrecision = false;
        for (int y = 8; y < 88; ++y)
            for (int x = 8; x < 120; ++x)
                finePrecision |= result.image.pixelColor(x, y).rgba64().green() % 257 != 0 ||
                                 result.image.pixelColor(x, y).rgba64().blue() % 257 != 0;
        QVERIFY(finePrecision);
        QFile rotated(dir.filePath("rotated.dng"));
        QVERIFY(rotated.open(QIODevice::WriteOnly));
        rotated.write(RawTestImage::dng(6));
        rotated.close();
        QCOMPARE(RawImageReader::read(rotated.fileName()).image.size(), QSize(96, 128));
        auto cancel = std::make_shared<std::atomic_bool>(true);
        QVERIFY(RawImageReader::read(path, cancel).cancelled);
        QVERIFY(RawImageReader::read(dir.filePath("missing.dng")).image.isNull());
    }
    void rawOpeningRunsAsynchronouslyAndPreservesDocumentOnFailure()
    {
        QTemporaryDir dir;
        QFile         file(dir.filePath("sample.dng"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(RawTestImage::dng());
        file.close();
        Document   document;
        QSignalSpy opened(&document, &Document::rawFileOpened);
        QVERIFY(document.openRawFile(QUrl::fromLocalFile(file.fileName())));
        QVERIFY(document.rawLoading());
        QTRY_VERIFY_WITH_TIMEOUT(!document.rawLoading(), 10000);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(document.channelBits(), 16);
        QVERIFY(document.memoryUsage().contains("retainedDecoderBytes"));
        QCOMPARE(document.memoryUsage()["retainedDecoderBytes"].toLongLong(), qint64(0));
        const auto before = document.composite();
        QVERIFY(document.openRawFile(QUrl::fromLocalFile(dir.filePath("missing.dng"))));
        QTRY_VERIFY_WITH_TIMEOUT(!document.rawLoading(), 10000);
        QCOMPARE(document.memoryUsage()["retainedDecoderBytes"].toLongLong(), qint64(0));
        QCOMPARE(document.composite(), before);
        QVERIFY(document.openRawFile(QUrl::fromLocalFile(file.fileName())));
        document.cancelRawLoad();
        QTRY_VERIFY_WITH_TIMEOUT(!document.rawLoading(), 10000);
        QCOMPARE(document.memoryUsage()["retainedDecoderBytes"].toLongLong(), qint64(0));
        QCOMPARE(opened.size(), 1);
        QCOMPARE(document.composite(), before);
        QVERIFY(document.openRawFile(QUrl::fromLocalFile(file.fileName()), true));
        QTRY_VERIFY_WITH_TIMEOUT(!document.rawLoading(), 10000);
        QCOMPARE(document.layers().size(), 2);
        QCOMPARE(document.memoryUsage()["retainedDecoderBytes"].toLongLong(), qint64(0));
        document.undo();
        QCOMPARE(document.layers().size(), 1);
    }
    void sixteenBitPixelsSurviveEditingHistoryProjectAndExport()
    {
        QTemporaryDir dir;
        QImage        image(32, 32, QImage::Format_RGBA64_Premultiplied);
        for (int y = 0; y < 32; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(image.scanLine(y));
            for (int x = 0; x < 32; ++x)
                row[x] = QRgba64::fromRgba64(15001 + x, 22003 + y, 32007 + x + y, 65535);
        }
        image.setColorSpace(QColorSpace::SRgb);
        const auto input = QUrl::fromLocalFile(dir.filePath("input.png"));
        QVERIFY(image.save(input.toLocalFile()));
        Document document;
        QVERIFY(document.openFile(input));
        QCOMPARE(document.channelBits(), 16);
        QCOMPARE(document.layerImage(0), image);
        document.setEyedropperSource(1);
        QCOMPARE(document.sampleToolColor(0, 0).rgba64(), image.pixelColor(0, 0).rgba64());
        QCOMPARE(document.composite().format(), QImage::Format_RGBA64_Premultiplied);
        QCOMPARE(document.composite().pixelColor(0, 0).rgba64(), image.pixelColor(0, 0).rgba64());
        QVERIFY(document.saveProject(QUrl::fromLocalFile(dir.filePath("wide.pcr"))));
        Document loaded;
        QVERIFY(loaded.openFile(document.projectUrl()));
        QCOMPARE(loaded.channelBits(), 16);
        QCOMPARE(loaded.layerImage(0), image);
        const auto output = QUrl::fromLocalFile(dir.filePath("output.png"));
        QVERIFY(loaded.exportImage(output));
        QCOMPARE(QImage(output.toLocalFile()).pixelColor(0, 0).rgba64(),
                 image.pixelColor(0, 0).rgba64());
        QVERIFY(loaded.setChannelBits(8));
        QCOMPARE(loaded.channelBits(), 8);
        loaded.undo();
        QCOMPARE(loaded.channelBits(), 16);
        QCOMPARE(loaded.layerImage(0), image);
        loaded.addLayer();
        QCOMPARE(loaded.layerImage(1).format(), QImage::Format_RGBA64_Premultiplied);
        loaded.setColor(QColor::fromRgba64(15001, 22003, 32007, 65535));
        loaded.setBrushHardness(1.);
        loaded.setBrushOpacity(1.);
        loaded.setBrushFlow(1.);
        loaded.setTool("brush");
        loaded.beginStroke(20, 20);
        loaded.endStroke();
        QCOMPARE(loaded.layerImage(1).pixelColor(20, 20).rgba64(),
                 QColor::fromRgba64(15001, 22003, 32007, 65535).rgba64());
        QCOMPARE(loaded.layerImage(1).format(), QImage::Format_RGBA64_Premultiplied);
        loaded.undo();
        loaded.undo();
        QCOMPARE(loaded.layerImage(0), image);
    }
    void sixteenBitAdjustmentsPreserveFineStepsAndAlpha()
    {
        using Filter = QImage (*)(const QImage &, const QVariantMap &);
        const QVector<QPair<QString, Filter>> filters{
            {"brightnessContrast", PhotoCrap::Filters::applyBrightnessContrast},
            {"channelMixer", PhotoCrap::Filters::applyChannelMixer},
            {"color", PhotoCrap::Filters::applyColor},
            {"curves", PhotoCrap::Filters::applyCurves},
            {"exposure", PhotoCrap::Filters::applyExposure},
            {"hueSaturation", PhotoCrap::Filters::applyHueSaturation},
            {"vibrance", PhotoCrap::Filters::applyVibrance},
            {"levels", PhotoCrap::Filters::applyLevels},
            {"light", PhotoCrap::Filters::applyLight},
            {"selectiveColor", PhotoCrap::Filters::applySelectiveColor},
            {"blackWhite", PhotoCrap::Filters::applyBlackWhite}};
        QImage image(32, 1, QImage::Format_RGBA64_Premultiplied);
        image.setColorSpace(QColorSpace::SRgb);
        auto *row = reinterpret_cast<QRgba64 *>(image.scanLine(0));
        for (int x = 0; x < 32; ++x)
            row[x] = QRgba64::fromRgba64(15001 + x, 15001 + x, 15001 + x, 65535);
        for (const auto &filter : filters) {
            const auto result = filter.second(image, {});
            QVERIFY2(result.format() == QImage::Format_RGBA64_Premultiplied,
                     qPrintable(filter.first));
            for (int x = 0; x < 32; ++x) {
                const auto actual = result.pixelColor(x, 0).rgba64();
                QCOMPARE(actual.alpha(), quint16(65535));
                QVERIFY2(qAbs(int(actual.red()) - (15001 + x)) <= 1, qPrintable(filter.first));
            }
            QVERIFY2(result.pixelColor(0, 0).rgba64().red() !=
                         result.pixelColor(31, 0).rgba64().red(),
                     qPrintable(filter.first));
        }
        const auto exposed = PhotoCrap::Filters::applyLight(image, {{"exposure", 1.}});
        QCOMPARE(exposed.pixelColor(0, 0).rgba64().red(), quint16(30002));
        QVERIFY(exposed.pixelColor(0, 0).rgba64().red() !=
                exposed.pixelColor(31, 0).rgba64().red());
        const auto gradient = PhotoCrap::Filters::applyGradientMap(
            image, {{"shadowColor", "#000000"}, {"highlightColor", "#ffffff"}});
        QCOMPARE(gradient.pixelColor(0, 0).rgba64().red(), quint16(15001));
    }
    void sixteenBitMasksBlendsAndBackgroundRendersRetainPrecision()
    {
        QTemporaryDir dir;
        QImage        image(32, 32, QImage::Format_RGBA64_Premultiplied);
        image.fill(QColor::fromRgba64(15001, 22003, 32007, 65535));
        image.setColorSpace(QColorSpace::SRgb);
        const auto url = QUrl::fromLocalFile(dir.filePath("input.png"));
        QVERIFY(image.save(url.toLocalFile()));
        Document document;
        QVERIFY(document.openFile(url));
        document.addAdjustmentLayer("light");
        document.beginLayerPreview();
        document.previewLayerParameter("exposure", 1.);
        QSignalSpy updated(&document, &Document::imageChanged);
        document.finishLayerPreview("Exposure");
        const int synchronousUpdates = updated.size();
        QTRY_VERIFY_WITH_TIMEOUT(updated.size() > synchronousUpdates, 10000);
        const auto full = document.composite();
        QCOMPARE(full.format(), QImage::Format_RGBA64_Premultiplied);
        QVERIFY(full.pixelColor(0, 0).rgba64().red() % 257 != 0);
        document.setLayerBlend(1, 3);
        QCOMPARE(document.composite().format(), QImage::Format_RGBA64_Premultiplied);
        document.setLayerBlend(1, 0);
        document.setActiveLayer(0);
        document.addLayerMask(true);
        QCOMPARE(document.maskImage(0).format(), QImage::Format_Grayscale8);
        QCOMPARE(document.composite().format(), QImage::Format_RGBA64_Premultiplied);
        document.setTool("brush");
        document.setBrushSize(5);
        document.beginStroke(20, 20);
        document.endStroke();
        QCOMPARE(document.layerImage(0).format(), QImage::Format_RGBA64_Premultiplied);
        QCOMPARE(document.layerImage(0).pixelColor(0, 0).rgba64(), image.pixelColor(0, 0).rgba64());
        document.setActiveLayer(1);
        QVERIFY(document.toolSupportsDepth("brush"));
        QVERIFY(document.toolSupportsDepth("healing"));
        QVERIFY(!document.toolSupportsDepth("smudge"));
    }
    void recentFilesAreOrderedDeduplicatedLimitedAndPruned()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        RecentFilesManager recent(nullptr, false);
        QList<QUrl>        urls;
        for (int i = 0; i < 12; ++i) {
            const QString path = dir.filePath(QString("image-%1.png").arg(i));
            QFile         file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
            file.close();
            urls.append(QUrl::fromLocalFile(path));
            recent.add(urls.last());
        }
        QCOMPARE(recent.entries().size(), 10);
        QCOMPARE(recent.entries().first().toMap().value("url").toUrl().toLocalFile(),
                 QFileInfo(urls.last().toLocalFile()).canonicalFilePath());
        recent.add(urls[5]);
        QCOMPARE(recent.entries().size(), 10);
        QCOMPARE(recent.entries().first().toMap().value("url").toUrl().toLocalFile(),
                 QFileInfo(urls[5].toLocalFile()).canonicalFilePath());
        QFile::remove(urls[5].toLocalFile());
        recent.refresh();
        QCOMPARE(recent.entries().size(), 9);
        recent.remove(urls[10]);
        QCOMPARE(recent.entries().size(), 8);
        recent.clear();
        QVERIFY(recent.entries().isEmpty());
        recent.add(QUrl::fromLocalFile(dir.filePath("missing.png")));
        QVERIFY(recent.entries().isEmpty());
    }
    void recentFilesPersistAcrossSessions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        QCoreApplication::setOrganizationName("PhotoCrapTests");
        QCoreApplication::setApplicationName("RecentFilesTest");
        const QString path = dir.filePath("saved.pcr");
        QFile         file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("project");
        file.close();
        {
            RecentFilesManager recent(nullptr, true);
            recent.clear();
            recent.add(QUrl::fromLocalFile(path));
            QCOMPARE(recent.entries().size(), 1);
        }
        {
            RecentFilesManager restored(nullptr, true);
            QCOMPARE(restored.entries().size(), 1);
            QCOMPARE(restored.entries().first().toMap().value("name").toString(),
                     QString("saved.pcr"));
            restored.clear();
        }
    }
    void shortcutsAreValidatedAndResettable()
    {
        ShortcutManager shortcuts(nullptr, false);
        QVERIFY(shortcuts.entries().size() > 250);
        QCOMPARE(shortcuts.sequence("toolBrush"), QString("B"));
        QCOMPARE(shortcuts.sequence("defaultColors"), QString("D"));
        QCOMPARE(shortcuts.sequence("swapColors"), QString("X"));
        QCOMPARE(shortcuts.sequence("brushSofter"), QString("Shift+["));
        QCOMPARE(shortcuts.sequence("brushHarder"), QString("Shift+]"));
        QCOMPARE(shortcuts.sequence("toolFill"), QString("G"));
        QCOMPARE(shortcuts.sequence("toolRotate"), QString("R"));
        QCOMPARE(shortcuts.sequence("toolZoom"), QString("Z"));
        QCOMPARE(shortcuts.sequence("toolDodge"), QString("O"));
        QCOMPARE(shortcuts.sequence("toolLasso"), QString("L"));
        QCOMPARE(shortcuts.sequence("toolSmartSelection"), QString("W"));
        QCOMPARE(shortcuts.sequence("toolStamp"), QString("S"));
        QCOMPARE(shortcuts.sequence("toolHealing"), QString("J"));
        QCOMPARE(shortcuts.sequence("toolPen"), QString("P"));
        QVERIFY(!shortcuts.setSequence("toolBrush", "P"));
        QVERIFY(shortcuts.setSequence("toolBrush", "Q"));
        QCOMPARE(shortcuts.sequence("toolBrush"), QString("Q"));
        QVERIFY(!shortcuts.setSequence("toolMove", "Q"));
        QCOMPARE(shortcuts.sequence("toolMove"), QString("V"));
        QVERIFY(shortcuts.setSequence("toolBrush", ""));
        QVERIFY(shortcuts.sequence("toolBrush").isEmpty());
        shortcuts.resetDefaults();
        QCOMPARE(shortcuts.sequence("toolBrush"), QString("B"));
        QVERIFY(!shortcuts.setSequence("missing", "Q"));
    }
    void shortcutCatalogDistinguishesCommandsGesturesAndMissingFeatures()
    {
        ShortcutManager shortcuts(nullptr, false);
        QSet<QString>   ids;
        QSet<QString>   executableKeys;
        for (const auto &value : shortcuts.entries()) {
            const auto    entry = value.toMap();
            const QString id    = entry.value("id").toString();
            QVERIFY(!ids.contains(id));
            ids.insert(id);
            QVERIFY(!entry.value("context").toString().isEmpty());
            if (!entry.value("editable").toBool()) {
                QVERIFY(shortcuts.sequence(id).isEmpty());
                QVERIFY(!shortcuts.setSequence(id, "Ctrl+Alt+9"));
            } else {
                const auto key = shortcuts.sequence(id);
                if (!key.isEmpty()) {
                    QVERIFY2(!executableKeys.contains(key), qPrintable(id + " : " + key));
                    executableKeys.insert(key);
                }
            }
        }
        QVERIFY(shortcuts.filteredEntries({}, 2).size() > 80);
        QVERIFY(shortcuts.filteredEntries({}, 3).size() > 30);
        QVERIFY(!shortcuts.filteredEntries("Fluidité", 2).isEmpty());
        QVERIFY(shortcuts.filteredEntries("Fluidité", 1).isEmpty());
        QVERIFY(shortcuts.filteredEntries("Gomme magique", 2).isEmpty());
        QVERIFY(!shortcuts.filteredEntries("Gomme magique", 3).isEmpty());
        QCOMPARE(shortcuts.sequence("invertSelection"), QString("Ctrl+Shift+I"));
        QCOMPARE(shortcuts.sequence("channel0"), QString("Ctrl+2"));
        QCOMPARE(shortcuts.sequence("backgroundFill"), QString("Ctrl+Backspace"));
        QVERIFY(!shortcuts.setSequence("zoomIn", "Shift+B"));
        QVERIFY(!shortcuts.setSequence("toolMove", "Ctrl+I"));
        QVERIFY(shortcuts.setSequence("invertSelection", "Ctrl+Alt+9"));
        QVERIFY(!shortcuts.setSequence("reselect", "Ctrl+Alt+9"));
        shortcuts.resetDefaults();
        QCOMPARE(shortcuts.sequence("invertSelection"), QString("Ctrl+Shift+I"));
    }
    void newShortcutDefaultsPreserveSavedCustomizations()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
        QCoreApplication::setOrganizationName("PhotoCrapTests");
        QCoreApplication::setApplicationName("ShortcutMigrationTest");
        QSettings().setValue("shortcuts/toolBrush", "Ctrl+K");
        ShortcutManager migrated;
        QCOMPARE(migrated.sequence("toolBrush"), QString("Ctrl+K"));
        QVERIFY(migrated.sequence("preferencesAdobe").isEmpty());
        QVERIFY(!QSettings().contains("shortcuts/preferencesAdobe"));
        QVERIFY(migrated.setSequence("toolBrush", "Q"));
        QVERIFY(migrated.setSequence("preferencesAdobe", "Ctrl+K"));
        ShortcutManager reloaded;
        QCOMPARE(reloaded.sequence("toolBrush"), QString("Q"));
        QCOMPARE(reloaded.sequence("preferencesAdobe"), QString("Ctrl+K"));
        QSettings().setValue("shortcuts/toolBrush", "P");
        ShortcutManager penMigration;
        QCOMPARE(penMigration.sequence("toolBrush"), QString("P"));
        QVERIFY(penMigration.sequence("toolPen").isEmpty());
    }
    void selectionsCanBeInvertedAndReselectedWithoutChangingPixels()
    {
        Document document;
        document.setSelectionAntialias(false); // Preserve the binary-selection reference.
        QVERIFY(document.newDocument(40, 30, true, 16));
        document.setTool("ellipticalSelect");
        document.beginStroke(4, 5);
        document.continueStroke(24, 20);
        document.endStroke();
        const auto original = document.selectionRegion();
        QVERIFY(!original.isEmpty());
        const auto pixels = document.layerImage(0);
        document.deselect();
        QVERIFY(!document.hasSelection());
        document.reselect();
        QCOMPARE(document.selectionRegion(), original);
        document.invertSelection();
        QCOMPARE(document.selectionRegion(), QRegion(QRect(0, 0, 40, 30)).subtracted(original));
        document.invertSelection();
        QCOMPARE(document.selectionRegion(), original);
        QCOMPARE(document.layerImage(0), pixels);
        QVERIFY(document.newDocument(20, 20));
        document.reselect();
        QVERIFY(!document.hasSelection());
    }
    void chosenFillPreservesColorsDepthAndSelection()
    {
        Document document;
        QVERIFY(document.newDocument(20, 20, true, 16));
        document.setColor(Qt::red);
        document.setSecondaryColor(Qt::blue);
        document.setTool("select");
        document.beginStroke(2, 2);
        document.continueStroke(10, 10);
        document.endStroke();
        const QColor chosen = QColor::fromRgba64(12345, 23456, 34567, 65535);
        document.fillSelectedWithColor(chosen);
        QCOMPARE(document.color(), QColor(Qt::red));
        QCOMPARE(document.secondaryColor(), QColor(Qt::blue));
        QCOMPARE(document.layerImage(0).pixelColor(4, 4).rgba64(), chosen.rgba64());
        QCOMPARE(document.layerImage(0).pixelColor(0, 0).alpha(), 0);
        document.addLayerMask(true);
        QVERIFY(!document.hasSelection());
        document.reselect(); // Mask creation consumes its source selection.
        document.invertSelectedPixels();
        QCOMPARE(document.maskImage(0).pixelColor(4, 4).red(), 0);
        QCOMPARE(document.maskImage(0).pixelColor(0, 0).red(), 0);
        document.undo();
        QCOMPARE(document.maskImage(0).pixelColor(4, 4).red(), 255);
        document.undo(); // Undo Reselect.
        document.undo(); // Remove the mask.
        document.undo();
        QCOMPARE(document.layerImage(0).pixelColor(4, 4).alpha(), 0);
        document.addLayer();
        document.selectAllLayers();
        QCOMPARE(document.selectedLayerCount(), 2);
    }
    void toolLayoutIsGroupedConfigurableAndPersistent()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        QCoreApplication::setOrganizationName("PhotoCrapTests");
        QCoreApplication::setApplicationName("ToolLayoutTest");
        QSettings().clear();

        const QVariantMap generalLayout{{"version", 1}, {"dockWidth", 280}};
        const QVariantMap portraitLayout{{"version", 1}, {"dockWidth", 360}};
        QSettings().setValue("workspace/layout", generalLayout);
        QVariantList customized;
        {
            WorkspaceSettings  settings;
            QVERIFY(!settings.portraitWorkspace());
            QCOMPARE(settings.layout(), generalLayout);
            settings.setPortraitWorkspace(true);
            QVERIFY(settings.layout().isEmpty());
            settings.saveLayout(portraitLayout);
            const QVariantList defaults = settings.toolLayout();
            QCOMPARE(defaults.size(), 22);
            const QVariantMap paint = defaults[12].toMap();
            QCOMPARE(paint.value("shortcut").toString(), QString("toolFill"));
            QCOMPARE(paint.value("tools").toStringList(), QStringList({"gradient", "fill"}));
            const QVariantMap shape = defaults[19].toMap();
            QCOMPARE(shape.value("tools").toStringList(),
                     QStringList({"rectangle", "ellipse", "triangle", "polygon", "star", "line",
                                  "customShape"}));

            QVERIFY(settings.autoCreatePaintLayer());
            settings.setAutoCreatePaintLayer(false);
            customized = defaults;
            customized.append(customized.takeFirst());
            settings.saveToolLayout(customized);
            settings.setHiddenLayerAdjustments({"grain", "levels"});
        }
        {
            WorkspaceSettings restored;
            QVERIFY(restored.portraitWorkspace());
            QCOMPARE(restored.layout(), portraitLayout);
            restored.setPortraitWorkspace(false);
            QCOMPARE(restored.layout(), generalLayout);
            QCOMPARE(restored.toolLayout(), customized);
            QCOMPARE(restored.hiddenLayerAdjustments(), QStringList({"grain", "levels"}));
            QVERIFY(!restored.autoCreatePaintLayer());
            WorkspaceSettings temporary(nullptr, false);
            QVERIFY(temporary.autoCreatePaintLayer());
            QVERIFY(temporary.hiddenLayerAdjustments().isEmpty());
            temporary.setAutoCreatePaintLayer(true);
            QVERIFY(!QSettings().value("tools/autoCreatePaintLayer").toBool());
            restored.resetToolLayout();
            QCOMPARE(restored.toolLayout().first().toMap().value("id").toString(), QString("move"));
        }
    }
    void retiredPenToolsFallBackToThePenInSavedLayouts()
    {
        for (const QString retired : {"addAnchor", "deleteAnchor"}) {
            WorkspaceSettings settings(nullptr, false);
            auto              layout = settings.toolLayout();
            for (auto &entry : layout) {
                auto group = entry.toMap();
                if (group["id"] != "pen")
                    continue;
                group["active"] = retired;
                group["tools"]  = QStringList{"deleteAnchor", "pen",         "addAnchor",
                                             "convertPoint", "freeformPen", "curvaturePen"};
                group["hidden"] = QStringList{"addAnchor", "deleteAnchor", "freeformPen"};
                entry           = group;
            }
            settings.saveToolLayout(layout);
            for (const auto &entry : settings.toolLayout()) {
                const auto group = entry.toMap();
                if (group["id"] != "pen")
                    continue;
                QCOMPARE(group["active"].toString(), QString("pen"));
                QCOMPARE(group["tools"].toStringList(),
                         QStringList({"pen", "convertPoint", "freeformPen", "curvaturePen"}));
                QCOMPARE(group["hidden"].toStringList(), QStringList({"freeformPen"}));
            }
        }
        ShortcutManager shortcuts(nullptr, false);
        for (const auto &entry : shortcuts.entries()) {
            const auto id = entry.toMap()["id"].toString();
            QVERIFY(id != "toolVariant_addAnchor" && id != "toolVariant_deleteAnchor");
        }
    }
    void scratchSettingsAreBoundedAndPersistent()
    {
        QTemporaryDir root;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.path());
        QCoreApplication::setOrganizationName("PhotoCrapTests");
        QCoreApplication::setApplicationName("ScratchSettingsTest");
        QSettings().clear();
        WorkspaceSettings settings;
        QCOMPARE(settings.scratchDiskGiB(), 4);
        QCOMPARE(settings.textureCacheMiB(), 64);
        QCOMPARE(settings.planeRamMiB(), 256);
        settings.setPlaneRamMiB(128);
        settings.setTextureCacheMiB(128);
        QVERIFY(settings.scratchDirectory().isEmpty());
        settings.setScratchDiskGiB(7);
        settings.setScratchDirectoryUrl(QUrl::fromLocalFile(root.path()));
        WorkspaceSettings restored;
        QCOMPARE(restored.scratchDiskGiB(), 7);
        QCOMPARE(restored.textureCacheMiB(), 128);
        QCOMPARE(restored.planeRamMiB(), 128);
        restored.setPlaneRamMiB(-1);
        QCOMPARE(restored.planeRamMiB(), 0);
        restored.setPlaneRamMiB(99999);
        QCOMPARE(restored.planeRamMiB(), 4096);
        restored.setTextureCacheMiB(2048);
        QCOMPARE(restored.textureCacheMiB(), 1024);
        restored.setTextureCacheMiB(-1);
        QCOMPARE(restored.textureCacheMiB(), 0);
        QCOMPARE(restored.scratchDirectory(), root.path());
        restored.setScratchDirectory("relative/path");
        QCOMPARE(restored.scratchDirectory(), root.path());
        restored.setScratchDiskGiB(1000);
        QCOMPARE(restored.scratchDiskGiB(), 64);
        restored.setScratchDiskGiB(-1);
        QCOMPARE(restored.scratchDiskGiB(), 0);
        WorkspaceSettings temporary(nullptr, false);
        temporary.setScratchDiskGiB(9);
        temporary.setTextureCacheMiB(512);
        QCOMPARE(QSettings().value("cache/textureMiB").toInt(), 0);
        temporary.setScratchDirectory(root.path());
        QCOMPARE(QSettings().value("cache/diskGiB").toInt(), 0);
    }
    void foregroundAndBackgroundColorsCanResetAndSwap()
    {
        Document d;
        QCOMPARE(d.color(), QColor(Qt::black));
        QCOMPARE(d.secondaryColor(), QColor(Qt::white));
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.resetColors();
        QCOMPARE(d.color(), QColor(Qt::black));
        QCOMPARE(d.secondaryColor(), QColor(Qt::white));
        d.swapColors();
        QCOMPARE(d.color(), QColor(Qt::white));
        QCOMPARE(d.secondaryColor(), QColor(Qt::black));
    }
    void pixelLayersFillWithForegroundAndBackgroundColors()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16, true));
        d.setColor(QColor("#c02030"));
        d.setSecondaryColor(QColor("#3040c0"));
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor("#c02030"));
        d.fillWithColor(false);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor("#3040c0"));
        d.clearSelected();
        d.fillWithColor(true, true);
        QCOMPARE(d.composite().pixelColor(8, 8).alpha(), 0);
    }
    void brushUndoRedoAndCleanState()
    {
        Document d;
        QVERIFY(d.newDocument(64, 64, true));
        QVERIFY(!d.modified());
        d.setColor(Qt::red);
        d.setBrushSize(8);
        d.beginStroke(16, 16);
        d.continueStroke(40, 16);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(25, 16), QColor(Qt::red));
        QVERIFY(d.modified());
        d.undo();
        QCOMPARE(d.composite().pixelColor(25, 16).alpha(), 0);
        QVERIFY(!d.modified());
        d.redo();
        QCOMPARE(d.composite().pixelColor(25, 16), QColor(Qt::red));
        d.undo();
        d.setColor(Qt::blue);
        d.beginStroke(10, 10);
        d.endStroke();
        QVERIFY(!d.canRedo());
    }
    void pencilIsCrispAndSupportsPhotoshopAutoErase()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32, true));
        d.setTool("pencil");
        d.setBrushSize(5);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(12, 12);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(12, 12), QColor(Qt::red));
        QCOMPARE(d.composite().pixelColor(15, 12).alpha(), 0);

        d.setPencilAutoErase(true);
        d.beginStroke(12, 12);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(12, 12), QColor(Qt::blue));
        d.undo();
        QCOMPARE(d.composite().pixelColor(12, 12), QColor(Qt::red));
    }
    void geometricShapeToolsShareFillAndStrokeOptions()
    {
        Document d;
        QVERIFY(d.newDocument(48, 48, true));
        d.setFilledShapes(true);
        d.setShapeFillColor(Qt::red);
        d.setShapeStrokeEnabled(false);
        for (const QString &tool :
             {QStringLiteral("triangle"), QStringLiteral("polygon"), QStringLiteral("star")}) {
            d.setTool(tool);
            d.beginStroke(6, 6);
            d.continueStroke(42, 42);
            d.endStroke();
            QVERIFY2(d.composite().pixelColor(24, 24).alpha() > 0,
                     qPrintable(tool + " fills its dragged bounds"));
            d.undo();
            QCOMPARE(d.composite().pixelColor(24, 24).alpha(), 0);
        }
        d.setShapeSides(8);
        QCOMPARE(d.shapeSides(), 8);
        d.setShapeStarRatio(.35);
        QCOMPARE(d.shapeStarRatio(), .35);
    }
    void geometricSelectionsClipPixelsToTheirActualShape()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32, true));
        d.setColor(Qt::red);
        d.setTool("ellipticalSelect");
        d.beginStroke(4, 4);
        d.continueStroke(28, 28);
        d.endStroke();
        QCOMPARE(d.selectionShape(), 1);
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::red));
        QCOMPARE(d.composite().pixelColor(5, 5).alpha(), 0);

        d.deselect();
        d.clearSelected();
        d.setColor(Qt::blue);
        d.setTool("singleRowSelect");
        d.beginStroke(8, 12);
        d.endStroke();
        QCOMPARE(d.selection(), QRect(0, 12, 32, 1));
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(8, 12), QColor(Qt::blue));
        QCOMPARE(d.composite().pixelColor(8, 11).alpha(), 0);

        d.deselect();
        d.setColor(Qt::green);
        d.setTool("singleColumnSelect");
        d.beginStroke(20, 8);
        d.endStroke();
        QCOMPARE(d.selection(), QRect(20, 0, 1, 32));
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(20, 4), QColor(Qt::green));
        QCOMPARE(d.composite().pixelColor(19, 4).alpha(), 0);
    }
    void magicEraserContiguitySelectionAndHistory()
    {
        QTemporaryDir dir;
        for (const int bits : {8, 16}) {
            QImage image(9, 5,
                         bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                    : QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::red);
            for (int y = 0; y < 5; ++y)
                for (int x = 3; x <= 5; ++x)
                    image.setPixelColor(x, y, Qt::blue);
            const QString path = dir.filePath(QStringLiteral("erase%1.png").arg(bits));
            QVERIFY(image.save(path));
            Document d;
            QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
            d.setTool("magicEraser");
            QCOMPARE(d.tool(), QString("magicEraser"));
            QVERIFY(d.toolSupportsDepth("magicEraser"));
            d.setMagicEraserTolerance(0);
            d.setMagicEraserAntialias(false);
            const auto original = d.layerImage(0);
            const int  history  = d.historyIndex();
            d.beginStroke(1, 2);
            QVERIFY(d.magicEraserBusy());
            d.endStroke();
            QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
            QCOMPARE(d.layerImage(0).pixelColor(1, 2).alpha(), 0);
            QCOMPARE(d.layerImage(0).pixelColor(7, 2), QColor(Qt::red));
            QCOMPARE(d.layerImage(0).pixelColor(4, 2), QColor(Qt::blue));
            QCOMPARE(d.historyIndex(), history + 1);
            QCOMPARE(d.channelBits(), bits);
            d.undo();
            QCOMPARE(d.layerImage(0), original);
            d.redo();
            QCOMPARE(d.layerImage(0).pixelColor(1, 2).alpha(), 0);
            d.undo();
            d.setMagicEraserContiguous(false);
            d.beginStroke(1, 2);
            QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
            QCOMPARE(d.layerImage(0).pixelColor(7, 2).alpha(), 0);
            QCOMPARE(d.layerImage(0).pixelColor(4, 2), QColor(Qt::blue));
            d.undo();
            d.setTool("select");
            d.beginStroke(0, 0);
            d.continueStroke(1, 4);
            d.endStroke();
            const QRegion selection = d.selectionRegion();
            d.setTool("magicEraser");
            d.beginStroke(0, 2);
            QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
            QCOMPARE(d.layerImage(0).pixelColor(0, 2).alpha(), 0);
            QCOMPARE(d.layerImage(0).pixelColor(2, 2), QColor(Qt::red));
            QCOMPARE(d.layerImage(0).pixelColor(7, 2), QColor(Qt::red));
            QCOMPARE(d.selectionRegion(), selection);
            const auto selectedHistory = d.history();
            d.beginStroke(7, 2); // Outside the selection: no change or undo entry.
            QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
            QCOMPARE(d.history(), selectedHistory);
            d.beginStroke(-1, 2);
            QCOMPARE(d.history(), selectedHistory);
            d.setLayerLocked(0, true);
            QSignalSpy errors(&d, &Document::errorOccurred);
            d.beginStroke(0, 2);
            QCOMPARE(errors.size(), 1);
            QVERIFY(!d.magicEraserBusy());
        }
    }
    void magicEraserNativePrecisionOpacityAndTolerance()
    {
        QTemporaryDir dir;
        QImage        image(3, 1, QImage::Format_RGBA64_Premultiplied);
        auto         *pixels = reinterpret_cast<QRgba64 *>(image.scanLine(0));
        pixels[0]            = QRgba64::fromRgba64(30001, 12001, 6001, 65535);
        pixels[1]            = QRgba64::fromRgba64(30101, 12001, 6001, 65535);
        pixels[2]            = QRgba64::fromRgba64(20000, 10000, 5000, 32768);
        const QString path   = dir.filePath("precise.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        const auto  *before   = reinterpret_cast<const QRgba64 *>(original.constScanLine(0));
        d.setTool("magicEraser");
        d.setMagicEraserAntialias(false);
        d.setMagicEraserTolerance(0);
        d.setMagicEraserContiguous(false);
        d.setBrushOpacity(.5);
        d.beginStroke(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
        const QImage erased = d.layerImage(0);
        const auto  *after  = reinterpret_cast<const QRgba64 *>(erased.constScanLine(0));
        QCOMPARE(after[0].alpha(), quint16(32768));
        QCOMPARE(after[0].red(), quint16(qRound(before[0].red() * .5)));
        QCOMPARE(after[1], before[1]); // Same 8-bit bucket, different native 16-bit colour.
        QCOMPARE(after[2], before[2]); // Premultiplied semitransparent pixel untouched.
        d.undo();
        d.setBrushOpacity(1);
        d.setMagicEraserTolerance(1);
        d.beginStroke(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
        QCOMPARE(d.layerImage(0).pixelColor(1, 0).alpha(), 0);
        QCOMPARE(d.layerImage(0).pixelColor(2, 0), original.pixelColor(2, 0));
    }
    void magicEraserAntialiasOnlySoftensMatchingBoundary()
    {
        Document d;
        QVERIFY(d.newDocument(12, 8));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setTool("select");
        d.beginStroke(6, 0);
        d.continueStroke(11, 7);
        d.endStroke();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.deselect();
        d.setTool("magicEraser");
        d.setMagicEraserTolerance(0);
        d.beginStroke(2, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
        QCOMPARE(d.layerImage(0).pixelColor(2, 4).alpha(), 0);
        const int edge = d.layerImage(0).pixelColor(5, 4).alpha();
        QVERIFY(edge > 0 && edge < 255);
        QCOMPARE(d.layerImage(0).pixelColor(6, 4), QColor(Qt::blue));
    }
    void magicEraserSamplesCompositeButOnlyErasesActiveLayer()
    {
        Document d;
        QVERIFY(d.newDocument(12, 8));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setTool("select");
        d.beginStroke(6, 0);
        d.continueStroke(11, 7);
        d.endStroke();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.deselect();
        const QImage background = d.layerImage(0);
        d.addLayer();
        d.setColor(Qt::green);
        d.fillWithColor(true);
        d.setLayerOpacity(d.activeLayer(), .5);
        const QImage foreground = d.layerImage(d.activeLayer());
        d.setTool("magicEraser");
        d.setMagicEraserTolerance(0);
        d.setMagicEraserAntialias(false);
        d.setMagicEraserSampleAllLayers(true);
        d.beginStroke(2, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
        QCOMPARE(d.layerImage(d.activeLayer()).pixelColor(2, 4).alpha(), 0);
        QCOMPARE(d.layerImage(d.activeLayer()).pixelColor(9, 4), QColor(Qt::green));
        QCOMPARE(d.layerImage(0), background);
        d.undo();
        QCOMPARE(d.layerImage(d.activeLayer()), foreground);
        d.setMagicEraserSampleAllLayers(false);
        d.beginStroke(2, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!d.magicEraserBusy(), 10000);
        QCOMPARE(d.layerImage(d.activeLayer()).pixelColor(9, 4).alpha(), 0);
        d.undo();
        d.addLayerMask();
        const QImage mask = d.maskImage(d.activeLayer());
        QSignalSpy   errors(&d, &Document::errorOccurred);
        d.beginStroke(2, 4);
        QCOMPARE(errors.size(), 0); // Erasing a white mask with the white background is a no-op.
        QCOMPARE(d.maskImage(d.activeLayer()), mask);
        QVERIFY(!d.magicEraserBusy());
    }
    void magicEraserCancelsAndDiscardsStaleResults()
    {
        Document d;
        QVERIFY(d.newDocument(2048, 1024));
        d.setTool("magicEraser");
        d.setMagicEraserAntialias(false);
        const QImage  original = d.layerImage(0);
        const auto    history  = d.history();
        QElapsedTimer timer;
        timer.start();
        d.beginStroke(500, 500);
        QVERIFY(d.magicEraserBusy());
        QVERIFY(timer.elapsed() < 500); // Scheduling must not traverse the image.
        d.cancelMagicErase();
        QVERIFY(!d.magicEraserBusy());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(10000));
        QTest::qWait(30);
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.history(), history);
        d.beginStroke(500, 500);
        d.setTool("brush");
        QVERIFY(!d.magicEraserBusy());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(10000));
        QTest::qWait(30);
        QCOMPARE(d.layerImage(0), original);
        d.setTool("magicEraser");
        d.beginStroke(500, 500);
        QVERIFY(d.newDocument(24, 24));
        QVERIFY(QThreadPool::globalInstance()->waitForDone(10000));
        QTest::qWait(30);
        QCOMPARE(d.layerImage(0).size(), QSize(24, 24));
        QCOMPARE(d.layerImage(0).pixelColor(0, 0), QColor(Qt::white));
        QVERIFY(!d.magicEraserBusy());
        d.addLayer();
        const auto emptyHistory = d.history();
        d.beginStroke(4, 4);
        QVERIFY(!d.magicEraserBusy());
        QCOMPARE(d.history(), emptyHistory);
        QCOMPARE(d.memoryUsage()["compactPlanes"].toInt(), 1);
    }
    void tiledColorFloodMatchesIndependentPixelSearch()
    {
        for (int bits : {8, 16}) {
            QImage source(523, 517,
                          bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                     : QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(
                        x, y,
                        QColor::fromRgba64(ushort(10000 + ((x / 11) % 4) * 12000),
                                           ushort(5000 + ((y / 13) % 4) * 15000),
                                           ushort(20000 + (x % 7) * 1000),
                                           ushort(30000 + ((x + y) / 19 % 2) * 30000)));
            for (int tolerance : {0, 25, 255})
                for (bool contiguous : {false, true})
                    for (const QPoint seed :
                         {QPoint(0, 0), QPoint(255, 255), QPoint(256, 256), QPoint(522, 516)}) {
                        int        reads  = 0;
                        const auto result = PhotoCrap::Tools::colorFlood(
                            source.size(), seed, tolerance, contiguous, [&](const QRect &region) {
                                ++reads;
                                if (region.width() > 256 || region.height() > 256)
                                    return QImage{};
                                return source.copy(region);
                            });
                        QVERIFY(result.valid);
                        QCOMPARE(result.region,
                                 referenceColorFlood(source, seed, tolerance, contiguous));
                        QCOMPARE(result.tileReads, reads);
                        QVERIFY(result.peakCachedBytes <= 3LL * 256 * 256 * 4);
                        qint64 pixels = 0;
                        for (const QRect rect : result.region)
                            pixels += qint64(rect.width()) * rect.height();
                        QCOMPARE(result.selectedPixels, pixels);
                        if (!contiguous) {
                            QCOMPARE(result.visitedBytes, 0);
                            QCOMPARE(result.visitedTiles, 0);
                        }
                    }
        }
    }
    void tiledColorFloodKeepsSmallSelectionsBoundedAndRejectsFailures()
    {
        const QSize size(6000, 4000);
        int         reads  = 0;
        auto        cancel = std::make_shared<std::atomic_bool>(false);
        const auto  read   = [&](const QRect &region) {
            ++reads;
            QImage tile(region.size(), QImage::Format_ARGB32_Premultiplied);
            tile.fill(Qt::white);
            if (region.contains(100, 100))
                tile.setPixelColor(QPoint(100, 100) - region.topLeft(), Qt::red);
            return tile;
        };
        const auto result = PhotoCrap::Tools::colorFlood(size, {100, 100}, 0, true, read);
        QVERIFY(result.valid);
        QCOMPARE(result.region, QRegion(QRect(100, 100, 1, 1)));
        QCOMPARE(result.visitedTiles, 1);
        QCOMPARE(result.visitedBytes, 8192);
        QCOMPARE(reads, 1);
        QCOMPARE(result.peakCachedBytes, 256LL * 256 * 4);
        cancel->store(true);
        const auto stopped = PhotoCrap::Tools::colorFlood(size, {100, 100}, 0, true, read, cancel);
        QVERIFY(stopped.cancelled && !stopped.valid);
        QCOMPARE(reads, 1);
        cancel->store(false);
        const auto duringRead = PhotoCrap::Tools::colorFlood(
            size, {100, 100}, 0, false,
            [&](const QRect &region) {
                cancel->store(true);
                return read(region);
            },
            cancel);
        QVERIFY(duringRead.cancelled && !duringRead.valid);
        const auto missing = PhotoCrap::Tools::colorFlood(size, {100, 100}, 0, true,
                                                          [](const QRect &) { return QImage{}; });
        QVERIFY(!missing.valid && !missing.cancelled);
        const auto shortRead =
            PhotoCrap::Tools::colorFlood(size, {100, 100}, 0, true, [](const QRect &) {
                return QImage(1, 1, QImage::Format_ARGB32);
            });
        QVERIFY(!shortRead.valid);
    }
    void nonContiguousWandReadsEachTileOnce()
    {
        QImage source(2305, 517, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor(70, 110, 150, 177));
        const auto result =
            PhotoCrap::Tools::colorFlood(source.size(), {0, 0}, 0, false,
                                         [&](const QRect &region) { return source.copy(region); });
        QVERIFY(result.valid);
        QCOMPARE(result.region, QRegion(source.rect()));
        QCOMPARE(result.tileReads, 30);
        QCOMPARE(result.visitedBytes, 0);
        QVERIFY(result.peakCachedBytes <= 10LL * 256 * 256 * 4);
    }
    void largeUniformWandProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_UNIFORM_WAND_PROBE"))
            QSKIP("Set PHOTOCRAP_UNIFORM_WAND_PROBE=1 to measure uniform 24 MP selections.");
        for (bool all : {false, true}) {
            Document doc;
            QVERIFY(doc.newDocument(6000, 4000, false, 16));
            doc.setTool("magicWand");
            doc.setSelectionSampleAllLayers(all);
            doc.setSelectionTolerance(0);
            const auto    heap = doc.memoryUsage()["tileHeapBytes"];
            QSignalSpy    finished(&doc, &Document::selectionChanged);
            QElapsedTimer timer;
            timer.start();
            doc.beginStroke(100, 100);
            const auto submitted = timer.nsecsElapsed();
            if (doc.selectionBusy())
                QVERIFY(finished.wait(10000));
            const auto elapsed = timer.nsecsElapsed();
            QCOMPARE(doc.selectionRegion(), QRegion(QRect(0, 0, 6000, 4000)));
            QCOMPARE(doc.memoryUsage()["tileHeapBytes"], heap);
            qInfo() << "Uniform 24 MP / 16-bit wand, all, submit ns and result ns:" << all
                    << submitted << elapsed;
        }
    }

    void largeWandNativeProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_WAND_PROBE"))
            QSKIP("Set PHOTOCRAP_WAND_PROBE=1 to measure small native 24 MP wand selections.");
        for (bool all : {false, true}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, 16));
            d.setBrushSize(4);
            d.setBrushHardness(1);
            d.setColor(Qt::red);
            d.beginStroke(100, 100);
            d.endStroke();
            d.setTool("magicWand");
            d.setSelectionTolerance(0);
            d.setSelectionContiguous(true);
            d.setSelectionSampleAllLayers(all);
            QElapsedTimer timer;
            timer.start();
            d.beginStroke(100, 100);
            const auto elapsed = timer.nsecsElapsed();
            QTRY_VERIFY_WITH_TIMEOUT(!d.selectionBusy(), 10000);
            QVERIFY(d.selectionRegion().contains(QPoint(100, 100)));
            QVERIFY(d.selectionRegion().boundingRect().width() <= 8);
            qInfo() << "24 MP / 16-bit wand, all layers, ns and region:" << all << elapsed
                    << d.selectionRegion();
        }
    }

    void wandTiledSourcesAndCombinationMatchReference()
    {
        for (int bits : {8, 16})
            for (bool all : {false, true})
                for (bool contiguous : {false, true})
                    for (int mode : {0, 1, 2, 3}) {
                        Document d;
                        QVERIFY(d.newDocument(517, 523, false, bits));
                        d.setBrushSize(41);
                        d.setColor(QColor(210, 40, 70, 187));
                        d.beginStroke(255, 255);
                        d.endStroke();
                        const QImage active = d.layerImage(0);
                        d.addAdjustmentLayer("invert");
                        d.setActiveLayer(0);
                        const QImage source = all ? d.composite() : active;
                        d.setTool("ellipticalSelect");
                        d.beginStroke(244, 244);
                        d.continueStroke(281, 282);
                        d.endStroke();
                        const auto before = d.selectionRegion();
                        const auto candidate =
                            referenceColorFlood(source, {255, 255}, 25, contiguous);
                        const QRegion expected = mode == 1   ? before.united(candidate)
                                                 : mode == 2 ? before.subtracted(candidate)
                                                 : mode == 3 ? before.intersected(candidate)
                                                             : candidate;
                        d.setSelectionSampleAllLayers(all);
                        d.setSelectionContiguous(contiguous);
                        d.setSelectionTolerance(25);
                        d.setSelectionMode(mode);
                        d.setTool("magicWand");
                        d.setLayerVisible(0, false);
                        d.setLayerVisible(0, true);
                        const int history = d.historyIndex();
                        d.beginStroke(255, 255);
                        QCOMPARE(d.selectionRegion(), expected);
                        if (expected != before) {
                            QCOMPARE(d.historyIndex(), history + 1);
                            d.undo();
                            QCOMPARE(d.selectionRegion(), before);
                            d.redo();
                            QCOMPARE(d.selectionRegion(), expected);
                        }
                    }
    }

    void quickSelectionRegionalDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (bool all : {false, true})
                for (bool enhance : {false, true})
                    for (int mode : {0, 1, 2, 3})
                        for (const QString &effect :
                             {QString{}, QStringLiteral("boxBlur"), QStringLiteral("noise")}) {
                            Document d;
                            d.setSelectionAntialias(
                                false); // Preserve the binary-selection reference.
                            QVERIFY(d.newDocument(517, 523, false, bits));
                            d.setBrushSize(41);
                            d.setBrushHardness(.7);
                            d.setColor(QColor(201, 43, 79, 189));
                            d.beginStroke(255, 255);
                            d.endStroke();
                            d.addLayer();
                            d.setColor(QColor(33, 187, 61, 137));
                            d.beginStroke(262, 252);
                            d.endStroke();
                            if (!effect.isEmpty())
                                d.addAdjustmentLayer(effect);
                            d.setActiveLayer(0);
                            d.setTool("ellipticalSelect");
                            d.beginStroke(244, 244);
                            d.continueStroke(281, 282);
                            d.endStroke();
                            d.setSelectionMode(mode);
                            d.setSelectionSampleAllLayers(all);
                            d.setSelectionEnhanceEdge(enhance);
                            d.setSelectionTolerance(25);
                            d.setBrushSize(9);
                            d.setTool("quickSelection");
                            d.beginStroke(0, 0);
                            d.continueStroke(255, 255);
                            d.continueStroke(516, 522);
                            d.endStroke();
                            const QImage mask = d.selectionMask();
                            for (int y = 0; y < mask.height(); ++y)
                                hash.addData(QByteArrayView(
                                    reinterpret_cast<const char *>(mask.constScanLine(y)),
                                    mask.width() * mask.depth() / 8));
                            const QRegion region = d.selectionRegion();
                            d.beginStroke(100, 100);
                            d.cancelStroke();
                            QCOMPARE(d.selectionRegion(), region);
                            QCOMPARE(d.selectionMask(), mask);
                        }
        QCOMPARE(
            hash.result().toHex(),
            filterReference("7376129ff7bec138618e931011e97cf886c57a1a49798aec0407213a28df11ae",
                            "668592579e0d8efb126cf66b5c9357783a185dbc78d05c5ec7eb9e3124b1faa8",
                            "317242ab1ec9982f76d81a0909a8dc2f0937085916022e4b73b96fa6bcce0a63"));
    }
    void quickSelectionHandlesCompactPlanesWithoutRebuildingDisplay()
    {
        for (int bits : {8, 16})
            for (bool transparent : {false, true})
                for (bool all : {false, true})
                    for (const QSize size : {QSize(517, 523), QSize(1, 1)}) {
                        Document d;
                        QVERIFY(d.newDocument(size.width(), size.height(), transparent, bits));
                        d.setTool("quickSelection");
                        d.setBrushSize(4);
                        d.setSelectionSampleAllLayers(all);
                        const QImage &cache = d.composite();
                        const auto    key   = cache.cacheKey();
                        d.setLayerVisible(0, false);
                        d.setLayerVisible(0, true);
                        d.beginStroke(0, 0);
                        d.endStroke();
                        QCOMPARE(d.selectionRegion(),
                                 QRegion(QRect(0, 0, 9, 9).intersected(QRect(QPoint{}, size))));
                        QCOMPARE(cache.cacheKey(), key);
                    }
    }

    void largeQuickSelectionProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_QUICK_SELECTION_PROBE"))
            QSKIP("Set PHOTOCRAP_QUICK_SELECTION_PROBE=1 to measure 24 MP selection gestures.");
        for (bool all : {false, true}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, 16));
            d.setBrushSize(12);
            d.setColor(Qt::red);
            d.beginStroke(80, 80);
            d.endStroke();
            d.setTool("quickSelection");
            d.setBrushSize(6);
            d.setSelectionSampleAllLayers(all);
            QElapsedTimer timer;
            timer.start();
            d.beginStroke(80, 80);
            d.continueStroke(85, 85);
            d.endStroke();
            const auto elapsed = timer.nsecsElapsed();
            QVERIFY(d.hasSelection());
            qInfo() << "24 MP / 16-bit quick selection, all layers, ns and bounds:" << all
                    << elapsed << d.selectionRegion().boundingRect();
        }
    }

    void smartSelectionsFollowColorAndCombineLikePhotoshop()
    {
        Document d;
        QVERIFY(d.newDocument(32, 16, true));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setTool("select");
        d.beginStroke(16, 0);
        d.continueStroke(31, 15);
        d.endStroke();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.deselect();

        d.setTool("magicWand");
        d.setSelectionTolerance(0);
        d.setSelectionContiguous(true);
        d.setSelectionMode(0);
        d.beginStroke(4, 8);
        d.setColor(Qt::green);
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(4, 8), QColor(Qt::green));
        QCOMPARE(d.composite().pixelColor(24, 8), QColor(Qt::blue));

        d.setSelectionMode(1);
        d.beginStroke(24, 8);
        d.setColor(Qt::yellow);
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(4, 8), QColor(Qt::yellow));
        QCOMPARE(d.composite().pixelColor(24, 8), QColor(Qt::yellow));

        d.deselect();
        d.setSelectionMode(0);
        d.setTool("quickSelection");
        d.setBrushSize(4);
        d.beginStroke(4, 8);
        d.continueStroke(8, 8);
        d.endStroke();
        d.setColor(Qt::cyan);
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(4, 8), QColor(Qt::cyan));
        QCOMPARE(d.composite().pixelColor(24, 8), QColor(Qt::yellow));
    }
    void selectedClipboardDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (bool ellipse : {false, true})
                for (bool pendingFeather : {false, true})
                    for (const QString &effect :
                         {QString{}, QStringLiteral("boxBlur"), QStringLiteral("noise")}) {
                        Document d;
                        d.setSelectionAntialias(false); // Preserve the binary-selection reference.
                        QVERIFY(d.newDocument(517, 523, true, bits));
                        d.setBrushSize(81);
                        d.setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
                        d.beginStroke(256, 255);
                        d.endStroke();
                        d.addLayer();
                        d.setColor(QColor::fromRgba64(45678, 12345, 56789, 23456));
                        d.beginStroke(263, 260);
                        d.endStroke();
                        d.setLayerBlend(1, 8);
                        if (!effect.isEmpty())
                            d.addAdjustmentLayer(effect);
                        d.setTool(ellipse ? "ellipticalSelect" : "select");
                        d.beginStroke(247, 249);
                        d.continueStroke(279, 280);
                        d.endStroke();
                        if (pendingFeather)
                            d.modifySelection("feather", 2);
                        d.setDisplayChannel(1);
                        const QImage &cache = d.composite();
                        const auto    key   = cache.cacheKey();
                        d.setLayerVisible(0, false);
                        d.setLayerVisible(0, true);
                        QVERIFY(
                            !d.selectionBusy()); // Changing the source cancels queued feathering.
                        const int history = d.historyIndex();
                        d.copyMerged();
                        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
                        const QImage image = QGuiApplication::clipboard()->image();
                        QVERIFY(!image.isNull());
                        QCOMPARE(image.format(), d.workingFormat());
                        QCOMPARE(d.historyIndex(), history);
                        for (int y = 0; y < image.height(); ++y)
                            hash.addData(QByteArrayView(
                                reinterpret_cast<const char *>(image.constScanLine(y)),
                                image.width() * image.depth() / 8));
                        if (effect != "noise")
                            QCOMPARE(cache.cacheKey(), key);
                        d.deselect();
                        d.copyMerged();
                        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
                        QCOMPARE(QGuiApplication::clipboard()->image(), d.composite());
                    }
        QCOMPARE(
            hash.result().toHex(),
            filterReference("c775db53fad8e01d5fbf270fbed9745d586c59884cd1aac2dd050eed1bdcb77c",
                            "fba56b9c727d606f5ac31b5831999b03a4e9e7314f4c15672df73f92376bfef9",
                            "a0fae7a70b4681bae0fb3e8ae9afcf532b965411f0064755758e9ef378bcb90b"));
    }

    void featheredClipboardMatchesWholeImageReference()
    {
        for (int bits : {8, 16})
            for (bool ellipse : {false, true})
                for (const QString &effect : {QStringLiteral("boxBlur"), QStringLiteral("noise")}) {
                    Document d;
                    QVERIFY(d.newDocument(517, 523, true, bits));
                    d.setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
                    d.setBrushSize(81);
                    d.beginStroke(255, 255);
                    d.endStroke();
                    d.addAdjustmentLayer(effect);
                    d.setTool(ellipse ? "ellipticalSelect" : "select");
                    d.beginStroke(247, 249);
                    d.continueStroke(279, 280);
                    d.endStroke();
                    d.modifySelection("feather", 2);
                    QTRY_VERIFY_WITH_TIMEOUT(!d.selectionBusy(), 5000);
                    const QImage mask =
                        d.selectionMask().convertToFormat(QImage::Format_Grayscale8);
                    bool soft = false;
                    for (int y = 0; y < mask.height(); ++y)
                        for (int x = 0; x < mask.width(); ++x)
                            soft |= mask.constScanLine(y)[x] > 0 && mask.constScanLine(y)[x] < 255;
                    QVERIFY(soft);
                    const QImage full     = d.composite();
                    const QRect  bounds   = d.selectionRegion().boundingRect();
                    QImage       expected = ImageUtils::blank(bounds.size(), d.workingFormat());
                    {
                        QPainter painter(&expected);
                        painter.setClipRegion(d.selectionRegion().translated(-bounds.topLeft()));
                        painter.drawImage(-bounds.topLeft(), full);
                    }
                    SelectionCoverage::attenuate(expected, mask, bounds.topLeft());
                    d.setLayerVisible(0, false);
                    d.setLayerVisible(0, true);
                    const int history = d.historyIndex();
                    d.copyMerged();
                    QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
                    QCOMPARE(QGuiApplication::clipboard()->image(), expected);
                    QCOMPARE(d.historyIndex(), history);
                }
    }

    void adjustmentPipettesPreserveNativeSamplesAndDisplayCache()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(517, 523, true, bits));
            d.setBrushSize(81);
            d.setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
            d.beginStroke(256, 255);
            d.endStroke();
            d.addAdjustmentLayer("curves");
            const QImage  reference = d.composite();
            const QImage &cache     = d.composite();
            for (QPoint point :
                 {QPoint(-10, -3), QPoint(254, 255), QPoint(256, 256), QPoint(600, 600)}) {
                const auto key = cache.cacheKey();
                d.setLayerVisible(0, false);
                d.setLayerVisible(0, true);
                const int    history = d.historyIndex();
                const QPoint clamped(qBound(0, point.x(), d.width() - 1),
                                     qBound(0, point.y(), d.height() - 1));
                QCOMPARE(d.sampleCompositeColor(point.x(), point.y()),
                         reference.pixelColor(clamped));
                QCOMPARE(cache.cacheKey(), key);
                QCOMPARE(d.historyIndex(), history);
            }
            for (const QString &mode :
                 {QStringLiteral("black"), QStringLiteral("gray"), QStringLiteral("white")}) {
                const QColor expected = d.composite().pixelColor(255, 255);
                const auto   key      = cache.cacheKey();
                d.setLayerVisible(0, false);
                d.setLayerVisible(0, true);
                QCOMPARE(d.sampleCurvePoint(mode, 255, 255), expected);
                QCOMPARE(cache.cacheKey(), key);
            }
        }
    }

    void eyedropperNativeTileBoundaryDigest()
    {
        QTemporaryDir      directory;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16}) {
            QImage source(517, 523,
                          bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                     : QImage::Format_ARGB32_Premultiplied);
            source.setColorSpace(QColorSpace::DisplayP3);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(x, y,
                                         QColor::fromRgba64(ushort(x * 173), ushort(y * 199),
                                                            ushort(x * 37 + y * 67),
                                                            ushort((x * 137 + y * 211) % 65536)));
            const auto file = QUrl::fromLocalFile(directory.filePath("picker.png"));
            QVERIFY(source.save(file.toLocalFile()));
            Document d;
            QVERIFY(d.openFile(file));
            d.setEyedropperSource(1);
            for (bool mask : {false, true}) {
                if (mask) {
                    d.addLayerMask();
                    d.setColor(Qt::black);
                    d.setBrushSize(35);
                    d.setBrushHardness(1);
                    d.setBrushSmoothing(0);
                    d.beginStroke(255, 255);
                    d.endStroke();
                }
                const auto history = d.history();
                const auto bytes   = d.memoryUsage()["layerBytes"];
                for (int size : {1, 3, 5, 11, 31, 51, 101}) {
                    d.setEyedropperSize(size);
                    for (QPoint point : {QPoint(0, 0), QPoint(255, 255), QPoint(256, 256),
                                         QPoint(513, 519), QPoint(516, 522)}) {
                        const auto  color = d.sampleToolColor(point.x(), point.y()).rgba64();
                        QByteArray  encoded;
                        QDataStream stream(&encoded, QIODevice::WriteOnly);
                        stream << color.red() << color.green() << color.blue() << color.alpha();
                        hash.addData(encoded);
                    }
                }
                QCOMPARE(d.history(), history);
                QCOMPARE(d.memoryUsage()["layerBytes"], bytes);
            }
        }
        compareRasterDigest(
            hash.result().toHex(),
            filterReference("8cbfba681bbdb74e073f0ded5b4bbc6d854d6aff4d899953dcdb89fd98b20317",
                            "8cbfba681bbdb74e073f0ded5b4bbc6d854d6aff4d899953dcdb89fd98b20317",
                            "79cbae5a3e2d6acfb3ca849b012687ea240dfa5051c6c07c8bb695662c5fe6ae",
                            "79cbae5a3e2d6acfb3ca849b012687ea240dfa5051c6c07c8bb695662c5fe6ae"),
            "8cbfba681bbdb74e073f0ded5b4bbc6d854d6aff4d899953dcdb89fd98b20317");
    }
    void largeNativeEyedropperProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_EYEDROPPER_PROBE"))
            QSKIP("Set PHOTOCRAP_EYEDROPPER_PROBE=1 to measure repeated native 24 MP sampling.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setBrushSize(12);
        d.setBrushHardness(1);
        d.setColor(Qt::red);
        d.beginStroke(100, 100);
        d.endStroke();
        d.setEyedropperSource(1);
        d.setEyedropperSize(101);
        QElapsedTimer timer;
        timer.start();
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int i = 0; i < 30; ++i) {
            const auto  color = d.sampleToolColor(80 + i, 80 + i).rgba64();
            QByteArray  encoded;
            QDataStream stream(&encoded, QIODevice::WriteOnly);
            stream << color.red() << color.green() << color.blue() << color.alpha();
            hash.addData(encoded);
        }
        qInfo() << "Thirty 24 MP / 16-bit active-layer samples:" << timer.elapsed() << "ms"
                << hash.result().toHex();
    }
    void eyedropperPointAveragesSourcesAndBackgroundDoNotEditPixels()
    {
        QTemporaryDir dir;
        QImage        image(7, 7, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        image.setPixelColor(3, 3, Qt::red);
        const QString path = dir.filePath("picker.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setEyedropperSource(1);
        d.setEyedropperSize(1);
        QCOMPARE(d.sampleToolColor(3, 3), QColor(Qt::red));
        d.setEyedropperSize(3);
        QCOMPARE(d.eyedropperSize(), 3);
        QCOMPARE(d.sampleToolColor(3, 3), QColor(28, 0, 0));
        d.setEyedropperSize(5);
        QCOMPARE(d.sampleToolColor(3, 3), QColor(10, 0, 0));
        d.setEyedropperSize(101);
        QCOMPARE(d.sampleToolColor(0, 0), QColor(5, 0, 0));
        d.setEyedropperSize(-100);
        QCOMPARE(d.eyedropperSize(), 1);
        d.setEyedropperSize(10000);
        QCOMPARE(d.eyedropperSize(), 101);
        d.setEyedropperSize(1);
        QVERIFY(!d.sampleToolColor(-1, 3).isValid());
        QVERIFY(!d.sampleToolColor(7, 3).isValid());
        d.addLayer();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setActiveLayer(0);
        d.setEyedropperSource(0);
        QCOMPARE(d.sampleToolColor(3, 3), QColor(Qt::blue));
        d.setDisplayChannel(1);
        QCOMPARE(d.sampleToolColor(3, 3),
                 QColor(Qt::blue)); // Colour sampling ignores channel display.
        d.setEyedropperSource(1);
        QCOMPARE(d.sampleToolColor(3, 3), QColor(Qt::red));
        const int    history = d.historyIndex();
        const QImage pixels  = d.layerImage(0);
        d.setTool("picker");
        d.setColor(Qt::green);
        d.setSecondaryColor(Qt::white);
        d.beginStroke(3, 3, true);
        d.endStroke();
        QCOMPARE(d.secondaryColor(), QColor(Qt::red));
        QCOMPARE(d.color(), QColor(Qt::green));
        d.beginStroke(3, 3);
        d.endStroke();
        QCOMPARE(d.color(), QColor(Qt::red));
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), pixels);
        d.setEyedropperRing(false);
        QVERIFY(!d.eyedropperRing());
    }

    void eyedropperAveragesPremultipliedAlphaAndSamplesMasks()
    {
        QTemporaryDir dir;
        QImage        image(3, 3, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        image.setPixelColor(1, 1, QColor(255, 0, 0, 128));
        const QString path = dir.filePath("alpha-picker.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setEyedropperSource(1);
        d.setEyedropperSize(3);
        const QColor sample = d.sampleToolColor(1, 1);
        QCOMPARE(sample.red(), 255);
        QCOMPARE(sample.alpha(), 14);
        d.addLayerMask();
        d.setEditingMask(true);
        d.setColor(QColor(70, 70, 70));
        d.fillWithColor(true);
        QCOMPARE(d.sampleToolColor(1, 1), QColor(70, 70, 70));
    }

    void eyedropperUsesExactFullResolutionOncePreviewFinishes()
    {
        QTemporaryDir dir;
        QImage        image(1800, 1200, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        image.setPixelColor(801, 601, Qt::red);
        const QString path = dir.filePath("precise-picker.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setPreviewSize(600, 400);
        QSignalSpy rendered(&d, &Document::imageChanged);
        d.addAdjustmentLayer("brightnessContrast");
        QTRY_VERIFY_WITH_TIMEOUT(rendered.count() >= 2, 5000);
        d.setEyedropperSource(0);
        d.setEyedropperSize(1);
        const QColor exact = d.composite().pixelColor(801, 601);
        QCOMPARE(d.sampleToolColor(801, 601), exact);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 500; ++i)
            QVERIFY(d.sampleToolColor(801, 601).isValid());
        QVERIFY2(timer.elapsed() < 500,
                 "Moving the eyedropper must reuse the completed composition");
    }

    void artHistoryAllocatesOnlyLocalTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto before     = d.gpuLayerStack().layers.first().image.region({70, 70, 70, 70});
        const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
        d.setTool("artHistoryBrush");
        d.setArtHistoryArea(20);
        for (int style = 0; style < 10; ++style) {
            d.setArtHistoryStyle(style);
            d.beginStroke(100, 100);
            d.continueStroke(110, 110);
            const auto usage = d.memoryUsage();
            QVERIFY(usage["strokeCoverageTiles"].toInt() > 0);
            QVERIFY(usage["strokeCoverageBytes"].toLongLong() <= 256LL * 256 * 4);
            QVERIFY(usage["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 4);
            d.cancelStroke();
            QCOMPARE(d.gpuLayerStack().layers.first().image.region({70, 70, 70, 70}), before);
        }
        // Extreme clusters clipped by a tiny image still sample valid source pixels.
        QVERIFY(d.newDocument(31, 29, false));
        d.setArtHistoryArea(500);
        d.setBrushSize(1000);
        d.beginStroke(.25, .75);
        d.continueStroke(30.75, 28.25);
        d.endStroke();
        QCOMPARE(d.layerImage(0).size(), QSize(31, 29));
    }
    void artHistoryStylesInterpretSourceLocallyAndUndo()
    {
        QTemporaryDir dir;
        QImage        texture(523, 531, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < texture.height(); ++y)
            for (int x = 0; x < texture.width(); ++x)
                texture.setPixel(
                    x, y, qRgb((x * 17 + y * 3) % 256, (y * 13) % 256, (x * 5 + y * 11) % 256));
        const QString path = dir.filePath("art-source.png");
        QVERIFY(texture.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("artHistoryBrush");
        QCOMPARE(d.tool(), QString("artHistoryBrush"));
        d.setHistoryBrushSource(d.historyIndex());
        d.setBrushSize(20);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        d.setArtHistoryArea(40);
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        QList<QImage>      results;
        const int          history = d.historyIndex();
        for (int style = 0; style < 10; ++style) {
            d.setArtHistoryStyle(style);
            d.beginStroke(253.25, 251.75);
            d.continueStroke(291.5, 266.25);
            d.endStroke();
            const QImage painted = d.layerImage(0);
            QVERIFY(painted != original);
            QCOMPARE(painted.pixel(5, 5), original.pixel(5, 5));
            QCOMPARE(painted.pixel(190, 150), original.pixel(190, 150));
            QCOMPARE(d.historyIndex(), history + 1);
            for (const QImage &other : results)
                QVERIFY(painted != other);
            results.append(painted);
            pixels.addData(QByteArrayView(reinterpret_cast<const char *>(painted.constBits()),
                                          painted.sizeInBytes()));
            d.undo();
            QCOMPARE(d.layerImage(0), original);
            d.redo();
            QCOMPARE(d.layerImage(0), painted);
            d.undo();
        }
        qInfo() << "Art history pixels, ten styles" << pixels.result().toHex();
        d.beginStroke(253.25, 251.75);
        d.continueStroke(291.5, 266.25);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.setArtHistoryStyle(99);
        QCOMPARE(d.artHistoryStyle(), 9);
        d.setArtHistoryArea(999);
        QCOMPARE(d.artHistoryArea(), 500);
        d.setArtHistoryArea(-1);
        QCOMPARE(d.artHistoryArea(), 1);
        d.setArtHistoryTolerance(120);
        QCOMPARE(d.artHistoryTolerance(), 100);
        d.setArtHistoryTolerance(-5);
        QCOMPARE(d.artHistoryTolerance(), 0);
    }

    void artHistoryToleranceOpacitySelectionAndProtection()
    {
        Document d;
        d.newDocument(160, 120);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setHistoryBrushSource(d.historyIndex());
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        const QImage blue = d.layerImage(0);
        d.setTool("artHistoryBrush");
        d.setArtHistoryStyle(5);
        d.setArtHistoryArea(1);
        d.setBrushSize(40);
        d.setBrushHardness(1);
        d.setBrushOpacity(.5);
        d.setBrushFlow(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        d.beginStroke(80, 60);
        d.endStroke();
        const QColor half = d.layerImage(0).pixelColor(80, 60);
        QVERIFY(qAbs(half.red() - 128) <= 2);
        QVERIFY(qAbs(half.blue() - 127) <= 2);
        d.undo();
        d.setBrushOpacity(1);
        d.setArtHistoryTolerance(100);
        const int noop = d.historyIndex();
        d.beginStroke(80, 60);
        d.endStroke();
        QCOMPARE(d.layerImage(0), blue);
        QCOMPARE(d.historyIndex(), noop);
        d.setArtHistoryTolerance(90);
        d.beginStroke(80, 60);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(80, 60), QColor(Qt::red));
        d.undo();
        d.setTool("ellipticalSelect");
        d.beginStroke(60, 40);
        d.continueStroke(100, 80);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        d.setTool("artHistoryBrush");
        d.setArtHistoryTolerance(0);
        d.setArtHistoryArea(100);
        d.beginStroke(80, 60);
        d.endStroke();
        const QImage selected = d.layerImage(0);
        QVERIFY(selected != blue);
        for (int y = 0; y < selected.height(); ++y)
            for (int x = 0; x < selected.width(); ++x)
                if (!selection.contains(QPoint(x, y)))
                    QCOMPARE(selected.pixel(x, y), blue.pixel(x, y));
        d.undo();
        d.deselect();
        d.setLayerLocked(0, true);
        const int locked = d.historyIndex();
        d.beginStroke(80, 60);
        d.endStroke();
        QCOMPARE(d.historyIndex(), locked);
        QCOMPARE(d.layerImage(0), blue);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask      = d.maskImage(0);
        const int    maskState = d.historyIndex();
        d.beginStroke(80, 60);
        d.endStroke();
        QCOMPARE(d.maskImage(0), mask);
        QCOMPARE(d.historyIndex(), maskState);
        d.setEditingMask(false);
        d.duplicateLayer();
        const int missing = d.historyIndex();
        d.beginStroke(80, 60);
        d.endStroke();
        QCOMPARE(d.historyIndex(), missing);
    }

    void artHistoryAreaControlsFootprintAndUhdStrokeRemainsLocal()
    {
        Document d;
        d.newDocument(3840, 2160);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        d.setHistoryBrushSource(d.historyIndex());
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        d.setTool("artHistoryBrush");
        d.setArtHistoryStyle(5);
        d.setBrushSize(16);
        d.setBrushHardness(1);
        d.setBrushFlow(1);
        d.setBrushOpacity(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        auto paintedCount = [&]() {
            int          count = 0;
            const QImage image = d.layerImage(0);
            for (int y = 900; y < 1100; ++y)
                for (int x = 900; x < 1100; ++x)
                    if (image.pixelColor(x, y) != QColor(Qt::blue))
                        ++count;
            return count;
        };
        d.setArtHistoryArea(1);
        d.beginStroke(1000, 1000);
        d.endStroke();
        const int small = paintedCount();
        QVERIFY(small > 0);
        d.undo();
        d.setArtHistoryArea(100);
        const int     history = d.historyIndex();
        QElapsedTimer timer;
        timer.start();
        d.beginStroke(1000, 1000);
        d.continueStroke(1010, 1000);
        d.endStroke();
        QVERIFY2(timer.elapsed() < 1000, "A small art gesture must not process the full UHD image");
        QVERIFY(paintedCount() > small * 2);
        QCOMPARE(d.layerImage(0).pixelColor(2000, 1000), QColor(Qt::blue));
        QCOMPARE(d.historyIndex(), history + 1);
    }

    void historyBrushUsesMappedVersionsAndLocalTiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto before = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
        d.configureScratchCache(directory.path(), 256LL * 1024 * 1024);
        d.configurePlaneRamMiB(0);
        QTRY_VERIFY_WITH_TIMEOUT(d.scratchCacheUsage()["diskBytes"].toLongLong() > 0, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0), 10000);
        d.setTool("historyBrush");
        QVERIFY(d.historyBrushSourceAvailable());
        d.beginStroke(100, 100);
        d.continueStroke(110, 110);
        const auto usage = d.memoryUsage();
        QVERIFY(usage["strokeCoverageTiles"].toInt() > 0);
        QVERIFY(usage["strokeCoverageBytes"].toLongLong() <= 256LL * 256 * 4);
        QVERIFY(usage["tileHeapBytes"].toLongLong() <= 256LL * 256 * 4);
        d.endStroke();
        const auto after = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
        QVERIFY(after != before);
        d.clearScratchCache();
        d.undo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30}), before);
        d.redo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30}), after);
    }
    void historyBrushTileBordersKeepNativeReference()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(523, 531, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y,
                                    QColor((x * 17 + y * 3) % 256, (y * 13) % 256,
                                           (x * 5 + y * 11) % 256, (x + y * 3) % 256));
        const auto url = QUrl::fromLocalFile(directory.filePath("history.png"));
        QVERIFY(image.save(url.toLocalFile()));
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int blend : {0, 3, 7}) {
            Document d;
            QVERIFY(d.openFile(url));
            d.setHistoryBrushSource(0);
            d.setColor(QColor(220, 40, 90));
            d.fillWithColor(true);
            const auto before = d.layerImage(0);
            d.setTool("ellipticalSelect");
            d.beginStroke(242, 241);
            d.continueStroke(289, 284);
            d.endStroke();
            d.modifySelection("feather", 2);
            d.setTool("historyBrush");
            d.setBrushBlend(blend);
            d.setBrushSize(27);
            d.setBrushHardness(.51);
            d.setBrushFlow(.57);
            d.setBrushOpacity(.63);
            d.setBrushSmoothing(0);
            d.beginStroke(253.25, 251.75);
            d.continueStroke(271.5, 266.25);
            d.endStroke();
            const auto after = d.layerImage(0);
            QVERIFY(after != before);
            pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                          after.sizeInBytes()));
            for (const QRect &outside : QRegion(after.rect()) - QRegion(235, 233, 55, 55))
                QCOMPARE(after.copy(outside), before.copy(outside));
            d.undo();
            QCOMPARE(d.layerImage(0), before);
            d.redo();
            QCOMPARE(d.layerImage(0), after);
            d.beginStroke(260, 260);
            d.cancelStroke();
            QCOMPARE(d.layerImage(0), after);
        }
        qInfo() << "History brush pixels" << pixels.result().toHex();
    }
    void historyBrushRestoresOnlyPaintedPixelsAndUndoesOnce()
    {
        Document d;
        d.newDocument(160, 100);
        const QImage initial = d.layerImage(0);
        QCOMPARE(d.historyBrushSourceIndex(), 0);
        QVERIFY(d.historyBrushSourceAvailable());
        d.setColor(Qt::red);
        d.fillWithColor(true);
        const QImage red     = d.layerImage(0);
        const int    history = d.historyIndex();
        d.setTool("historyBrush");
        QCOMPARE(d.tool(), QString("historyBrush"));
        d.setBrushSize(20);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushSmoothing(0);
        d.setBrushSpacing(.1);
        d.setBrushBlend(0);
        d.setColor(Qt::green); // Foreground colour is irrelevant to restoration.
        d.beginStroke(40, 50);
        d.continueStroke(110, 50);
        d.endStroke();
        const QImage restored = d.layerImage(0);
        QCOMPARE(restored.pixel(70, 50), initial.pixel(70, 50));
        QCOMPARE(restored.pixel(20, 20), red.pixel(20, 20));
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.historyBrushSourceIndex(), 0);
        d.undo();
        QCOMPARE(d.layerImage(0), red);
        d.redo();
        QCOMPARE(d.layerImage(0), restored);
        d.beginStroke(30, 30);
        d.continueStroke(80, 30);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), restored);
        QCOMPARE(d.historyIndex(), history + 1);
        d.setHistoryBrushSource(d.historyIndex());
        const int noop = d.historyIndex();
        d.beginStroke(70, 50);
        d.endStroke();
        QCOMPARE(d.historyIndex(), noop);
    }

    void historyBrushSourceSelectionFutureStatesAndDiscardedBranches()
    {
        Document d;
        d.newDocument(100, 80);
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setHistoryBrushSource(
            1); // State after blue fill, not the red fill labelled in snapshot 1.
        QCOMPARE(d.historyBrushSourceIndex(), 1);
        QCOMPARE(d.layerImage(0).pixelColor(50, 40), QColor(Qt::red));
        const int history = d.historyIndex();
        d.setTool("historyBrush");
        d.setBrushSize(20);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(50, 40), QColor(Qt::blue));
        QCOMPARE(d.layerImage(0).pixelColor(5, 5), QColor(Qt::red));
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        d.undo(); // Blue is current, red is the next redo state.
        QCOMPARE(d.historyIndex(), 1);
        d.setHistoryBrushSource(2);
        QCOMPARE(d.historyBrushSourceIndex(), 2);
        QVERIFY(d.canRedo());
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(50, 40), QColor(Qt::red));
        QCOMPARE(d.layerImage(0).pixelColor(5, 5), QColor(Qt::blue));
        QVERIFY(!d.canRedo());
        QCOMPARE(d.historyBrushSourceIndex(), -1);
        d.beginStroke(25, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(25, 40), QColor(Qt::red));
        QVERIFY(d.historyBrushSourceAvailable());
        const int retainedIndex = d.historyBrushSourceIndex();
        d.setHistoryBrushSource(-1);
        d.setHistoryBrushSource(999);
        QCOMPARE(d.historyBrushSourceIndex(), retainedIndex);
    }

    void historyBrushRestoresTransparentPixelsAndHonoursOpacityFlowAndSelection()
    {
        Document d;
        d.newDocument(100, 80);
        d.addLayer();
        const int layer = d.activeLayer();
        d.setHistoryBrushSource(d.historyIndex()); // Empty layer exists at this state.
        const QImage transparent = d.layerImage(layer);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setTool("select");
        d.beginStroke(40, 20);
        d.continueStroke(70, 60);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        d.setTool("historyBrush");
        d.setBrushSize(50);
        d.setBrushHardness(1);
        d.setBrushFlow(1);
        d.setBrushOpacity(.5);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        d.beginStroke(50, 40);
        d.endStroke();
        const QColor half = d.layerImage(layer).pixelColor(50, 40);
        QVERIFY(half.alpha() >= 126 && half.alpha() <= 128);
        QCOMPARE(half.red(), 255);
        QCOMPARE(d.layerImage(layer).pixelColor(35, 40), QColor(Qt::red));
        QCOMPARE(d.selectionRegion(), selection);
        d.undo();
        d.setBrushOpacity(1);
        d.setBrushFlow(.5);
        d.beginStroke(50, 40);
        d.endStroke();
        QVERIFY(d.layerImage(layer).pixelColor(50, 40).alpha() >= 126);
        QVERIFY(d.layerImage(layer).pixelColor(50, 40).alpha() <= 128);
        d.undo();
        d.setBrushFlow(1);
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(layer).pixel(50, 40), transparent.pixel(50, 40));
        QCOMPARE(d.layerImage(layer).pixelColor(35, 40), QColor(Qt::red));
        d.undo(); // Undo the stroke before creating a separate deselection history entry.
        d.deselect();
        d.setBrushSize(20);
        d.setBrushHardness(0);
        d.beginStroke(50, 40);
        d.endStroke();
        const int alphaCentre = d.layerImage(layer).pixelColor(50, 40).alpha();
        const int alphaEdge   = d.layerImage(layer).pixelColor(58, 40).alpha();
        QVERIFY(alphaCentre < alphaEdge);
        QVERIFY(alphaEdge < 255);
    }

    void historyBrushFollowsLayerIdentityAndRejectsMissingLayersMasksAndSizeChanges()
    {
        Document d;
        d.newDocument(120, 80);
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.addLayer();
        d.setColor(Qt::green);
        d.fillWithColor(true);
        d.setHistoryBrushSource(d.historyIndex());
        const QImage green = d.layerImage(1);
        d.moveLayer(-1);
        QCOMPARE(d.activeLayer(), 0);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        const QImage other = d.layerImage(1);
        d.setTool("historyBrush");
        d.setBrushSize(20);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        QVERIFY(d.historyBrushSourceAvailable());
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixel(50, 40), green.pixel(50, 40));
        QCOMPARE(d.layerImage(1), other);
        d.duplicateLayer();
        QVERIFY(!d.historyBrushSourceAvailable());
        const int    missing   = d.historyIndex();
        const QImage duplicate = d.layerImage(d.activeLayer());
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.layerImage(d.activeLayer()), duplicate);
        QCOMPARE(d.historyIndex(), missing);
        d.setHistoryBrushSource(d.historyIndex());
        d.setLayerLocked(d.activeLayer(), true);
        const int locked = d.historyIndex();
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.historyIndex(), locked);
        d.setLayerLocked(d.activeLayer(), false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask        = d.maskImage(d.activeLayer());
        const int    maskHistory = d.historyIndex();
        d.beginStroke(50, 40);
        d.endStroke();
        QCOMPARE(d.maskImage(d.activeLayer()), mask);
        QCOMPARE(d.historyIndex(), maskHistory);
        QVERIFY(!d.historyBrushSourceAvailable());
        d.setEditingMask(false);
        d.resizeImage(60, 40);
        QVERIFY(!d.historyBrushSourceAvailable());
        const int resized = d.historyIndex();
        d.beginStroke(25, 20);
        d.endStroke();
        QCOMPARE(d.historyIndex(), resized);
        d.setHistoryBrushSource(d.historyIndex());
        QVERIFY(d.historyBrushSourceAvailable());
        d.newDocument(20, 20);
        QCOMPARE(d.historyBrushSourceIndex(), 0);
        QVERIFY(d.historyBrushSourceAvailable());
    }

    void historyBrushBlendModesAndRetainedSourceSurviveHistoryTrimming()
    {
        Document d;
        d.newDocument(64, 64);
        d.setColor(QColor(128, 128, 128));
        d.fillWithColor(true);
        d.setHistoryBrushSource(1);
        d.setColor(QColor(200, 200, 200));
        d.fillWithColor(true);
        d.setTool("historyBrush");
        d.setBrushSize(20);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushSmoothing(0);
        d.setBrushBlend(3);
        d.beginStroke(32, 32);
        d.endStroke();
        QVERIFY(qAbs(d.layerImage(0).pixelColor(32, 32).red() - 100) <= 2);
        QCOMPARE(d.layerImage(0).pixelColor(5, 5), QColor(200, 200, 200));
        for (int i = 0; i < 45; ++i) {
            d.setColor(QColor(i + 10, 20, 30));
            d.fillWithColor(true);
        }
        QVERIFY(d.historyIndex() <= 40);
        QCOMPARE(d.historyBrushSourceIndex(), -1);
        QVERIFY(d.historyBrushSourceAvailable());
        d.setBrushBlend(0);
        d.beginStroke(32, 32);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(32, 32), QColor(128, 128, 128));
    }

    void historyBrushUhdGestureKeepsOutsidePixelsAndOneUndo()
    {
        Document d;
        d.newDocument(3840, 2160);
        const QColor original = d.layerImage(0).pixelColor(10, 10);
        d.setColor(Qt::red);
        d.fillWithColor(true);
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        const int history = d.historyIndex();
        d.setTool("historyBrush");
        d.setBrushSize(48);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setBrushBlend(0);
        d.setBrushSmoothing(0);
        QElapsedTimer timer;
        timer.start();
        d.beginStroke(100, 100);
        d.continueStroke(220, 100);
        d.endStroke();
        QVERIFY2(timer.elapsed() < 1000,
                 "Small history brush gestures must stay local on UHD images");
        QCOMPARE(d.layerImage(0).pixelColor(160, 100), original);
        QCOMPARE(d.layerImage(0).pixelColor(500, 500), QColor(Qt::red));
        QCOMPARE(d.historyIndex(), history + 1);
    }

    void removalBrushAndLoopRepairLocallyWithOneUndo()
    {
        QTemporaryDir dir;
        QImage        image(200, 140, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const int grey = y % 6 < 3 ? 160 : 170;
                image.setPixel(x, y, qRgb(grey, grey, grey));
            }
        QPainter painter(&image);
        painter.fillRect(64, 60, 12, 12, Qt::red);
        painter.end();
        const QString path = dir.filePath("remove.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.setTool("remove");
        QCOMPARE(d.tool(), QString("remove"));
        d.setBrushSize(28);
        d.beginStroke(70, 66);
        const QRegion marked = d.removeRegion();
        QVERIFY(marked.contains(QPoint(70, 66)));
        QCOMPARE(d.layerImage(0), original);
        d.endStroke();
        QVERIFY(d.removeBusy());
        QCOMPARE(d.historyIndex(), history);
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QCOMPARE(d.historyIndex(), history + 1);
        QVERIFY(!d.removeHasPending());
        const QImage repaired = d.layerImage(0);
        QVERIFY(repaired.pixelColor(70, 66).red() >= 155);
        QVERIFY(repaired.pixelColor(70, 66).green() >= 155);
        QVERIFY(repaired.pixel(70, 65) != repaired.pixel(70, 68));
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (!marked.contains(QPoint(x, y)))
                    QCOMPARE(repaired.pixel(x, y), original.pixel(x, y));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0), repaired);
        d.undo();
        d.setRemoveAfterEachStroke(false);
        d.setBrushSize(4);
        d.beginStroke(58, 54);
        d.continueStroke(82, 54);
        d.continueStroke(82, 78);
        d.continueStroke(58, 78);
        d.continueStroke(58, 55);
        d.endStroke();
        QVERIFY(d.removeRegion().contains(QPoint(70, 66)));
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), original);
        d.applyRemoval();
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QVERIFY(d.layerImage(0).pixelColor(70, 66).green() >= 155);
        QCOMPARE(d.historyIndex(), history + 1);
    }

    void removalBatchSubtractSelectionAndCancellation()
    {
        Document d;
        d.newDocument(160, 100);
        d.setTool("select");
        d.beginStroke(35, 20);
        d.continueStroke(110, 80);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        const QImage  original  = d.layerImage(0);
        const int     history   = d.historyIndex();
        d.setTool("remove");
        d.setRemoveAfterEachStroke(false);
        d.setBrushSize(24);
        d.beginStroke(35, 35);
        d.continueStroke(60, 35);
        d.endStroke();
        d.beginStroke(90, 65);
        d.endStroke();
        QVERIFY((d.removeRegion() - selection).isEmpty());
        QVERIFY(d.removeRegion().contains(QPoint(60, 35)));
        QVERIFY(d.removeRegion().contains(QPoint(90, 65)));
        const QRegion both = d.removeRegion();
        d.setBrushSize(10);
        d.beginStroke(60, 35, true);
        d.endStroke();
        QVERIFY(!d.removeRegion().contains(QPoint(60, 35)));
        QVERIFY(d.removeRegion().contains(QPoint(90, 65)));
        QVERIFY((d.removeRegion() - both).isEmpty());
        d.setRemoveSubtract(true);
        d.beginStroke(90, 65);
        d.endStroke();
        QVERIFY(!d.removeRegion().contains(QPoint(90, 65)));
        d.cancelStroke();
        QVERIFY(!d.removeHasPending());
        QCOMPARE(d.selectionRegion(), selection);
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.setRemoveSubtract(false);
        d.beginStroke(55, 45);
        d.endStroke();
        d.applyRemoval();
        QVERIFY(d.removeBusy());
        d.cancelRemoval();
        QTest::qWait(100);
        QVERIFY(!d.removeBusy());
        QVERIFY(!d.removeHasPending());
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(55, 45);
        d.endStroke();
        d.setTool("brush");
        QVERIFY(!d.removeHasPending());
    }

    void removalSamplesVisibleLayersIntoEmptyLayerAndRespectsMasksLocks()
    {
        QTemporaryDir dir;
        QImage        image(180, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(150, 150, 150));
        QPainter painter(&image);
        painter.fillRect(54, 54, 12, 12, Qt::red);
        painter.end();
        const QString path = dir.filePath("remove-layers.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage base = d.layerImage(0);
        d.addLayer();
        const int active = d.activeLayer(), history = d.historyIndex();
        d.setTool("remove");
        d.setRemoveSampleAllLayers(true);
        d.setBrushSize(32);
        d.beginStroke(60, 60);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        const QImage result = d.layerImage(active);
        QVERIFY(result.pixelColor(60, 60).alpha() > 240);
        QVERIFY(qAbs(result.pixelColor(60, 60).red() - 150) <= 3);
        QCOMPARE(result.pixelColor(10, 10).alpha(), 0);
        QCOMPARE(d.layerImage(0), base);
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        d.setLayerVisible(0, false);
        const int hiddenHistory = d.historyIndex();
        d.beginStroke(60, 60);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QCOMPARE(d.layerImage(active).pixelColor(60, 60).alpha(), 0);
        QCOMPARE(d.historyIndex(), hiddenHistory);
        d.setLayerLocked(active, true);
        d.beginStroke(60, 60);
        d.endStroke();
        QVERIFY(!d.removeHasPending());
        d.setLayerLocked(active, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask = d.maskImage(active);
        d.beginStroke(60, 60);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QVERIFY(!d.removeHasPending());
        QCOMPARE(d.maskImage(active), mask);
    }

    void removalEdgeToEdgeStrokeIncludesTheCornerAndCancelsWithoutHistory()
    {
        QTemporaryDir dir;
        QImage        image(160, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(180, 180, 180));
        QPainter painter(&image);
        painter.fillRect(0, 0, 12, 12, Qt::red);
        painter.end();
        const QString path = dir.filePath("remove-corner.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("remove");
        d.setBrushSize(6);
        d.setRemoveAfterEachStroke(false);
        d.beginStroke(0, 40);
        d.continueStroke(20, 20);
        d.continueStroke(40, 0);
        d.endStroke();
        QVERIFY(d.removeRegion().contains(QPoint(4, 4)));
        QVERIFY(!d.removeRegion().contains(QPoint(90, 90)));
        const QRegion region  = d.removeRegion();
        const int     history = d.historyIndex();
        d.applyRemoval();
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QVERIFY(qAbs(d.layerImage(0).pixelColor(4, 4).green() - 180) <= 3);
        QCOMPARE(d.historyIndex(), history + 1);
        const QImage repaired = d.layerImage(0);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (!region.contains(QPoint(x, y)))
                    QCOMPARE(repaired.pixel(x, y), image.pixel(x, y));
        d.undo();
        d.beginStroke(0, 40);
        d.continueStroke(20, 20);
        d.continueStroke(40, 0);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        QVERIFY(!d.removeHasPending());
    }

    void removalNewMarksReplacePendingWorkAndNewDocumentDiscardsIt()
    {
        QTemporaryDir dir;
        QImage        image(800, 600, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(170, 170, 170));
        QPainter painter(&image);
        painter.fillRect(190, 190, 20, 20, Qt::red);
        painter.fillRect(490, 390, 20, 20, Qt::red);
        painter.end();
        const QString path = dir.filePath("remove-latest.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("remove");
        d.setBrushSize(80);
        const int history = d.historyIndex();
        d.beginStroke(200, 200);
        d.endStroke();
        QVERIFY(d.removeBusy());
        d.beginStroke(500, 400);
        d.endStroke();
        QVERIFY(d.removeBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 5000);
        QVERIFY(d.layerImage(0).pixelColor(200, 200).green() > 160);
        QVERIFY(d.layerImage(0).pixelColor(500, 400).green() > 160);
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        d.beginStroke(200, 200);
        d.endStroke();
        d.newDocument(32, 32);
        const QImage newImage   = d.layerImage(0);
        const int    newHistory = d.historyIndex();
        QTest::qWait(100);
        QCOMPARE(d.layerImage(0), newImage);
        QCOMPARE(d.historyIndex(), newHistory);
        QVERIFY(!d.removeBusy());
        QVERIFY(!d.removeHasPending());
    }

    void removalUhdLoopReleaseDoesNotRunReconstructionOnUiThread()
    {
        QTemporaryDir dir;
        QImage        image(3840, 2160, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(160, 160, 160));
        QPainter painter(&image);
        painter.fillRect(1200, 700, 400, 400, Qt::red);
        painter.end();
        const QString path = dir.filePath("remove-uhd.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("remove");
        d.setBrushSize(12);
        d.beginStroke(1180, 680);
        d.continueStroke(1620, 680);
        d.continueStroke(1620, 1120);
        d.continueStroke(1180, 1120);
        d.continueStroke(1180, 680);
        QElapsedTimer timer;
        timer.start();
        d.endStroke();
        QVERIFY2(timer.elapsed() < 500, "Release must schedule reconstruction, not execute it");
        QVERIFY(d.removeBusy());
        QCOMPARE(d.layerImage(0).pixelColor(1400, 900), QColor(Qt::red));
        QTRY_VERIFY_WITH_TIMEOUT(!d.removeBusy(), 10000);
        QVERIFY(qAbs(d.layerImage(0).pixelColor(1400, 900).green() - 160) <= 3);
        QCOMPARE(d.layerImage(0).pixelColor(20, 20), QColor(160, 160, 160));
    }

    void contentMoveRepairsTheHolePreservesTextureAndUndoesOnce()
    {
        QTemporaryDir dir;
        QImage        image(180, 120, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const int grey = y % 6 < 3 ? 165 : 175;
                image.setPixel(x, y, qRgb(grey, grey, grey));
            }
        QPainter painter(&image);
        painter.fillRect(48, 48, 8, 8, QColor(220, 40, 30));
        painter.end();
        const QString path = dir.filePath("content-move.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.setTool("contentAwareMove");
        QCOMPARE(d.tool(), QString("contentAwareMove"));
        d.beginStroke(40, 40);
        d.continueStroke(64, 40);
        d.continueStroke(64, 64);
        d.continueStroke(40, 64);
        d.continueStroke(40, 40);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        QVERIFY(d.hasSelection());
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(52, 52);
        d.continueStroke(132, 52);
        QCOMPARE(d.patchTargetRegion(), selection.translated(80, 0));
        QVERIFY(!d.patchPreviewImage().isNull());
        QCOMPARE(d.layerImage(0), original);
        d.endStroke();
        QVERIFY(d.contentMoveBusy());
        QCOMPARE(d.historyIndex(), history); // worker cannot mutate Document
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchDragging(), 5000);
        QCOMPARE(d.historyIndex(), history + 1);
        const QImage moved      = d.layerImage(0);
        const QColor background = moved.pixelColor(52, 52);
        QVERIFY(qAbs(background.red() - image.pixelColor(20, 52).red()) <= 3);
        QCOMPARE(background.red(), background.green());
        QVERIFY(moved.pixel(50, 49) != moved.pixel(50, 51));
        QCOMPARE(moved.pixelColor(132, 52), QColor(220, 40, 30));
        QCOMPARE(d.selectionRegion(), selection.translated(80, 0));
        const QRegion affected = selection | selection.translated(80, 0);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (!affected.contains(QPoint(x, y)))
                    QCOMPARE(moved.pixel(x, y), original.pixel(x, y));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.selectionRegion(), selection);
        d.redo();
        QCOMPARE(d.layerImage(0), moved);
    }

    void contentMoveExtensionOverlapAndTransparentBackground()
    {
        QTemporaryDir dir;
        QImage        image(160, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.fillRect(48, 48, 8, 8, QColor(220, 40, 30));
        painter.end();
        const QString path = dir.filePath("content-extend.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(40, 40);
        d.continueStroke(64, 64);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        const QImage  original  = d.layerImage(0);
        d.setTool("contentAwareMove");
        d.setContentMoveMode(1);
        d.beginStroke(52, 52);
        d.continueStroke(102, 52);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QCOMPARE(d.layerImage(0).pixelColor(52, 52), QColor(220, 40, 30));
        QCOMPARE(d.layerImage(0).pixelColor(102, 52), QColor(220, 40, 30));
        QCOMPARE(d.layerImage(0).copy(selection.boundingRect()),
                 original.copy(selection.boundingRect()));
        d.undo();
        d.setContentMoveMode(0);
        d.setContentMoveStructure(7);
        d.beginStroke(52, 52);
        d.continueStroke(56, 52); // overlapping source and destination
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QCOMPARE(d.layerImage(0).pixelColor(56, 52), QColor(220, 40, 30));
        QCOMPARE(d.layerImage(0).pixelColor(48, 52).alpha(), 0);
        QCOMPARE(d.layerImage(0).pixelColor(52, 52), QColor(220, 40, 30));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
    }

    void contentMoveSamplesVisibleLayersWithoutModifyingThem()
    {
        QTemporaryDir dir;
        QImage        image(160, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(165, 165, 165));
        QPainter painter(&image);
        painter.fillRect(48, 48, 8, 8, QColor(220, 40, 30));
        painter.end();
        const QString path = dir.filePath("content-move-layers.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage base = d.layerImage(0);
        d.addLayer();
        const QImage empty = d.layerImage(1);
        d.setTool("select");
        d.beginStroke(40, 40);
        d.continueStroke(64, 64);
        d.endStroke();
        d.setTool("contentAwareMove");
        d.setContentMoveSampleAllLayers(true);
        d.beginStroke(52, 52);
        d.continueStroke(102, 52);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QCOMPARE(d.layerImage(0), base);
        QCOMPARE(d.layerImage(1).pixelColor(52, 52), QColor(165, 165, 165));
        QCOMPARE(d.layerImage(1).pixelColor(102, 52), QColor(220, 40, 30));
        QCOMPARE(d.layerImage(1).pixelColor(10, 10).alpha(), 0);
        d.undo();
        QCOMPARE(d.layerImage(1), empty);
        d.setLayerVisible(0, false);
        const int history = d.historyIndex();
        d.beginStroke(52, 52);
        d.continueStroke(102, 52);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QCOMPARE(d.layerImage(1), empty);
        QCOMPARE(d.historyIndex(), history);
    }

    void contentMoveCancelAndNewEditsDiscardPendingResults()
    {
        QTemporaryDir dir;
        QImage        image(180, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(165, 165, 165));
        QPainter painter(&image);
        painter.fillRect(48, 48, 8, 8, Qt::red);
        painter.end();
        const QString path = dir.filePath("content-move-cancel.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(40, 40);
        d.continueStroke(64, 64);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        const QImage  original  = d.layerImage(0);
        const int     history   = d.historyIndex();
        d.setTool("contentAwareMove");
        d.beginStroke(52, 52);
        d.continueStroke(132, 52);
        d.endStroke();
        QVERIFY(d.contentMoveBusy());
        d.cancelStroke();
        QTest::qWait(80);
        QVERIFY(!d.contentMoveBusy());
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.selectionRegion(), selection);
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(52, 52);
        d.continueStroke(132, 52);
        d.endStroke();
        d.setTool("brush");
        d.setColor(Qt::blue);
        d.setBrushSize(5);
        d.setBrushHardness(1);
        d.beginStroke(52, 52);
        d.endStroke();
        const QImage painted = d.layerImage(0);
        QTest::qWait(80);
        QCOMPARE(d.layerImage(0), painted);
        QCOMPARE(d.layerImage(0).pixelColor(52, 52), QColor(Qt::blue));
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        d.deselect();
        d.setTool("select");
        d.beginStroke(40, 40);
        d.continueStroke(64, 64);
        d.endStroke();
        d.setTool("contentAwareMove");
        d.beginStroke(52, 52);
        d.continueStroke(132, 52);
        d.endStroke();
        QVERIFY(d.newDocument(20, 20, true));
        QTest::qWait(80);
        QCOMPARE(d.width(), 20);
        QCOMPARE(d.height(), 20);
        QVERIFY(!d.contentMoveBusy());
        QCOMPARE(d.layerImage(0).pixelColor(10, 10).alpha(), 0);
    }

    void contentMoveNoOpsMasksLocksAndColorAdaptation()
    {
        QTemporaryDir dir;
        QImage        image(160, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(180, 140, 120));
        QPainter painter(&image);
        painter.fillRect(0, 0, 75, 120, QColor(100, 160, 200));
        painter.fillRect(48, 48, 8, 8, QColor(80, 120, 160));
        painter.end();
        const QString path = dir.filePath("content-move-color.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(40, 40);
        d.continueStroke(64, 64);
        d.endStroke();
        d.setTool("contentAwareMove");
        d.setContentMoveMode(1);
        d.setContentMoveColor(10);
        d.setContentMoveStructure(7);
        const int history = d.historyIndex();
        d.beginStroke(52, 52);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history);
        QVERIFY(!d.contentMoveBusy());
        d.beginStroke(52, 52);
        d.continueStroke(112, 52);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        const QColor adapted = d.layerImage(0).pixelColor(112, 52);
        QVERIFY(qAbs(adapted.red() - 160) <= 2);
        QVERIFY(qAbs(adapted.green() - 100) <= 2);
        QVERIFY(qAbs(adapted.blue() - 80) <= 2);
        d.undo();
        d.setLayerLocked(0, true);
        const int locked = d.historyIndex();
        d.beginStroke(52, 52);
        d.continueStroke(112, 52);
        d.endStroke();
        QVERIFY(!d.contentMoveBusy());
        QCOMPARE(d.historyIndex(), locked);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        d.reselect(); // This test deliberately moves a selected part of the mask.
        const QImage mask = d.maskImage(0), maskPixels = d.layerImage(0);
        const int    maskHistory = d.historyIndex();
        d.beginStroke(52, 52);
        d.continueStroke(112, 52);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QVERIFY(d.maskImage(0) != mask);
        QCOMPARE(d.layerImage(0), maskPixels);
        QCOMPARE(d.historyIndex(), maskHistory + 1);
        d.undo();
        QCOMPARE(d.maskImage(0), mask);
        QCOMPARE(d.historyIndex(), maskHistory);
        d.setContentMoveMode(9);
        QCOMPARE(d.contentMoveMode(), 1);
        d.setContentMoveStructure(-9);
        QCOMPARE(d.contentMoveStructure(), 1);
        d.setContentMoveStructure(99);
        QCOMPARE(d.contentMoveStructure(), 7);
        d.setContentMoveColor(-1);
        QCOMPARE(d.contentMoveColor(), 0);
        d.setContentMoveColor(99);
        QCOMPARE(d.contentMoveColor(), 10);
    }

    void contentMoveEdgeFallbackAndUhdReleaseRemainResponsive()
    {
        QTemporaryDir dir;
        QImage        image(70, 70, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(170, 170, 170));
        QPainter painter(&image);
        painter.fillRect(10, 10, 6, 6, Qt::red);
        painter.end();
        const QString path = dir.filePath("content-move-fallback.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("select");
        d.beginStroke(0, 0);
        d.continueStroke(60, 60);
        d.endStroke();
        d.setTool("contentAwareMove");
        d.setContentMoveStructure(7);
        d.beginStroke(12, 12);
        d.continueStroke(21, 21);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 5000);
        QCOMPARE(d.layerImage(0).pixelColor(12, 12), QColor(170, 170, 170));
        QCOMPARE(d.layerImage(0).pixelColor(21, 21), QColor(Qt::red));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        QImage uhd(3840, 2160, QImage::Format_ARGB32_Premultiplied);
        uhd.fill(QColor(170, 170, 170));
        QPainter largePainter(&uhd);
        largePainter.fillRect(100, 100, 480, 480, Qt::red);
        largePainter.end();
        const QString uhdPath = dir.filePath("content-move-uhd.png");
        QVERIFY(uhd.save(uhdPath));
        QVERIFY(d.openFile(QUrl::fromLocalFile(uhdPath)));
        d.setTool("select");
        d.beginStroke(80, 80);
        d.continueStroke(600, 600);
        d.endStroke();
        d.setTool("contentAwareMove");
        const int     history     = d.historyIndex();
        const qint64  originalKey = d.layerPixelVersion(0);
        QElapsedTimer drag;
        drag.start();
        d.beginStroke(300, 300);
        d.continueStroke(1800, 300);
        QCOMPARE(d.layerPixelVersion(0), originalKey);
        d.endStroke();
        qInfo() << "UHD Content-Aware Move drag/release (ms):" << drag.elapsed();
        QVERIFY(drag.elapsed() < 150);
        QVERIFY(d.contentMoveBusy());
        QCOMPARE(d.historyIndex(), history);
        QTRY_VERIFY_WITH_TIMEOUT(!d.contentMoveBusy(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchDragging(), 10000);
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layerImage(0).pixelColor(300, 300), QColor(170, 170, 170));
        QCOMPARE(d.layerImage(0).pixelColor(1800, 300), QColor(Qt::red));
        QCOMPARE(d.layerImage(0).pixelColor(3200, 1800), QColor(170, 170, 170));
    }

    void patchRepairsSourceAndDestinationLocallyWithOneUndo()
    {
        QTemporaryDir dir;
        QImage        image(160, 130, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const int texture = y % 4 < 2 ? -3 : 3;
                image.setPixel(x, y,
                               x < 60 ? qRgb(100 + texture, 160 + texture, 200 + texture)
                                      : qRgb(180 + texture, 140 + texture, 120 + texture));
            }
        QPainter painter(&image);
        painter.fillRect(84, 44, 4, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("patch.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.setTool("patch");
        QCOMPARE(d.tool(), QString("patch"));
        d.beginStroke(78, 38);
        d.continueStroke(94, 38);
        d.continueStroke(94, 54);
        d.continueStroke(78, 54);
        d.continueStroke(78, 38);
        d.endStroke();
        QVERIFY(d.hasSelection());
        const QRegion selection = d.selectionRegion();
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(85, 45);
        d.continueStroke(35, 45);
        QVERIFY(d.patchDragging());
        QVERIFY(!d.patchPreviewImage().isNull());
        QCOMPARE(d.patchTargetRegion(), selection);
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), original);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchDragging(), 5000);
        QVERIFY(!d.patchDragging());
        QVERIFY(d.patchPreviewImage().isNull());
        QCOMPARE(d.selectionRegion(), selection);
        QCOMPARE(d.historyIndex(), history + 1);
        const QImage repaired = d.layerImage(0);
        const QColor pixel    = repaired.pixelColor(85, 45);
        QVERIFY(qAbs(pixel.red() - 177) <= 3);
        QVERIFY(qAbs(pixel.green() - 137) <= 3);
        QVERIFY(qAbs(pixel.blue() - 117) <= 3);
        QVERIFY(repaired.pixel(85, 44) != repaired.pixel(85, 46));
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (!selection.contains(QPoint(x, y)))
                    QCOMPARE(repaired.pixel(x, y), original.pixel(x, y));
        QCOMPARE(d.composite(), repaired);
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0), repaired);
        d.undo();
        d.setTool("select");
        d.beginStroke(28, 38);
        d.continueStroke(44, 54);
        d.endStroke();
        const QRegion source        = d.selectionRegion();
        const int     sourceHistory = d.historyIndex();
        d.setTool("patch");
        d.setPatchMode(1);
        d.beginStroke(35, 45);
        d.continueStroke(85, 45);
        QCOMPARE(d.patchTargetRegion(), source.translated(50, 0));
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QCOMPARE(d.selectionRegion(), source.translated(50, 0));
        QCOMPARE(d.historyIndex(), sourceHistory + 1);
        QVERIFY(d.layerImage(0).pixelColor(85, 45).red() > 170);
        QCOMPARE(d.layerImage(0).copy(source.boundingRect()), original.copy(source.boundingRect()));
        d.undo();
        QCOMPARE(d.selectionRegion(), source);
        QCOMPARE(d.layerImage(0), original);
    }

    void patchIrregularSelectionEdgesCancelMasksLocksAndNoOps()
    {
        QTemporaryDir dir;
        QImage        image(100, 100, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(180, 180, 180));
        QPainter painter(&image);
        painter.fillRect(18, 18, 4, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("patch-ellipse.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("ellipticalSelect");
        d.beginStroke(10, 10);
        d.continueStroke(30, 30);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        const QImage  original  = d.layerImage(0);
        const int     history   = d.historyIndex();
        d.setTool("patch");
        d.beginStroke(20, 20);
        d.continueStroke(70, 20);
        d.cancelStroke();
        QCOMPARE(d.selectionRegion(), selection);
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        QVERIFY(d.patchPreviewImage().isNull());
        d.beginStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(20, 20);
        d.continueStroke(1000, -1000);
        QCOMPARE(d.selection().right(), d.width() - 1);
        QCOMPARE(d.selection().top(), 0);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QVERIFY(d.layerImage(0).pixelColor(20, 20).red() > 170);
        for (int y = 0; y < 100; ++y)
            for (int x = 0; x < 100; ++x)
                if (!selection.contains(QPoint(x, y)))
                    QCOMPARE(d.layerImage(0).pixel(x, y), original.pixel(x, y));
        d.undo();
        d.setLayerLocked(0, true);
        const int lockedHistory = d.historyIndex();
        d.beginStroke(20, 20);
        d.continueStroke(70, 20);
        d.endStroke();
        QVERIFY(!d.patchDragging());
        QCOMPARE(d.historyIndex(), lockedHistory);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask        = d.maskImage(0);
        const int    maskHistory = d.historyIndex();
        d.beginStroke(20, 20);
        d.continueStroke(70, 20);
        d.endStroke();
        QCOMPARE(d.historyIndex(), maskHistory);
        QCOMPARE(d.maskImage(0), mask);
        QCOMPARE(d.layerImage(0), original);
        d.setPatchMode(99);
        QCOMPARE(d.patchMode(), 1);
        d.setPatchMode(-1);
        QCOMPARE(d.patchMode(), 0);
        d.setPatchDiffusion(99);
        QCOMPARE(d.patchDiffusion(), 7);
        d.setPatchDiffusion(-1);
        QCOMPARE(d.patchDiffusion(), 1);
    }

    void patchUhdSmallDragStaysLocalAndPreviewIsBounded()
    {
        QTemporaryDir dir;
        QImage        image(3840, 2160, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(170, 170, 170));
        QPainter painter(&image);
        painter.fillRect(98, 98, 4, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("patch-uhd.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(90, 90);
        d.continueStroke(110, 110);
        d.endStroke();
        d.setTool("patch");
        const int     history   = d.historyIndex();
        const qint64  sourceKey = d.layerPixelVersion(0);
        QElapsedTimer timer;
        timer.start();
        d.beginStroke(100, 100);
        for (int x = 130; x < 180; ++x)
            d.continueStroke(x, 100);
        QCOMPARE(d.layerPixelVersion(0), sourceKey);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        qInfo() << "UHD Patch small repair (ms):" << timer.elapsed();
        QVERIFY(timer.elapsed() < 1500);
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layerImage(0).pixelColor(100, 100), QColor(170, 170, 170));
        QCOMPARE(d.layerImage(0).pixelColor(3000, 1800), QColor(170, 170, 170));
        d.setTool("select");
        d.beginStroke(0, 0);
        d.continueStroke(2500, 2000);
        d.endStroke();
        d.setTool("patch");
        d.beginStroke(1000, 1000);
        d.continueStroke(1100, 1000);
        QVERIFY(d.patchPreviewImage().width() <= 1000);
        QVERIFY(d.patchPreviewImage().height() <= 1000);
        d.cancelStroke();
    }

    void patchAsyncCancellationRejectsLateResults_data()
    {
        QTest::addColumn<QString>("action");
        for (const auto &action : {"escape", "undo", "tool", "selection", "mode", "diffusion",
                                   "layer", "lock", "mask", "new-document"})
            QTest::newRow(action) << QString::fromLatin1(action);
    }

    void patchAsyncCancellationRejectsLateResults()
    {
        QFETCH(QString, action);
        QTemporaryDir dir;
        QImage        image(240, 180, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(180, 150, 120));
        QPainter painter(&image);
        painter.fillRect(45, 45, 10, 10, Qt::black);
        painter.end();
        const auto path = dir.filePath("patch-cancel.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(35, 35);
        d.continueStroke(65, 65);
        d.endStroke();
        const QImage  original  = d.layerImage(0);
        const QRegion selection = d.selectionRegion();
        const int     history   = d.historyIndex();
        d.setTool("patch");
        d.setPatchMode(1);
        d.beginStroke(50, 50);
        d.continueStroke(130, 50);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QVERIFY(d.patchDragging());
        QVERIFY(!d.patchPreviewImage().isNull());
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), original);
        if (action == "escape")
            d.cancelStroke();
        else if (action == "undo")
            d.undo(); // Cancel even when the undo stack was empty.
        else if (action == "tool")
            d.setTool("brush");
        else if (action == "selection")
            d.deselect();
        else if (action == "mode")
            d.setPatchMode(0);
        else if (action == "diffusion")
            d.setPatchDiffusion(7);
        else if (action == "layer")
            d.addLayer();
        else if (action == "lock")
            d.setLayerLocked(0, true);
        else if (action == "mask") {
            d.addLayerMask();
            d.setEditingMask(true);
        } else
            QVERIFY(d.newDocument(20, 20, true));
        QVERIFY(!d.patchBusy());
        QVERIFY(!d.patchDragging());
        // Drain workers, then deliver every queued completion: a stale result
        // must not add history, overwrite another edit, or resurrect its preview.
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QVERIFY(!d.patchBusy());
        QVERIFY(d.patchPreviewImage().isNull());
        if (action == "new-document") {
            QCOMPARE(d.width(), 20);
            QCOMPARE(d.layerImage(0).pixelColor(10, 10).alpha(), 0);
            QCOMPARE(d.historyIndex(), 0);
        } else {
            QCOMPARE(d.layerImage(0), original);
            const bool edited =
                action == "layer" || action == "lock" || action == "mask" || action == "selection";
            QCOMPARE(d.historyIndex(), history + int(edited));
            if (action == "escape" || action == "undo" || action == "tool" || action == "mode" ||
                action == "diffusion")
                QCOMPARE(d.selectionRegion(), selection);
        }
    }

    void patchAsyncSoftSelectionMatchesRepairReference_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("mode");
        for (int bits : {8, 16})
            for (int mode : {0, 1})
                QTest::newRow(qPrintable(QString("%1-%2").arg(bits).arg(mode))) << bits << mode;
    }

    void patchAsyncSoftSelectionMatchesRepairReference()
    {
        QFETCH(int, bits);
        QFETCH(int, mode);
        QTemporaryDir dir;
        QImage        image(240, 180, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y,
                                    QColor(70 + x / 3, 80 + y / 2, 120 + y % 8, 160 + x % 80));
        if (bits == 16) {
            image = image.convertToFormat(QImage::Format_RGBA64_Premultiplied);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    auto &pixel = reinterpret_cast<QRgba64 *>(image.scanLine(y))[x];
                    pixel = QRgba64::fromRgba64(pixel.red() + ushort(x % 17),
                                                pixel.green() + ushort(y % 19),
                                                pixel.blue() + ushort((x + y) % 23), pixel.alpha());
                }
        }
        const auto path = dir.filePath("patch-soft.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("ellipticalSelect");
        d.beginStroke(30, 30);
        d.continueStroke(70, 70);
        d.endStroke();
        d.modifySelection("feather", 4);
        QTRY_VERIFY_WITH_TIMEOUT(!d.selectionBusy(), 5000);
        const QImage  original         = d.layerImage(0);
        const QImage  originalCoverage = d.selectionMask();
        const QRegion selection        = d.selectionRegion();
        const int     history          = d.historyIndex();
        d.setTool("patch");
        d.setPatchMode(mode);
        QElapsedTimer repairTimer;
        repairTimer.start();
        d.beginStroke(50, 50);
        d.continueStroke(100, 50);
        d.endStroke();
        const double releaseMs = repairTimer.nsecsElapsed() / 1e6;
        QVERIFY(d.patchBusy());
        const QRegion target   = d.patchTargetRegion();
        const QImage  coverage = d.selectionMask();
        const QImage  repaired =
            RegionHealing::blend(original, original, target, QPoint(mode == 0 ? 50 : -50, 0),
                                 d.patchDiffusion(), 1., true);
        QImage   expected = original.copy();
        QPainter painter(&expected);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.drawImage(target.boundingRect().topLeft(), repaired);
        painter.end();
        SelectionCoverage::blend(expected, original, coverage, target.boundingRect());
        QVERIFY(expected != original);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        const double repairMs = repairTimer.nsecsElapsed() / 1e6;
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchDragging(), 5000);
        QCOMPARE(d.channelBits(), bits);
        QCOMPARE(d.layerImage(0), expected);
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.selectionRegion(), mode == 0 ? selection : selection.translated(50, 0));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.selectionMask(), originalCoverage);
        d.redo();
        QCOMPARE(d.layerImage(0), expected);
        if (qEnvironmentVariableIsSet("PHOTOCRAP_OPTIMIZATION_PROBES")) {
            const QJsonObject probe{
                {"kind", "tool-preview"},
                {"tool", "patch"},
                {"bits", bits},
                {"mode", mode},
                {"release_ms", releaseMs},
                {"repair_observed_ms", repairMs},
                {"target_pixels", target.boundingRect().width() * target.boundingRect().height()},
                {"memory", QJsonObject::fromVariantMap(d.memoryUsage())}};
            qInfo().noquote() << "PHOTOCRAP_PROBE"
                              << QJsonDocument(probe).toJson(QJsonDocument::Compact);
        }
    }

    void patchPendingRepairProtectsSaveAndCleanDocument()
    {
        QTemporaryDir dir;
        Document      d;
        QVERIFY(d.newDocument(240, 180, false));
        d.selectAll();
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.deselect();
        d.setTool("brush");
        d.setColor(Qt::blue);
        d.setBrushSize(10);
        d.setBrushHardness(1);
        d.beginStroke(100, 50);
        d.endStroke();
        const QUrl project  = QUrl::fromLocalFile(dir.filePath("patch.pcr"));
        const QUrl exported = QUrl::fromLocalFile(dir.filePath("patch.png"));
        QVERIFY(d.saveProject(project));
        d.setTool("select");
        d.beginStroke(30, 30);
        d.continueStroke(70, 70);
        d.endStroke();
        QVERIFY(!d.modified());
        d.setTool("patch");
        d.beginStroke(50, 50);
        d.continueStroke(100, 50);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QVERIFY(d.modified());
        const QUrl pending = QUrl::fromLocalFile(dir.filePath("pending.pcr"));
        QVERIFY(!d.saveProject(pending));
        QVERIFY(!d.exportImage(exported));
        QVERIFY(!QFile::exists(pending.toLocalFile()));
        QVERIFY(!QFile::exists(exported.toLocalFile()));
        d.cancelStroke();
        QVERIFY(!d.modified());
        d.beginStroke(50, 50);
        d.continueStroke(100, 50);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QVERIFY(d.modified());
        const QImage repaired = d.layerImage(0);
        QVERIFY(d.saveProject(project));
        QVERIFY(!d.modified());
        Document reopened;
        QVERIFY(reopened.openFile(project));
        QCOMPARE(reopened.layerImage(0), repaired);
    }

    void patchLatestGestureWinsAndUniformRepairIsNoOp()
    {
        Document d;
        QVERIFY(d.newDocument(240, 180, false));
        d.setTool("select");
        d.beginStroke(30, 30);
        d.continueStroke(70, 70);
        d.endStroke();
        d.setTool("patch");
        const int uniformHistory = d.historyIndex();
        d.beginStroke(50, 50);
        d.continueStroke(100, 50);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QCOMPARE(d.historyIndex(), uniformHistory);
        QVERIFY(d.patchPreviewImage().isNull());
        d.deselect();
        d.setTool("brush");
        d.setBrushSize(10);
        d.setBrushHardness(1);
        d.setColor(Qt::red);
        d.beginStroke(100, 50);
        d.endStroke();
        d.setColor(Qt::blue);
        d.beginStroke(150, 50);
        d.endStroke();
        d.setTool("select");
        d.beginStroke(30, 30);
        d.continueStroke(70, 70);
        d.endStroke();
        d.setTool("patch");
        const int    history = d.historyIndex();
        const QImage before  = d.layerImage(0);
        d.beginStroke(50, 50);
        d.continueStroke(100, 50);
        d.endStroke();
        QVERIFY(d.patchBusy());
        d.beginStroke(50, 50);
        d.continueStroke(150, 50);
        d.endStroke();
        QVERIFY(d.patchBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchBusy(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!d.patchDragging(), 5000);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(d.historyIndex(), history + 1);
        const QColor pixel = d.layerImage(0).pixelColor(50, 50);
        QVERIFY(pixel.blue() > pixel.red());
        QCOMPARE(d.layerImage(0).pixel(100, 50), before.pixel(100, 50));
        d.undo();
        QCOMPARE(d.layerImage(0), before);
    }

    void healingSourcesAndWritesAllocateOnlyLocalTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setColor(Qt::black);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto before = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
        d.setHealingSource(80, 80);
        d.setHealingMode(1);
        d.setSpotHealingMode(1);
        QSignalSpy errors(&d, &Document::errorOccurred);
        for (const auto &tool : {"healing", "spotHealing"}) {
            d.setTool(tool);
            const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
            d.beginStroke(100, 100);
            d.continueStroke(110, 110);
            QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 4);
            QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
            d.endStroke();
            const auto after = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
            QVERIFY(after != before);
            d.undo();
            QCOMPARE(d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30}), before);
        }
        QCOMPARE(errors.size(), 0);
    }
    void healingTileBordersKeepDiffusionAndDonors()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(523, 531, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor(130 + y % 13, 140 + y % 17, 150 + x % 7));
        {
            QPainter p(&image);
            p.fillRect(251, 249, 7, 7, Qt::black);
        }
        const auto url = QUrl::fromLocalFile(directory.filePath("healing-regional.png"));
        QVERIFY(image.save(url.toLocalFile()));
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (const auto &tool : {"healing", "spotHealing"})
            for (int mode = 0; mode < 8; ++mode) {
                Document d;
                QVERIFY(d.openFile(url));
                const auto before = d.layerImage(0);
                d.setTool("ellipticalSelect");
                d.beginStroke(240, 239);
                d.continueStroke(290, 285);
                d.endStroke();
                d.modifySelection("feather", 2);
                d.setTool(tool);
                d.setHealingMode(mode);
                d.setSpotHealingMode(mode);
                d.setHealingDiffusion(4);
                d.setHealingSource(90, 90);
                d.setBrushSize(27);
                d.setBrushHardness(.51);
                d.setBrushFlow(.57);
                d.setBrushOpacity(.63);
                d.setBrushSmoothing(0);
                const auto history = d.historyIndex();
                d.beginStroke(253.25, 251.75);
                d.continueStroke(271.5, 266.25);
                d.endStroke();
                const auto after = d.layerImage(0);
                pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                              after.sizeInBytes()));
                for (const QRect &outside : QRegion(after.rect()) - QRegion(230, 230, 65, 65))
                    QCOMPARE(after.copy(outside), before.copy(outside));
                if (after != before) {
                    QCOMPARE(d.historyIndex(), history + 1);
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(0), after);
                } else
                    QCOMPARE(d.historyIndex(), history);
                d.beginStroke(260, 260);
                d.cancelStroke();
                QCOMPARE(d.layerImage(0), after);
            }
        qInfo() << "Healing pixels, sixteen combinations" << pixels.result().toHex();
    }
    void compositedHealingStrokeDigest_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::newRow("healing") << QStringLiteral("healing");
        QTest::newRow("spot") << QStringLiteral("spotHealing");
    }
    void compositedHealingStrokeDigest()
    {
        QFETCH(QString, tool);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage source(517, 523, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x) {
                const int texture = (x * 13 + y * 17) % 19;
                source.setPixelColor(x, y,
                                     QColor(90 + (x / 7) % 30 + texture,
                                            120 + (y / 11) % 30 + texture, 140 + texture));
            }
        const auto file = QUrl::fromLocalFile(directory.filePath("healing.png"));
        QVERIFY(source.save(file.toLocalFile()));
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int sampleMode : {0, 1, 2})
            for (bool ignore : {false, true})
                for (int mode : {0, 1})
                    for (const QPoint anchor : {QPoint(3, 3), QPoint(260, 260), QPoint(510, 517)}) {
                        if (tool == "spotHealing" && (ignore || sampleMode == 2))
                            continue;
                        Document d;
                        QVERIFY(d.openFile(file));
                        d.duplicateLayer();
                        d.setBrushSize(5);
                        d.setBrushHardness(1);
                        d.setColor(Qt::black);
                        d.beginStroke(anchor.x(), anchor.y());
                        d.endStroke();
                        d.addLayer();
                        d.setBrushSize(45);
                        d.setColor(QColor(41, 191, 83, 151));
                        d.beginStroke(254, 255);
                        d.endStroke();
                        d.addAdjustmentLayer("invert");
                        d.setActiveLayer(1);
                        d.setTool(tool);
                        d.setBrushSize(17);
                        d.setBrushHardness(.6);
                        d.setBrushSmoothing(0);
                        d.setHealingSampleMode(sampleMode);
                        d.setHealingIgnoreAdjustments(ignore);
                        d.setHealingMode(mode);
                        d.setHealingDiffusion(3);
                        d.setHealingSource(254, 255);
                        d.setSpotHealingSampleAllLayers(sampleMode != 0);
                        d.setSpotHealingMode(mode);
                        const QImage before  = d.layerImage(1);
                        const int    history = d.historyIndex();
                        d.beginStroke(anchor.x() + .25, anchor.y() + .75);
                        d.continueStroke(anchor.x() + 5.25, anchor.y() + 3.75);
                        d.endStroke();
                        const QImage result = d.layerImage(1);
                        for (int y = 0; y < result.height(); ++y)
                            hash.addData(QByteArrayView(
                                reinterpret_cast<const char *>(result.constScanLine(y)),
                                result.width() * result.depth() / 8));
                        if (d.historyIndex() != history) {
                            d.undo();
                            QCOMPARE(d.layerImage(1), before);
                            d.redo();
                            QCOMPARE(d.layerImage(1), result);
                        }
                        d.beginStroke(301, 280);
                        d.cancelStroke();
                        QCOMPARE(d.layerImage(1), result);
                    }
        QCOMPARE(
            hash.result().toHex(),
            tool == "healing"
                ? QByteArray("8e6a6d00405dbb88b78e48f55a9fa35b7d529f65372aa6a904618a1f622649db")
                : QByteArray("6801707827136d7d089a459db3c844ad00f41da8171196b0b07687a2b8897687"));
    }
    void largeCompositeHealingProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_COMPOSITE_HEALING_PROBE"))
            QSKIP("Set PHOTOCRAP_COMPOSITE_HEALING_PROBE=1 to measure 24 MP healing sources.");
        for (const QString &tool : {QStringLiteral("healing"), QStringLiteral("spotHealing")}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, 8));
            d.setColor(QColor(140, 150, 160));
            d.fillWithColor(true);
            d.setBrushSize(4);
            d.setColor(Qt::black);
            d.beginStroke(100, 100);
            d.endStroke();
            d.addLayer();
            d.setTool(tool);
            d.setBrushSize(12);
            d.setBrushSmoothing(0);
            d.setHealingSource(80, 80);
            d.setHealingSampleMode(2);
            d.setSpotHealingSampleAllLayers(true);
            const int     history = d.historyIndex();
            QElapsedTimer timer;
            timer.start();
            d.beginStroke(100, 100);
            d.continueStroke(105, 100);
            d.endStroke();
            const auto elapsed = timer.nsecsElapsed();
            QCOMPARE(d.historyIndex(), history + 1);
            qInfo() << "24 MP / 8-bit healing tool and ns:" << tool << elapsed;
        }
    }

    void spotHealingAutomaticallyRepairsLocallyAndUndoes()
    {
        QTemporaryDir dir;
        QImage        image(160, 160, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y) {
            const int grey = y % 8 < 4 ? 170 : 180;
            for (int x = 0; x < image.width(); ++x)
                image.setPixel(x, y, qRgb(grey, grey, grey));
        }
        QPainter painter(&image);
        painter.fillRect(78, 78, 4, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("spot-texture.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("spotHealing");
        QCOMPARE(d.tool(), QString("spotHealing"));
        d.setBrushSize(24);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        QCOMPARE(d.composite(), original);
        d.beginStroke(80, 80); // no source click
        d.endStroke();
        QVERIFY(!d.healingSourceValid());
        QCOMPARE(d.historyIndex(), history + 1);
        const QImage repaired = d.layerImage(0);
        QVERIFY(qAbs(repaired.pixelColor(80, 80).red() - 170) <= 2);
        QCOMPARE(d.composite().pixel(80, 80), repaired.pixel(80, 80));
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 160; ++x)
                if (!QRect(66, 66, 28, 28).contains(x, y))
                    QCOMPARE(repaired.pixel(x, y), original.pixel(x, y));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0), repaired);
        d.undo();
        d.beginStroke(80, 80);
        d.continueStroke(90, 80);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
    }

    void spotHealingRetouchesOnEmptyLayerAndHonoursVisibleLayers()
    {
        Document d;
        d.newDocument(160, 160, false);
        d.setColor(QColor(150, 170, 190));
        d.fillWithColor(true);
        d.setTool("brush");
        d.setBrushSize(4);
        d.setBrushHardness(1);
        d.setColor(Qt::black);
        d.beginStroke(80, 80);
        d.endStroke();
        const QImage background = d.layerImage(0);
        d.addLayer();
        const int    history = d.historyIndex();
        const QImage empty   = d.layerImage(1);
        d.setTool("spotHealing");
        d.setBrushSize(24);
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.layerImage(1), empty);
        QCOMPARE(d.historyIndex(), history);
        d.setSpotHealingSampleAllLayers(true);
        d.beginStroke(80, 80);
        d.endStroke();
        QVERIFY(qAbs(d.layerImage(1).pixelColor(80, 80).red() - 150) <= 2);
        QCOMPARE(d.layerImage(0), background);
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.layerImage(1), empty);
        d.setActiveLayer(0);
        d.setLayerVisible(0, false);
        d.setActiveLayer(1);
        const int hiddenHistory = d.historyIndex();
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.layerImage(1), empty);
        QCOMPARE(d.historyIndex(), hiddenHistory);
    }

    void spotHealingSelectionEdgesMasksLocksAndNoOps()
    {
        QTemporaryDir dir;
        QImage        image(160, 160, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(160, 160, 160));
        QPainter painter(&image);
        painter.fillRect(78, 78, 4, 4, Qt::black);
        painter.fillRect(0, 38, 3, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("spot-selection.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("select");
        d.beginStroke(78, 78);
        d.continueStroke(79, 81);
        d.endStroke();
        d.setTool("spotHealing");
        d.setBrushSize(24);
        d.setBrushHardness(1);
        d.beginStroke(80, 80);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(79, 80).red() > 100);
        QCOMPARE(d.layerImage(0).pixelColor(81, 80), QColor(Qt::black));
        d.undo();
        d.deselect();
        d.beginStroke(1, 40);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(1, 40).red() > 100);
        d.undo();
        const int history = d.historyIndex();
        d.beginStroke(120, 120);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history);
        d.setBrushOpacity(0);
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history);
        d.setBrushOpacity(1);
        d.setLayerLocked(0, true);
        const int lockedHistory = d.historyIndex();
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.historyIndex(), lockedHistory);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask        = d.maskImage(0);
        const int    maskHistory = d.historyIndex();
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.maskImage(0), mask);
        QCOMPARE(d.historyIndex(), maskHistory);
        d.setSpotHealingMode(99);
        QCOMPARE(d.spotHealingMode(), 7);
        d.setSpotHealingMode(-1);
        QCOMPARE(d.spotHealingMode(), 0);
    }

    void spotHealingUhdGestureStaysLocalWithOneUndo()
    {
        Document d;
        QVERIFY(d.newDocument(3840, 2160, false));
        d.setColor(QColor(160, 160, 160));
        d.fillWithColor(true);
        d.setTool("brush");
        d.setBrushSize(4);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setColor(Qt::black);
        d.beginStroke(1920, 1080);
        d.continueStroke(1950, 1080);
        d.endStroke();
        const QImage original = d.layerImage(0);
        d.composite(); // the display is current before the gesture
        d.setTool("spotHealing");
        d.setBrushSize(24);
        const int     history = d.historyIndex();
        QElapsedTimer timer;
        timer.start();
        d.beginStroke(1920, 1080);
        d.continueStroke(1950, 1080);
        d.endStroke();
        const qint64 elapsed = timer.elapsed();
        qInfo("UHD Spot Healing gesture: %lld ms", static_cast<long long>(elapsed));
        QVERIFY2(elapsed < 1500, "A small repair must not scan the full UHD image per dab");
        QCOMPARE(d.historyIndex(), history + 1);
        QVERIFY(d.layerImage(0).pixelColor(1935, 1080).red() > 100);
        QCOMPARE(d.layerImage(0).pixel(100, 100), original.pixel(100, 100));
        QCOMPARE(d.layerImage(0).pixel(3000, 1500), original.pixel(3000, 1500));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
    }

    void healingTransfersTextureAdaptsColourLocallyAndUndoes()
    {
        QTemporaryDir dir;
        QImage        image(128, 64, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(40, 80, 110));
        QPainter painter(&image);
        painter.fillRect(64, 0, 64, 64, QColor(130, 150, 180));
        painter.fillRect(18, 30, 4, 4, QColor(65, 100, 130));
        painter.fillRect(78, 30, 4, 4, Qt::black);
        painter.end();
        const QString path = dir.filePath("healing-texture.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("healing");
        d.setBrushSize(24);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.beginStroke(80, 32); // a source is required
        d.endStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.beginStroke(20, 32, true);
        d.continueStroke(25, 32);
        d.endStroke();
        QVERIFY(d.healingSourceValid());
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.composite(), original);
        d.beginStroke(80, 32);
        d.endStroke();
        const QColor healed = d.layerImage(0).pixelColor(80, 32);
        QVERIFY(qAbs(healed.red() - 155) <= 2);
        QVERIFY(qAbs(healed.green() - 170) <= 2);
        QVERIFY(qAbs(healed.blue() - 200) <= 2);
        QCOMPARE(d.composite().pixelColor(80, 32), healed);
        QCOMPARE(d.historyIndex(), history + 1);
        const QImage result = d.layerImage(0);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 128; ++x)
                if (!QRect(66, 18, 28, 28).contains(x, y))
                    QCOMPARE(result.pixel(x, y), original.pixel(x, y));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0), result);
        d.undo();
        d.beginStroke(80, 32);
        d.continueStroke(90, 32);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.setHealingMode(1);
        d.beginStroke(80, 32);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(80, 32), QColor(65, 100, 130));
    }
    void healingAlignmentAndCloneSourceAreIndependent()
    {
        QTemporaryDir dir;
        QImage        image(128, 40, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 128; ++x)
                image.setPixelColor(x, y, QColor(x, x, x));
        const QString path = dir.filePath("healing-offset.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setCloneSource(8, 20);
        d.setTool("healing");
        d.setHealingMode(1);
        d.setBrushSize(6);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setHealingSource(14, 20);
        d.beginStroke(60, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(60, 20), QColor(14, 14, 14));
        d.beginStroke(80, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(80, 20), QColor(14, 14, 14));
        QCOMPARE(d.cloneSource(), QPointF(8, 20));
        d.setHealingAligned(true);
        d.setHealingSource(14, 20);
        d.beginStroke(60, 20);
        d.endStroke();
        d.beginStroke(80, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(80, 20), QColor(34, 34, 34));
        QCOMPARE(d.healingOffset(), QPointF(-46, 0));
        d.setHealingSource(20, 20);
        d.beginStroke(100, 20);
        d.cancelStroke();
        d.beginStroke(110, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(110, 20), QColor(20, 20, 20));
        QVERIFY(d.newDocument(64, 40, false));
        QVERIFY(!d.healingSourceValid());
    }
    void healingSamplingLayersAndIgnoringAdjustments()
    {
        Document d;
        QVERIFY(d.newDocument(80, 40, true));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.addLayer();
        const int active = d.activeLayer();
        d.setTool("healing");
        d.setHealingMode(1);
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setHealingSource(12, 20);
        const int history = d.historyIndex();
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history); // current layer has no source pixels
        d.setHealingSampleMode(1);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::red));
        d.undo();
        d.addLayer();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setActiveLayer(active);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::red));
        d.undo();
        d.setHealingSampleMode(2);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::blue));
        d.undo();
        d.setActiveLayer(2);
        d.addAdjustmentLayer("invert");
        d.setActiveLayer(active);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::yellow));
        d.undo();
        d.setHealingIgnoreAdjustments(true);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::blue));
        d.undo();
        d.setLayerVisible(2, false);
        d.beginStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(50, 20), QColor(Qt::red));
    }
    void healingClipsSelectionsRejectsMasksAndDoesNotRecordNoOps()
    {
        Document d;
        QVERIFY(d.newDocument(80, 48, false));
        d.setTool("healing");
        d.setHealingSource(15, 24);
        const int history = d.historyIndex();
        d.beginStroke(55, 24);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history); // identical texture and tone
        d.setHealingMode(1);
        d.setTool("brush");
        d.setColor(Qt::black);
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.beginStroke(55, 24);
        d.endStroke();
        const QImage original = d.layerImage(0);
        d.setTool("ellipticalSelect");
        d.beginStroke(51, 20);
        d.continueStroke(59, 28);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        d.setTool("healing");
        d.setBrushSize(30);
        d.beginStroke(55, 24);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(55, 24), QColor(Qt::white));
        const QImage result = d.layerImage(0);
        for (int y = 0; y < 48; ++y)
            for (int x = 0; x < 80; ++x)
                if (!selection.contains(QPoint(x, y)))
                    QCOMPARE(result.pixel(x, y), original.pixel(x, y));
        d.undo();
        d.deselect();
        d.setBrushOpacity(0);
        const int noOpHistory = d.historyIndex();
        d.beginStroke(55, 24);
        d.endStroke();
        QCOMPARE(d.historyIndex(), noOpHistory);
        d.setBrushOpacity(1);
        d.setLayerLocked(0, true);
        const int lockedHistory = d.historyIndex();
        d.beginStroke(55, 24);
        d.endStroke();
        QCOMPARE(d.historyIndex(), lockedHistory);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask        = d.maskImage(0);
        const int    maskHistory = d.historyIndex();
        d.beginStroke(55, 24);
        d.endStroke();
        QCOMPARE(d.historyIndex(), maskHistory);
        QCOMPARE(d.maskImage(0), mask);
        d.setHealingDiffusion(20);
        QCOMPARE(d.healingDiffusion(), 7);
        d.setHealingDiffusion(-1);
        QCOMPARE(d.healingDiffusion(), 1);
    }
    void redEyeOnlyAllocatesCorrectedTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setColor(Qt::red);
        d.setBrushSize(12);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto before     = d.gpuLayerStack().layers.first().image.region({80, 80, 40, 40});
        const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
        d.setTool("redEye");
        d.beginStroke(100, 100);
        d.endStroke();
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 4);
        const auto after = d.gpuLayerStack().layers.first().image.region({80, 80, 40, 40});
        QVERIFY(after != before);
        d.undo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({80, 80, 40, 40}), before);
        d.redo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({80, 80, 40, 40}), after);
    }
    void redEyeTileBordersKeepNativeCorrections()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(523, 531, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(210, 165, 140, 180));
        {
            QPainter p(&image);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(230, 40, 35, 190));
            p.drawEllipse(QRect(244, 244, 24, 24));
            p.drawEllipse(QRect(292, 244, 18, 18));
            p.setBrush(Qt::white);
            p.drawEllipse(QRect(253, 251, 4, 4));
        }
        const auto url = QUrl::fromLocalFile(directory.filePath("pupils.png"));
        QVERIFY(image.save(url.toLocalFile()));
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (bool box : {false, true})
            for (qreal size : {.1, .5, 1.})
                for (qreal darken : {0., .5, 1.}) {
                    Document d;
                    QVERIFY(d.openFile(url));
                    const auto before = d.layerImage(0);
                    d.setTool("ellipticalSelect");
                    d.beginStroke(235, 233);
                    d.continueStroke(281, 283);
                    d.endStroke();
                    d.modifySelection("feather", 2);
                    d.setTool("redEye");
                    d.setRedEyePupilSize(size);
                    d.setRedEyeDarken(darken);
                    const auto history = d.historyIndex();
                    d.beginStroke(box ? 236.25 : 254.25, box ? 236.75 : 253.75);
                    if (box)
                        d.continueStroke(278.5, 279.25);
                    d.endStroke();
                    const auto after = d.layerImage(0);
                    pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                                  after.sizeInBytes()));
                    for (const QRect &outside : QRegion(after.rect()) - QRegion(243, 243, 26, 26))
                        QCOMPARE(after.copy(outside), before.copy(outside));
                    if (after != before) {
                        QCOMPARE(d.historyIndex(), history + 1);
                        d.undo();
                        QCOMPARE(d.layerImage(0), before);
                        d.redo();
                        QCOMPARE(d.layerImage(0), after);
                    } else
                        QCOMPARE(d.historyIndex(), history);
                }
        qInfo() << "Red eye pixels, eighteen combinations" << pixels.result().toHex();
    }
    void redEyeClickCorrectsOnePupilPreservesHighlightsAndUndo()
    {
        QTemporaryDir dir;
        QImage        image(160, 100, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(210, 165, 140));
        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(230, 40, 35));
        painter.drawEllipse(QRect(32, 32, 20, 20));
        painter.drawEllipse(QRect(58, 36, 4, 4)); // separate red object in the search area
        painter.drawEllipse(QRect(100, 32, 20, 20));
        painter.setBrush(Qt::white);
        painter.drawEllipse(QRect(40, 38, 4, 4));
        painter.end();
        const QString path = dir.filePath("red-eyes.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("redEye");
        QCOMPARE(d.tool(), QString("redEye"));
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        QCOMPARE(d.composite(), original); // prime the full-resolution cache before the local edit
        d.beginStroke(42, 40);             // clicking a catchlight finds the surrounding red pupil
        QCOMPARE(d.layerImage(0), original); // modification happens at release
        d.endStroke();
        QCOMPARE(d.historyIndex(), history + 1);
        const QColor corrected = d.layerImage(0).pixelColor(38, 42);
        QCOMPARE(corrected.red(), corrected.green());
        QCOMPARE(corrected.green(), corrected.blue());
        QVERIFY(corrected.red() < 40);
        QCOMPARE(d.layerImage(0).pixelColor(42, 40), QColor(Qt::white));
        QCOMPARE(d.layerImage(0).pixelColor(60, 38), original.pixelColor(60, 38));
        QCOMPARE(d.layerImage(0).pixelColor(110, 42), original.pixelColor(110, 42));
        const QImage result = d.layerImage(0);
        for (int y = 0; y < original.height(); ++y)
            for (int x = 0; x < original.width(); ++x)
                if (!QRect(32, 32, 20, 20).contains(x, y))
                    QCOMPARE(result.pixel(x, y), original.pixel(x, y));
        QCOMPARE(d.composite().pixelColor(38, 42), corrected);
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0), result);
    }
    void redEyeBoxControlsSizeAndDarkeningAndCancelsWithoutEditing()
    {
        QTemporaryDir dir;
        QImage        image(100, 100, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(220, 80, 60));
        painter.drawEllipse(QRect(30, 30, 40, 40));
        painter.end();
        const QString path = dir.filePath("pupil.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("redEye");
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.beginStroke(25, 25);
        d.continueStroke(75, 75);
        QCOMPARE(d.redEyeRegion(), QRectF(25, 25, 50, 50));
        d.cancelStroke();
        QVERIFY(d.redEyeRegion().isEmpty());
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.setRedEyePupilSize(.1);
        d.setRedEyeDarken(0);
        d.beginStroke(25, 25);
        d.continueStroke(75, 75);
        d.endStroke();
        QVERIFY(d.redEyeRegion().isEmpty());
        QCOMPARE(d.layerImage(0).pixelColor(50, 50), QColor(70, 70, 70));
        QCOMPARE(d.layerImage(0).pixelColor(37, 50), original.pixelColor(37, 50));
        d.undo();
        d.setRedEyePupilSize(1);
        d.setRedEyeDarken(1);
        d.beginStroke(75, 75); // either drag direction works
        d.continueStroke(25, 25);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(50, 50), QColor(7, 7, 7));
        QVERIFY(d.layerImage(0).pixelColor(37, 50).red() < 20);
        QCOMPARE(d.historyIndex(), history + 1);
    }
    void redEyeHonoursSelectionAlphaAndRejectsMasksAndLockedLayers()
    {
        QTemporaryDir dir;
        QImage        image(64, 64, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(230, 60, 40, 128));
        painter.drawEllipse(QRect(16, 16, 32, 32));
        painter.end();
        const QString path = dir.filePath("alpha-eye.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("ellipticalSelect");
        d.beginStroke(24, 24);
        d.continueStroke(40, 40);
        d.endStroke();
        const QRegion selection = d.selectionRegion();
        d.setTool("redEye");
        d.beginStroke(32, 32);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(32, 32).red() < 60);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                QCOMPARE(qAlpha(d.layerImage(0).pixel(x, y)), qAlpha(original.pixel(x, y)));
                if (!selection.contains(QPoint(x, y)))
                    QCOMPARE(d.layerImage(0).pixel(x, y), original.pixel(x, y));
            }
        d.undo();
        d.deselect();
        d.setLayerLocked(0, true);
        const int lockedHistory = d.historyIndex();
        d.beginStroke(32, 32);
        d.endStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), lockedHistory);
        d.setLayerLocked(0, false);
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage mask        = d.maskImage(0);
        const int    maskHistory = d.historyIndex();
        d.beginStroke(32, 32);
        d.endStroke();
        QCOMPARE(d.maskImage(0), mask);
        QCOMPARE(d.historyIndex(), maskHistory);
        QCOMPARE(d.layerImage(0), original);
    }
    void redEyeNoOpClicksKeepHistoryAndValidateSettings()
    {
        Document d;
        QVERIFY(d.newDocument(64, 64, false));
        d.setTool("redEye");
        const int    history  = d.historyIndex();
        const QImage original = d.layerImage(0);
        for (const QPointF point : {QPointF(32, 32), QPointF(-20, -20), QPointF(500, 500)}) {
            d.beginStroke(point.x(), point.y());
            d.endStroke();
        }
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), original);
        d.setRedEyePupilSize(-1);
        QCOMPARE(d.redEyePupilSize(), .01);
        d.setRedEyePupilSize(5);
        QCOMPARE(d.redEyePupilSize(), 1.);
        d.setRedEyeDarken(-2);
        QCOMPARE(d.redEyeDarken(), 0.);
        d.setRedEyeDarken(2);
        QCOMPARE(d.redEyeDarken(), 1.);
        d.setRedEyeDarken(qQNaN());
        d.setRedEyePupilSize(qInf());
        QCOMPARE(d.redEyeDarken(), 1.);
        QCOMPARE(d.redEyePupilSize(), 1.);
    }
    void mixerSolidPickingDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(517, 523, true, bits));
            d.setColor(QColor::fromRgba64(12345, 54321, 23456, 43210));
            d.fillWithColor(true);
            d.addLayer();
            d.setBrushSize(81);
            d.setColor(QColor::fromRgba64(45678, 23456, 56789, 34567));
            d.beginStroke(255, 255);
            d.endStroke();
            d.setActiveLayer(0);
            d.setMixerSolidOnly(true);
            for (bool all : {false, true}) {
                d.setMixerSampleAllLayers(all);
                for (QPoint point :
                     {QPoint(0, 0), QPoint(254, 255), QPoint(256, 256), QPoint(516, 522)}) {
                    const QImage &cache = d.composite();
                    const auto    key   = cache.cacheKey();
                    d.setLayerVisible(1, false);
                    d.setLayerVisible(1, true);
                    const int history = d.historyIndex();
                    d.sampleMixerBrush(point.x(), point.y());
                    const auto  color = d.mixerLoadColor().rgba64();
                    QByteArray  data;
                    QDataStream stream(&data, QIODevice::WriteOnly);
                    stream << color.red() << color.green() << color.blue() << color.alpha();
                    hash.addData(data);
                    QCOMPARE(d.historyIndex(), history);
                    QCOMPARE(cache.cacheKey(), key);
                }
            }
        }
        QCOMPARE(hash.result().toHex(),
                 QByteArray("aac30ae02e3b14043f16fb31f3aa180f76f08a46e25b55eb393cc260cf3d8b5a"));
    }

    void mixerPickingAndPaintingAllocateOnlyLocalTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.setTool("mixerBrush");
        d.setMixerWet(0);
        d.setMixerMix(0);
        for (bool mask : {false, true}) {
            if (mask)
                d.addLayerMask();
            const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
            d.setMixerSolidOnly(false);
            d.sampleMixerBrush(100, 100);
            QCOMPARE(d.memoryUsage()["tileHeapBytes"].toLongLong(), heapBefore);
            d.setMixerSolidOnly(true);
            d.sampleMixerBrush(100, 100);
            QCOMPARE(d.memoryUsage()["tileHeapBytes"].toLongLong(), heapBefore);
            d.setColor(Qt::black);
            d.beginStroke(100, 100);
            d.continueStroke(110, 110);
            QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 4);
            QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
            d.cancelStroke();
        }
    }
    void mixerTileBordersKeepReservoirAndPickup()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(523, 531, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y,
                                    QColor((x * 17 + y * 3) % 256, (y * 13) % 256,
                                           (x * 5 + y * 11) % 256, 100 + (x + y) % 156));
        const auto url = QUrl::fromLocalFile(directory.filePath("mixer.png"));
        QVERIFY(image.save(url.toLocalFile()));
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int preset = 1; preset <= 4; ++preset) {
            Document d;
            QVERIFY(d.openFile(url));
            const auto before = d.layerImage(0);
            d.setTool("ellipticalSelect");
            d.beginStroke(242, 241);
            d.continueStroke(289, 284);
            d.endStroke();
            d.modifySelection("feather", 2);
            d.setTool("mixerBrush");
            d.setBrushSize(27);
            d.setBrushHardness(.51);
            d.setBrushSmoothing(0);
            d.setColor(QColor(210, 40, 90));
            d.applyMixerPreset(preset);
            d.setMixerAutoClean(false);
            d.setMixerAutoLoad(false);
            d.beginStroke(253.25, 251.75);
            d.continueStroke(271.5, 266.25);
            d.endStroke();
            const auto after = d.layerImage(0);
            QVERIFY(after != before);
            pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                          after.sizeInBytes()));
            for (const QRect &outside : QRegion(after.rect()) - QRegion(235, 233, 55, 55))
                QCOMPARE(after.copy(outside), before.copy(outside));
            d.undo();
            QCOMPARE(d.layerImage(0), before);
            d.redo();
            QCOMPARE(d.layerImage(0), after);
            const bool loaded = d.mixerLoaded();
            d.beginStroke(260, 260);
            d.cancelStroke();
            QCOMPARE(d.layerImage(0), after);
            QCOMPARE(d.mixerLoaded(), loaded);
        }
        qInfo() << "Mixer pixels, four presets" << pixels.result().toHex();
    }
    void mixerDryPaintFlowAndReservoirDepletion()
    {
        Document d;
        QVERIFY(d.newDocument(256, 40, true));
        d.setTool("mixerBrush");
        QCOMPARE(d.tool(), QString("mixerBrush"));
        d.setColor(Qt::red);
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setMixerWet(0);
        d.setMixerMix(1);
        d.setMixerAutoLoad(false);
        d.setMixerAutoClean(false);
        d.setMixerLoad(.01);
        const int    history  = d.historyIndex();
        const QImage original = d.layerImage(0);
        d.beginStroke(12, 20);
        d.continueStroke(180, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(12, 20), QColor(Qt::red));
        QCOMPARE(d.layerImage(0).pixelColor(140, 20).alpha(), 0);
        QVERIFY(!d.mixerLoaded());
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.setMixerLoad(1);
        d.beginStroke(12, 20);
        d.continueStroke(180, 20);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(140, 20).alpha() > 200);
        QCOMPARE(d.layerImage(0).pixelColor(140, 8).alpha(), 0);
        QCOMPARE(d.layerImage(0).pixelColor(210, 20).alpha(), 0);
        d.undo();
        d.setMixerFlow(.5);
        d.loadMixerBrush();
        d.beginStroke(40, 20);
        d.endStroke();
        const QColor partial = d.layerImage(0).pixelColor(40, 20);
        QVERIFY(partial.alpha() >= 126 && partial.alpha() <= 128);
        QCOMPARE(partial.red(), 255);
        d.undo();
        d.setMixerFlow(0);
        d.beginStroke(40, 20);
        d.continueStroke(100, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        d.setMixerFlow(1);
        d.loadMixerBrush();
        d.beginStroke(40, 20);
        d.continueStroke(80, 20);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        QVERIFY(d.mixerLoaded());
    }
    void mixerWetPickupAndMixRatio()
    {
        Document d;
        QVERIFY(d.newDocument(96, 40, true));
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setTool("mixerBrush");
        d.setColor(Qt::red);
        d.setBrushSize(10);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setMixerWet(1);
        d.setMixerLoad(1);
        d.setMixerMix(0);
        d.beginStroke(48, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(48, 20), QColor(Qt::red));
        d.undo();
        d.setMixerMix(.5);
        d.beginStroke(48, 20);
        d.endStroke();
        const QColor mixed = d.layerImage(0).pixelColor(48, 20);
        QVERIFY(mixed.red() >= 126 && mixed.red() <= 129);
        QVERIFY(mixed.blue() >= 126 && mixed.blue() <= 129);
        QCOMPARE(mixed.green(), 0);
        d.undo();
        const int history = d.historyIndex();
        d.setMixerMix(1);
        d.beginStroke(48, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(48, 20), QColor(Qt::blue));
        QCOMPARE(d.historyIndex(), history);
        d.setTool("select");
        d.beginStroke(0, 0);
        d.continueStroke(31, 39);
        d.endStroke();
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.deselect();
        const QImage original = d.layerImage(0);
        d.setTool("mixerBrush");
        d.setColor(Qt::green);
        d.cleanMixerBrush();
        d.beginStroke(24, 20);
        d.continueStroke(48, 20);
        d.endStroke();
        const QColor streak = d.layerImage(0).pixelColor(36, 20);
        QVERIFY(streak.red() > 0 && streak.blue() > 0 && streak.green() == 0);
        QCOMPARE(d.layerImage(0).pixelColor(36, 2), QColor(Qt::blue));
        d.undo();
        QCOMPARE(d.layerImage(0), original);
    }
    void mixerAltLoadsMulticolourOrSolidPaintWithoutDrawing()
    {
        QTemporaryDir dir;
        QImage        image(80, 32, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::blue);
        QPainter painter(&image);
        painter.fillRect(0, 0, 20, 32, Qt::red);
        painter.end();
        const QString path = dir.filePath("mixer-sample.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("mixerBrush");
        d.setBrushSize(12);
        d.setBrushHardness(1);
        d.setColor(Qt::green);
        d.setMixerWet(0);
        d.setMixerLoad(1);
        const int history = d.historyIndex();
        d.beginStroke(20, 16, true);
        d.continueStroke(40, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.color(), QColor(Qt::green));
        QVERIFY(d.mixerLoadColor().red() > 0 && d.mixerLoadColor().blue() > 0);
        d.addLayer();
        const int active = d.activeLayer();
        d.beginStroke(56, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(53, 16), QColor(Qt::red));
        QCOMPARE(d.layerImage(active).pixelColor(59, 16), QColor(Qt::blue));
        d.undo();
        d.setActiveLayer(0);
        d.setMixerSolidOnly(true);
        d.beginStroke(20, 16, true);
        d.endStroke();
        QCOMPARE(d.mixerLoadColor(), QColor(Qt::blue));
        d.setActiveLayer(active);
        d.beginStroke(56, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(53, 16), QColor(Qt::blue));
        QCOMPARE(d.layerImage(active).pixelColor(59, 16), QColor(Qt::blue));
        d.undo();
        d.setMixerAutoLoad(false);
        d.setMixerAutoClean(true);
        d.loadMixerBrush();
        d.beginStroke(56, 16);
        d.endStroke();
        QVERIFY(!d.mixerLoaded());
        d.loadMixerBrush();
        QVERIFY(d.mixerLoaded());
        QCOMPARE(d.mixerLoadColor(), QColor(Qt::blue));
        d.setMixerAutoLoad(true);
        d.beginStroke(68, 16);
        d.endStroke();
        QVERIFY(d.mixerLoaded());
    }
    void mixerSamplesLayersClipsSelectionsAndPaintsMasks()
    {
        Document d;
        QVERIFY(d.newDocument(80, 40, true));
        d.setColor(Qt::yellow);
        d.fillWithColor(true);
        const QImage background = d.layerImage(0);
        d.addLayer();
        const int active = d.activeLayer();
        d.setTool("mixerBrush");
        d.setBrushSize(12);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setMixerWet(1);
        d.setMixerMix(1);
        d.cleanMixerBrush();
        d.beginStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(20, 20).alpha(), 0);
        d.setMixerSampleAllLayers(true);
        d.beginStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(20, 20), QColor(Qt::yellow));
        QCOMPARE(d.layerImage(0), background);
        d.setTool("ellipticalSelect");
        d.beginStroke(36, 6);
        d.continueStroke(54, 30);
        d.endStroke();
        d.setTool("mixerBrush");
        d.setMixerWet(0);
        d.setMixerLoad(1);
        d.setColor(Qt::red);
        d.beginStroke(44, 20);
        d.continueStroke(56, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(44, 20), QColor(Qt::red));
        QCOMPARE(d.layerImage(active).pixelColor(36, 6).alpha(), 0);
        QCOMPARE(d.layerImage(active).pixelColor(56, 20).alpha(), 0);
        d.deselect();
        d.addLayerMask();
        d.setEditingMask(true);
        const QImage pixels = d.layerImage(active);
        d.setColor(Qt::black);
        d.beginStroke(20, 20);
        d.continueStroke(32, 20);
        d.endStroke();
        QCOMPARE(d.maskImage(active).pixelColor(20, 20), QColor(Qt::black));
        QCOMPARE(d.maskImage(active).pixelColor(64, 20), QColor(Qt::white));
        QCOMPARE(d.layerImage(active), pixels);
        d.undo();
        QCOMPARE(d.maskImage(active).pixelColor(20, 20), QColor(Qt::white));
    }
    void mixerShiftClickPaintsStraightLineAndPresetsAreEditable()
    {
        Document d;
        QVERIFY(d.newDocument(96, 40, true));
        d.setTool("mixerBrush");
        d.applyMixerPreset(1);
        QCOMPARE(d.mixerPreset(), 1);
        d.setBrushSize(6);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setColor(Qt::red);
        d.beginStroke(12, 20);
        d.endStroke();
        const int history = d.historyIndex();
        d.beginStroke(80, 20, false, true);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(48, 20).red() > 250);
        QCOMPARE(d.layerImage(0).pixelColor(48, 30).alpha(), 0);
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(48, 20).alpha(), 0);
        d.applyMixerPreset(4);
        QCOMPARE(d.mixerWet(), 1.);
        QCOMPARE(d.mixerMix(), .5);
        QCOMPARE(d.mixerPreset(), 4);
        d.setMixerWet(.75);
        QCOMPARE(d.mixerPreset(), 0);
    }
    void colorReplacementSamplingUndoAndLocality()
    {
        QTemporaryDir dir;
        QImage        image(80, 40, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::blue);
        QPainter painter(&image);
        painter.fillRect(0, 0, 30, 40, Qt::red);
        painter.end();
        const QString path = dir.filePath("replacement.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        const QImage original = d.layerImage(0);
        d.setTool("colorReplacement");
        QCOMPARE(d.tool(), QString("colorReplacement"));
        d.setBrushSize(8);
        d.setBrushSmoothing(0);
        d.setBrushHardness(1);
        d.setColor(Qt::green);
        d.setReplacementTolerance(0);
        d.setReplacementSampling(1);
        const int history = d.historyIndex();
        d.beginStroke(20, 20);
        d.continueStroke(50, 20);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(20, 20).green() > 100);
        QCOMPARE(d.layerImage(0).pixelColor(45, 20), QColor(Qt::blue));
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 80; ++x)
                if (x < 15 || x > 55 || y < 15 || y > 25)
                    QCOMPARE(d.layerImage(0).pixelColor(x, y), image.pixelColor(x, y));
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QVERIFY(d.layerImage(0).pixelColor(20, 20).green() > 100);
        d.undo();
        d.setReplacementSampling(0);
        d.beginStroke(20, 20);
        d.continueStroke(50, 20);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(45, 20).green() > 0);
        d.undo();
        d.beginStroke(20, 20);
        d.continueStroke(50, 20);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
        d.setReplacementSampling(2);
        d.setReplacementLimits(1);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(20, 20);
        d.continueStroke(50, 20);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(20, 20), QColor(Qt::red));
        QVERIFY(d.layerImage(0).pixelColor(45, 20).green() > 0);
        const int beforePick = d.historyIndex();
        d.beginStroke(2, 2, true);
        d.continueStroke(60, 20);
        d.endStroke();
        QCOMPARE(d.color(), QColor(Qt::red));
        QCOMPARE(d.historyIndex(), beforePick);
    }
    void colorReplacementLimitsToleranceAndEdges()
    {
        QTemporaryDir dir;
        QImage        image(40, 24, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::red);
        QPainter painter(&image);
        painter.fillRect(19, 0, 2, 24, Qt::blue);
        painter.end();
        const QString path = dir.filePath("islands.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("colorReplacement");
        d.setBrushSize(40);
        d.setBrushHardness(1);
        d.setColor(Qt::green);
        d.setReplacementTolerance(0);
        d.beginStroke(16, 12);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(16, 12).green() > 100);
        QCOMPARE(d.layerImage(0).pixelColor(25, 12), QColor(Qt::red));
        QCOMPARE(d.layerImage(0).pixelColor(20, 12), QColor(Qt::blue));
        d.undo();
        d.setReplacementLimits(1);
        d.beginStroke(16, 12);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(25, 12).green() > 100);
        QCOMPARE(d.layerImage(0).pixelColor(20, 12), QColor(Qt::blue));
        d.undo();
        d.setReplacementLimits(0);
        d.setReplacementTolerance(100);
        d.beginStroke(16, 12);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(20, 12).green() > 0);
        d.undo();
        d.setReplacementLimits(2);
        d.beginStroke(16, 12);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(20, 12), QColor(Qt::blue));
        QCOMPARE(d.layerImage(0).pixelColor(25, 12), QColor(Qt::red));
    }
    void colorReplacementAntialiasAndUnchangedStroke()
    {
        Document d;
        QVERIFY(d.newDocument(32, 24, true));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setTool("colorReplacement");
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setColor(Qt::green);
        d.setReplacementAntialias(false);
        d.beginStroke(16.25, 12.25);
        d.endStroke();
        const auto mixedPixels = [](const QImage &_image) {
            int count = 0;
            for (int y = 0; y < _image.height(); ++y)
                for (int x = 0; x < _image.width(); ++x) {
                    const QColor c = _image.pixelColor(x, y);
                    if (c.red() > 0 && c.green() > 0)
                        ++count;
                }
            return count;
        };
        QCOMPARE(mixedPixels(d.layerImage(0)), 0);
        d.undo();
        d.setReplacementAntialias(true);
        d.beginStroke(16.25, 12.25);
        d.endStroke();
        QVERIFY(mixedPixels(d.layerImage(0)) > 0);
        d.undo();
        d.setColor(Qt::red);
        const int history = d.historyIndex();
        d.beginStroke(16, 12);
        d.endStroke();
        QCOMPARE(d.historyIndex(), history);
    }
    void colorReplacementModesPreserveAlphaAndLuminosity()
    {
        QTemporaryDir dir;
        QImage        image(32, 24, QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(200, 80, 50, 180));
        image.setPixelColor(16, 11, Qt::transparent);
        const QString path = dir.filePath("modes.png");
        QVERIFY(image.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("colorReplacement");
        d.setBrushSize(16);
        d.setBrushHardness(1);
        d.setReplacementLimits(1);
        d.setColor(QColor(40, 170, 100));
        const QColor original = d.layerImage(0).pixelColor(16, 12);
        const auto   lum      = [](const QColor &_c) {
            return .3 * _c.red() + .59 * _c.green() + .11 * _c.blue();
        };
        for (int mode = 0; mode < 4; ++mode) {
            d.setReplacementMode(mode);
            d.beginStroke(16, 12);
            d.endStroke();
            const QColor result = d.layerImage(0).pixelColor(16, 12);
            QCOMPARE(result.alpha(), original.alpha());
            QCOMPARE(d.layerImage(0).pixelColor(16, 11).alpha(), 0);
            QVERIFY(result != original);
            const qreal expected = mode == 3 ? lum(d.color()) : lum(original);
            QVERIFY(qAbs(lum(result) - expected) < 2);
            if (mode == 2) {
                const QColor ink      = d.color();
                const int    range    = qMax(result.red(), qMax(result.green(), result.blue())) -
                                        qMin(result.red(), qMin(result.green(), result.blue()));
                const int    inkRange = qMax(ink.red(), qMax(ink.green(), ink.blue())) -
                                        qMin(ink.red(), qMin(ink.green(), ink.blue()));
                QVERIFY(qAbs(range - inkRange) < 3);
            }
            d.undo();
        }
        d.setTool("ellipticalSelect");
        d.beginStroke(10, 6);
        d.continueStroke(22, 18);
        d.endStroke();
        d.setTool("colorReplacement");
        d.setReplacementMode(0);
        d.setBrushSize(30);
        d.beginStroke(16, 12);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(16, 12) != original);
        QCOMPARE(d.layerImage(0).pixelColor(10, 6), image.pixelColor(10, 6));
    }
    void replacementAllocatesOnlyTouchedTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.setColor(Qt::red);
        d.beginStroke(100, 100);
        d.endStroke();
        const auto original = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
        d.setTool("colorReplacement");
        d.setColor(Qt::blue);
        const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.beginStroke(100, 100);
        d.continueStroke(110, 110);
        const auto usage = d.memoryUsage();
        QVERIFY(usage["strokeCoverageTiles"].toInt() > 0);
        QVERIFY(usage["strokeCoverageBytes"].toLongLong() <= 256LL * 256 * 4);
        QVERIFY(usage["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 4);
        d.endStroke();
        const auto after = d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30});
        QVERIFY(after != original);
        d.undo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30}), original);
        d.redo();
        QCOMPARE(d.gpuLayerStack().layers.first().image.region({90, 90, 30, 30}), after);
        QCOMPARE(errors.size(), 0);
    }
    void replacementTileBoundariesKeepSamplingAndLimits()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(523, 531, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(
                    x, y,
                    QColor(140 + x % 60, 70 + y % 50, 40 + (x + y) % 40, 150 + (x * 3 + y) % 106));
        const auto url = QUrl::fromLocalFile(directory.filePath("replacement.png"));
        QVERIFY(image.save(url.toLocalFile()));
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int mode = 0; mode < 4; ++mode)
            for (int sampling = 0; sampling < 3; ++sampling)
                for (int limits = 0; limits < 3; ++limits) {
                    Document d;
                    QVERIFY(d.openFile(url));
                    const auto before = d.layerImage(0);
                    d.setTool("select");
                    d.beginStroke(245, 244);
                    d.continueStroke(283, 280);
                    d.endStroke();
                    d.modifySelection("feather", 2);
                    d.setTool("colorReplacement");
                    d.setColor(QColor(21, 67, 189));
                    d.setSecondaryColor(before.pixelColor(253, 251));
                    d.setReplacementMode(mode);
                    d.setReplacementSampling(sampling);
                    d.setReplacementLimits(limits);
                    d.setReplacementTolerance(70);
                    d.setBrushSize(25);
                    d.setBrushHardness(.54);
                    d.setBrushSmoothing(0);
                    d.beginStroke(253.25, 251.75);
                    d.continueStroke(269.5, 266.25);
                    d.endStroke();
                    const auto after = d.layerImage(0);
                    QVERIFY(after != before);
                    for (const QRect &outside : QRegion(after.rect()) - QRegion(235, 233, 50, 50))
                        QCOMPARE(after.copy(outside), before.copy(outside));
                    pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                                  after.sizeInBytes()));
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(0), after);
                    d.beginStroke(260, 260);
                    d.cancelStroke();
                    QCOMPARE(d.layerImage(0), after);
                }
        qInfo() << "Replacement pixels, 36 combinations" << pixels.result().toHex();
    }
    void compositedPickupStrokeDigest_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::newRow("smudge") << QStringLiteral("smudge");
        QTest::newRow("mixer") << QStringLiteral("mixerBrush");
    }
    void compositedPickupStrokeDigest()
    {
        QFETCH(QString, tool);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16}) {
            QImage source(517, 523, bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(
                        x, y,
                        QColor::fromRgba64(ushort(x * 173 + y * 17), ushort(y * 199 + x * 23),
                                           ushort(x * 37 + y * 67),
                                           ushort(30000 + (x * 137 + y * 211) % 35536)));
            const auto file = QUrl::fromLocalFile(directory.filePath("pickup.png"));
            QVERIFY(source.save(file.toLocalFile()));
            for (bool allLayers : {false, true})
                for (const QString &effect :
                     {QString{}, QStringLiteral("boxBlur"), QStringLiteral("noise")})
                    for (bool mask : {false, true})
                        for (const QPoint &anchor :
                             {QPoint(2, 2), QPoint(255, 256), QPoint(510, 518)}) {
                            if (bits == 16 && !mask)
                                continue;
                            Document d;
                            QVERIFY(d.openFile(file));
                            d.addLayer();
                            d.setBrushSize(80);
                            d.setColor(QColor(17, 221, 53, 197));
                            d.beginStroke(anchor.x(), anchor.y());
                            d.endStroke();
                            d.addLayer();
                            d.setColor(QColor(231, 27, 118, 173));
                            d.beginStroke(anchor.x(), anchor.y());
                            d.endStroke();
                            if (!effect.isEmpty())
                                d.addAdjustmentLayer(effect);
                            d.setActiveLayer(1);
                            if (mask) {
                                d.addLayerMask();
                                d.setColor(Qt::black);
                                d.beginStroke(anchor.x(), anchor.y());
                                d.endStroke();
                            }
                            d.setTool(tool);
                            d.setBrushSize(17);
                            d.setBrushHardness(.6);
                            d.setBrushSmoothing(0);
                            d.setToolStrength(.63);
                            d.setSmudgeSampleAllLayers(allLayers);
                            d.setMixerSampleAllLayers(allLayers);
                            d.setMixerWet(.7);
                            d.setMixerMix(.6);
                            d.setMixerFlow(.8);
                            d.setMixerLoad(.8);
                            d.setMixerAutoClean(false);
                            d.setMixerAutoLoad(false);
                            d.setMixerSolidOnly(false);
                            if (tool == "mixerBrush")
                                d.sampleMixerBrush(anchor.x(), anchor.y());
                            const QImage before  = mask ? d.maskImage(1) : d.layerImage(1);
                            const int    history = d.historyIndex();
                            d.beginStroke(anchor.x() + .25, anchor.y() + .75);
                            d.continueStroke(anchor.x() + 12.25, anchor.y() + 7.75);
                            d.continueStroke(anchor.x() + 3.25, anchor.y() + 2.75);
                            d.endStroke();
                            const QImage result = mask ? d.maskImage(1) : d.layerImage(1);
                            for (int y = 0; y < result.height(); ++y)
                                hash.addData(QByteArrayView(
                                    reinterpret_cast<const char *>(result.constScanLine(y)),
                                    result.width() * result.depth() / 8));
                            if (d.historyIndex() != history) {
                                d.undo();
                                QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), before);
                                d.redo();
                                QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), result);
                            }
                            d.beginStroke(301, 280);
                            d.cancelStroke();
                            QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), result);
                        }
        }
        QCOMPARE(hash.result().toHex(),
                 tool == "smudge"
                     ? filterReference(
                           "78315359d8def1e00cf94dd46b784e1a213f50482a70606d436e894bef7d4e15",
                           "252c539838bd1b2d888a71c3d725c1890c7dacc9dc7947497883c6c8d0825ad4",
                           "46b1b7649f8407555c8370b461ce05969c2cbc1caf137932db168b67862654af")
                     : filterReference(
                           "cce25b12be8a9cf6b88a90c5c3965bf1263e5b39f83db33ebe9d88b03cf22638",
                           "147be86cbc11cfa885cb831d7d1ba7e69c57b97a787d307b4850dbee20b8bf6b",
                           "2c3aa3b7367c884414dae5b3a2e2be7aa4925894a23f3c8fd10b290daae39ecb"));
    }
    void largeCompositePickupProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_COMPOSITE_PICKUP_PROBE"))
            QSKIP("Set PHOTOCRAP_COMPOSITE_PICKUP_PROBE=1 to measure 24 MP pickup tools.");
        for (const QString &tool : {QStringLiteral("smudge"), QStringLiteral("mixerBrush")}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, 8));
            d.setBrushSize(12);
            d.setBrushHardness(1);
            d.setColor(Qt::red);
            d.beginStroke(80, 80);
            d.endStroke();
            d.addLayer();
            d.setTool(tool);
            d.setBrushSmoothing(0);
            d.setSmudgeSampleAllLayers(true);
            d.setMixerSampleAllLayers(true);
            QElapsedTimer timer;
            timer.start();
            const int history = d.historyIndex();
            d.beginStroke(80, 80);
            d.continueStroke(85, 85);
            d.endStroke();
            const auto elapsed = timer.nsecsElapsed();
            QCOMPARE(d.historyIndex(), history + 1);
            d.setEyedropperSource(1);
            d.setEyedropperSize(1);
            qInfo() << "24 MP / 8-bit pickup tool, ns and sample:" << tool << elapsed
                    << d.sampleToolColor(80, 80);
        }
    }

    void smudgeTransportsPaintOnlyAlongTheStrokeAndRemainsUndoable()
    {
        Document d;
        QVERIFY(d.newDocument(96, 48, true));
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setTool("select");
        d.beginStroke(0, 0);
        d.continueStroke(31, 47);
        d.endStroke();
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.deselect();
        d.setTool("smudge");
        d.setBrushSize(12);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setToolStrength(1);
        d.setColor(Qt::green);
        const QImage original = d.layerImage(0);
        const int    history  = d.historyIndex();
        d.beginStroke(24, 24);
        d.continueStroke(48, 24);
        d.continueStroke(60, 24);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(48, 24), QColor(Qt::red));
        QCOMPARE(d.layerImage(0).pixelColor(48, 4), QColor(Qt::blue));
        QCOMPARE(d.layerImage(0).pixelColor(84, 24), QColor(Qt::blue));
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.layerImage(0), original);
        d.redo();
        QCOMPARE(d.layerImage(0).pixelColor(48, 24), QColor(Qt::red));
        d.undo();
        d.setToolStrength(.5);
        d.beginStroke(28, 24);
        d.continueStroke(36, 24);
        d.endStroke();
        const QColor mixed = d.layerImage(0).pixelColor(34, 24);
        QVERIFY(mixed.red() > 0 && mixed.blue() > 0 && mixed.green() == 0);
        d.undo();
        d.beginStroke(24, 24);
        d.continueStroke(48, 24);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0), original);
    }
    void smudgeFingerPaintingAndAltIntroduceForegroundColour()
    {
        Document d;
        QVERIFY(d.newDocument(64, 32, true));
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setTool("smudge");
        d.setBrushSize(10);
        d.setBrushHardness(1);
        d.setToolStrength(1);
        d.setColor(Qt::red);
        d.beginStroke(16, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(16, 16), QColor(Qt::blue));
        d.beginStroke(16, 16, true);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(16, 16), QColor(Qt::red));
        QVERIFY(!d.smudgeFingerPainting());
        d.undo();
        d.setSmudgeFingerPainting(true);
        d.beginStroke(32, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(32, 16), QColor(Qt::red));
    }
    void smudgeSamplesVisibleLayersAndRespectsSelectionsAndMasks()
    {
        Document d;
        QVERIFY(d.newDocument(64, 32, true));
        d.setColor(Qt::yellow);
        d.fillWithColor(true);
        const QImage background = d.layerImage(0);
        d.addLayer();
        const int active = d.activeLayer();
        d.setTool("smudge");
        d.setBrushSize(10);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setToolStrength(1);
        d.beginStroke(16, 16);
        d.continueStroke(32, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(32, 16).alpha(), 0);
        d.setSmudgeSampleAllLayers(true);
        d.beginStroke(16, 16);
        d.continueStroke(32, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(32, 16), QColor(Qt::yellow));
        QCOMPARE(d.layerImage(0), background);
        d.setTool("ellipticalSelect");
        d.beginStroke(36, 6);
        d.continueStroke(54, 26);
        d.endStroke();
        d.setTool("smudge");
        d.setColor(Qt::red);
        d.beginStroke(44, 16, true);
        d.continueStroke(54, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(active).pixelColor(44, 16), QColor(Qt::red));
        QCOMPARE(d.layerImage(active).pixelColor(56, 16).alpha(), 0);
        QCOMPARE(d.layerImage(active).pixelColor(36, 6).alpha(), 0);
        d.deselect();
        d.addLayerMask();
        d.setEditingMask(true);
        d.setColor(Qt::black);
        d.beginStroke(16, 16, true);
        d.continueStroke(32, 16);
        d.endStroke();
        QCOMPARE(d.maskImage(active).pixelColor(24, 16), QColor(Qt::black));
        QCOMPARE(d.maskImage(active).pixelColor(48, 16), QColor(Qt::white));
        d.undo();
        QCOMPARE(d.maskImage(active).pixelColor(24, 16), QColor(Qt::white));
    }
    void smudgeAllocatesOnlyLocalDestinationTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false));
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        d.setColor(Qt::black);
        d.setSmudgeFingerPainting(true);
        QSignalSpy errors(&d, &Document::errorOccurred);
        for (bool mask : {false, true}) {
            if (mask)
                d.addLayerMask();
            d.setTool("smudge");
            const auto before = d.memoryUsage()["tileHeapBytes"].toLongLong();
            d.beginStroke(100, 100);
            d.continueStroke(110, 110);
            QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() - before <= 256LL * 256 * 4);
            QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
            d.cancelStroke();
        }
        QCOMPARE(errors.size(), 0);
    }
    void smudgeTileBordersKeepPickupAndHistory()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            QImage image(523, 531,
                         bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                    : QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    image.setPixelColor(x, y,
                                        QColor::fromRgba64((x * 197 + y * 31) % 65536,
                                                           (y * 173 + x * 17) % 65536,
                                                           (x * 113 + y * 227) % 65536,
                                                           20001 + (x * 67 + y * 13) % 45535));
            const auto url = QUrl::fromLocalFile(directory.filePath("smudge.png"));
            QVERIFY(image.save(url.toLocalFile()));
            for (bool mask : {false, true}) {
                if (bits == 16 && !mask)
                    continue; // The legacy Doigt tool still rejects 16-bit colour planes.
                Document d;
                QVERIFY(d.openFile(url));
                if (mask)
                    d.addLayerMask();
                const auto before = mask ? d.maskImage(0) : d.layerImage(0);
                d.setTool("ellipticalSelect");
                d.beginStroke(245, 241);
                d.continueStroke(288, 282);
                d.endStroke();
                d.modifySelection("feather", 2);
                d.setTool("smudge");
                d.setBrushSize(27);
                d.setBrushHardness(.43);
                d.setBrushSmoothing(0);
                d.setBrushAngle(33);
                d.setBrushRoundness(.62);
                d.setToolStrength(.72);
                d.setColor(Qt::black);
                d.beginStroke(253.25, 251.75, mask);
                d.continueStroke(271.5, 266.25);
                d.endStroke();
                const auto after = mask ? d.maskImage(0) : d.layerImage(0);
                QCOMPARE(after.format(), before.format());
                QVERIFY(after != before);
                const QImage hashed =
                    mask ? after.convertToFormat(QImage::Format_ARGB32_Premultiplied) : after;
                qInfo() << "Smudge pixels" << bits << mask
                        << QCryptographicHash::hash(
                               QByteArrayView(reinterpret_cast<const char *>(hashed.constBits()),
                                              hashed.sizeInBytes()),
                               QCryptographicHash::Sha256)
                               .toHex();
                for (const QRect &outside : QRegion(after.rect()) - QRegion(230, 230, 65, 65)) {
                    // A previously uniform mask is stored as one pixel.
                    if (before.size() == QSize(1, 1))
                        QCOMPARE(after.copy(outside).pixelColor(0, 0), before.pixelColor(0, 0));
                    else
                        QCOMPARE(after.copy(outside), before.copy(outside));
                }
                d.undo();
                QCOMPARE(mask ? d.maskImage(0) : d.layerImage(0), before);
                d.redo();
                QCOMPARE(mask ? d.maskImage(0) : d.layerImage(0), after);
                d.beginStroke(2, 2, true);
                d.continueStroke(20, 5);
                d.cancelStroke();
                QCOMPARE(mask ? d.maskImage(0) : d.layerImage(0), after);
            }
        }
    }
    void cloneStampKeepsSourceOffsetAndClipsToSelection()
    {
        QTemporaryDir dir;
        QImage        source(64, 32, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixelColor(x, y, QColor(x * 4, y * 8, 80));
        const QString path = dir.filePath("source.png");
        QVERIFY(source.save(path));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
        d.setTool("cloneStamp");
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        const int    before   = d.historyIndex();
        const QImage original = d.layerImage(0);
        d.beginStroke(40, 16);
        d.endStroke();
        QCOMPARE(d.historyIndex(), before);
        QCOMPARE(d.layerImage(0), original);
        d.setCloneSource(8, 16);
        QCOMPARE(d.historyIndex(), before);
        d.beginStroke(40, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(40, 16), source.pixelColor(8, 16));
        QCOMPARE(d.layerImage(0).pixelColor(60, 16), source.pixelColor(60, 16));
        d.beginStroke(48, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(48, 16), source.pixelColor(16, 16));
        d.setStampAligned(false);
        d.beginStroke(56, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(56, 16), source.pixelColor(8, 16));
        d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(56, 16), source.pixelColor(56, 16));
        d.setTool("select");
        d.beginStroke(38, 14);
        d.continueStroke(42, 18);
        d.endStroke();
        const QImage beforeClip = d.layerImage(0);
        d.setTool("cloneStamp");
        d.setCloneSource(20, 16);
        d.beginStroke(40, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(40, 16), source.pixelColor(20, 16));
        QCOMPARE(d.layerImage(0).pixelColor(36, 16), beforeClip.pixelColor(36, 16));
        d.beginStroke(41, 16);
        d.cancelStroke();
        QCOMPARE(d.layerImage(0).pixelColor(40, 16), source.pixelColor(20, 16));
    }
    void cloneStampSamplesBelowAndAllLayersAndMasks()
    {
        Document d;
        QVERIFY(d.newDocument(48, 32, true));
        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.addLayer();
        const int destination = d.activeLayer();
        d.addLayer();
        d.setColor(Qt::blue);
        d.fillWithColor(true);
        d.setActiveLayer(destination);
        d.setTool("cloneStamp");
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setBrushFlow(1);
        d.setCloneSource(8, 16);
        d.setCloneSampleMode(1);
        d.beginStroke(24, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(destination).pixelColor(24, 16), QColor(Qt::red));
        d.setCloneSampleMode(2);
        d.beginStroke(36, 16);
        d.endStroke();
        QCOMPARE(d.layerImage(destination).pixelColor(36, 16), QColor(Qt::blue));
        d.addLayerMask();
        d.setEditingMask(true);
        d.setTool("brush");
        d.setColor(Qt::black);
        d.beginStroke(8, 16);
        d.endStroke();
        d.setTool("cloneStamp");
        d.setCloneSource(8, 16);
        d.beginStroke(24, 16);
        d.endStroke();
        QCOMPARE(d.maskImage(destination).pixelColor(24, 16), QColor(Qt::black));
        QCOMPARE(d.maskImage(destination).pixelColor(44, 16), QColor(Qt::white));
        d.undo();
        QCOMPARE(d.maskImage(destination).pixelColor(24, 16), QColor(Qt::white));
    }
    void compositeCloneStrokeDigest()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16}) {
            QImage source(517, 523, bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(
                        x, y,
                        QColor::fromRgba64(ushort(x * 173 + y * 17), ushort(y * 199 + x * 23),
                                           ushort(x * 37 + y * 67),
                                           ushort(30000 + (x * 137 + y * 211) % 35536)));
            const auto file = QUrl::fromLocalFile(directory.filePath("clone-source.png"));
            QVERIFY(source.save(file.toLocalFile()));
            for (int mode : {0, 1, 2})
                for (const QString &effect :
                     {QString{}, QStringLiteral("boxBlur"), QStringLiteral("noise")})
                    for (bool mask : {false, true}) {
                        Document d;
                        QVERIFY(d.openFile(file));
                        d.addLayer();
                        d.addLayer();
                        d.setBrushSize(80);
                        d.setColor(QColor(17, 221, 53, 197));
                        d.beginStroke(256, 256);
                        d.endStroke();
                        if (!effect.isEmpty())
                            d.addAdjustmentLayer(effect);
                        d.setActiveLayer(1);
                        if (mask) {
                            d.addLayerMask();
                            d.setColor(Qt::black);
                            d.beginStroke(254, 255);
                            d.endStroke();
                        }
                        const QImage before = mask ? d.maskImage(1) : d.layerImage(1);
                        d.setTool("cloneStamp");
                        d.setBrushSize(27);
                        d.setBrushHardness(.6);
                        d.setBrushSmoothing(0);
                        d.setBrushFlow(.71);
                        d.setBrushOpacity(.83);
                        d.setCloneSampleMode(mode);
                        d.setCloneSource(254, 255);
                        d.beginStroke(260.25, 264.75);
                        d.continueStroke(280.25, 264.75);
                        d.continueStroke(255.25, 250.75);
                        d.endStroke();
                        const QImage result = mask ? d.maskImage(1) : d.layerImage(1);
                        for (int y = 0; y < result.height(); ++y)
                            hash.addData(QByteArrayView(
                                reinterpret_cast<const char *>(result.constScanLine(y)),
                                result.width() * result.depth() / 8));
                        d.undo();
                        QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), before);
                        d.redo();
                        QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), result);
                        d.beginStroke(301, 280);
                        d.cancelStroke();
                        QCOMPARE(mask ? d.maskImage(1) : d.layerImage(1), result);
                    }
        }
        compareRasterDigest(
            hash.result().toHex(),
            filterReference("13537ea6c2f1f78417bfe686cc085a7dd3b969b2061ae2af6830aacac6715d62",
                            "4e9144d74453c0546afde97b06f273757033eb93ae831eee49a4219fe999da34",
                            "61c0138f0c668fa95bb354ef209475db6ff918590e7a6671fca0c6424a50f455",
                            "e4f8847b2208630c723806bb376eae1eba5e02c9d9422bc62af7f22562efec93",
                            "14abed00cfe1980c50effa4f3509d745b7db4f22a550fa6bdf1f922e155f4c8b"),
            "6bcef8340509d608a741eb77d621cc213743fb64c7ce458dfc12ef711eefd355",
            "c813c4809d72aa5c31eacbad4498828f8ba951339c11758ac78c0624e3f00f4c");
    }
    void largeCompositeCloneProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_COMPOSITE_CLONE_PROBE"))
            QSKIP("Set PHOTOCRAP_COMPOSITE_CLONE_PROBE=1 to measure native 24 MP clone strokes.");
        for (int mode : {1, 2}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, 16));
            d.setBrushSize(12);
            d.setBrushHardness(1);
            d.setColor(Qt::red);
            d.beginStroke(80, 80);
            d.endStroke();
            d.addLayer();
            d.setTool("cloneStamp");
            d.setBrushSmoothing(0);
            d.setCloneSampleMode(mode);
            d.setCloneSource(80, 80);
            QElapsedTimer timer;
            timer.start();
            d.beginStroke(200, 200);
            d.continueStroke(205, 205);
            d.endStroke();
            const auto elapsed = timer.nsecsElapsed();
            d.setEyedropperSource(1);
            d.setEyedropperSize(1);
            QCOMPARE(d.sampleToolColor(200, 200), QColor(Qt::red));
            qInfo() << "24 MP / 16-bit clone stroke, mode and ns:" << mode << elapsed;
        }
    }

    void tiledCloneSamplingMatchesFullPainter()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            QImage source(523, 531,
                          bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                     : QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(x, y,
                                         QColor::fromRgba64((x * 197 + y * 31) % 65536,
                                                            (y * 173 + x * 17) % 65536,
                                                            (x * 113 + y * 227) % 65536,
                                                            20001 + (x * 67 + y * 13) % 45535));
            const auto url = QUrl::fromLocalFile(directory.filePath("clone.png"));
            QVERIFY(source.save(url.toLocalFile()));
            for (const auto anchor :
                 {QPointF(260.25, 264.75), QPointF(4.25, 3.75), QPointF(520.75, 528.25)}) {
                Document d;
                QVERIFY(d.openFile(url));
                const QImage before      = d.layerImage(0);
                const QPoint sourcePoint = anchor.x() < 10 ? QPoint(0, 0) : QPoint(254, 255);
                QImage       coverage    = ImageUtils::blank(before.size(), before.format());
                {
                    QPainter p(&coverage);
                    p.setRenderHint(QPainter::Antialiasing);
                    p.setPen(Qt::NoPen);
                    p.setBrush(Qt::white);
                    p.drawEllipse(anchor, 13.5, 13.5);
                }
                QImage overlay = ImageUtils::blank(before.size(), before.format());
                {
                    QPainter p(&overlay);
                    p.drawImage(anchor - sourcePoint, before);
                    p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
                    p.drawImage(0, 0, coverage);
                }
                QImage expected = before.copy();
                {
                    QPainter p(&expected);
                    p.drawImage(0, 0, overlay);
                }
                d.setTool("cloneStamp");
                d.setBrushSize(27);
                d.setBrushHardness(1);
                d.setBrushFlow(1);
                d.setBrushOpacity(1);
                d.setCloneSource(sourcePoint.x(), sourcePoint.y());
                d.beginStroke(anchor.x(), anchor.y());
                d.endStroke();
                QCOMPARE(d.layerImage(0), expected);
                d.undo();
                QCOMPARE(d.layerImage(0), before);
                d.redo();
                QCOMPARE(d.layerImage(0), expected);
            }
        }
    }
    void stampsAllocateOnlyLocalTiles()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.setColor(Qt::blue);
        d.setBrushSize(12);
        d.beginStroke(80, 80);
        d.endStroke();
        d.setBrushSmoothing(0);
        d.setCloneSource(80, 80);
        for (bool mask : {false, true}) {
            if (mask)
                d.addLayerMask();
            for (const auto &tool : {"cloneStamp", "patternStamp"}) {
                d.setTool(tool);
                const auto before = d.memoryUsage()["tileHeapBytes"].toLongLong();
                d.beginStroke(100, 100);
                d.continueStroke(110, 110);
                const auto usage = d.memoryUsage();
                QVERIFY(usage["strokeCoverageTiles"].toInt() > 0);
                QVERIFY(usage["strokeCoverageBytes"].toLongLong() <= 256LL * 256 * 8);
                QVERIFY(usage["tileHeapBytes"].toLongLong() - before <= 256LL * 256 * 8);
                d.cancelStroke();
                QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
            }
        }
    }
    void patternStampRepeatsAndDefinesCustomPatterns()
    {
        Document d;
        QVERIFY(d.newDocument(80, 32, true));
        d.setTool("patternStamp");
        d.setBrushSize(8);
        d.setBrushHardness(1);
        d.setBrushFlow(1);
        d.beginStroke(8, 8);
        d.endStroke();
        const QColor first = d.layerImage(0).pixelColor(8, 8);
        d.beginStroke(32, 8);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(32, 8), first);
        d.beginStroke(44, 8);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(44, 8) != first);
        d.setStampAligned(false);
        d.beginStroke(56, 8);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(56, 8), first);
        d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(56, 8).alpha(), 0);
        QVERIFY(!d.defineStampPattern());
        d.setTool("select");
        d.beginStroke(2, 20);
        d.continueStroke(5, 23);
        d.endStroke();
        d.setColor(Qt::cyan);
        d.fillWithColor(true);
        QVERIFY(d.defineStampPattern());
        QVERIFY(d.hasCustomStampPattern());
        QCOMPARE(d.stampPattern(), 3);
        d.deselect();
        d.setTool("patternStamp");
        d.beginStroke(64, 24);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(64, 24), QColor(Qt::cyan));
        QCOMPARE(d.layerImage(0).pixelColor(76, 24).alpha(), 0);
    }
    void photoshopSelectionGesturesAndModifiers()
    {
        Document d;
        QVERIFY(d.newDocument(100, 100, true));
        d.setTool("select");
        d.beginStroke(10, 10);
        d.continueStroke(30, 30);
        d.endStroke();
        const QRegion original = d.selectionRegion();
        const int     revision = d.revision();
        d.setSelectionMode(1);
        d.beginStroke(50, 50);
        d.continueStroke(70, 70);
        d.endStroke();
        QVERIFY(d.selectionRegion().contains(QPoint(20, 20)));
        QVERIFY(d.selectionRegion().contains(QPoint(60, 60)));
        d.setSelectionMode(2);
        d.beginStroke(5, 5);
        d.continueStroke(40, 40);
        d.endStroke();
        QVERIFY(!d.selectionRegion().contains(QPoint(20, 20)));
        QVERIFY(d.selectionRegion().contains(QPoint(60, 60)));
        const QRegion beforeCancel = d.selectionRegion();
        d.setSelectionMode(0);
        d.beginStroke(80, 80);
        d.continueStroke(95, 95);
        d.cancelStroke();
        QCOMPARE(d.selectionRegion(), beforeCancel);
        d.beginStroke(60, 60);
        d.continueStroke(70, 65);
        d.endStroke();
        QVERIFY(d.selectionRegion().contains(QPoint(80, 70)));
        QVERIFY(!d.selectionRegion().contains(QPoint(51, 51)));
        QCOMPARE(d.revision(), revision);
        d.deselect();
        d.beginStroke(50, 50);
        d.setToolModifiers(true, true, false);
        d.continueStroke(60, 70);
        QCOMPARE(d.selection().width(), d.selection().height());
        QCOMPARE(d.selection().center(), QPoint(50, 50));
        const QSize size = d.selection().size();
        d.setToolModifiers(true, true, true);
        d.continueStroke(65, 75);
        QCOMPARE(d.selection().size(), size);
        QCOMPARE(d.selection().center(), QPoint(55, 55));
        d.endStroke();
        d.nudgeTool(0, -10);
        QCOMPARE(d.selection().center(), QPoint(55, 45));
        d.setSelectionMode(3);
        d.beginStroke(40, 40);
        d.continueStroke(60, 60);
        d.endStroke();
        QVERIFY(d.selectionRegion().contains(QPoint(50, 45)));
        QVERIFY(!d.selectionRegion().contains(QPoint(70, 45)));
        d.setSelectionMode(0);
        d.deselect();
        d.setTool("singleRowSelect");
        d.beginStroke(10, 10);
        d.continueStroke(80, 40);
        d.endStroke();
        QCOMPARE(d.selection(), QRect(0, 40, 100, 1));
        QVERIFY(!original.isEmpty());
    }
    void photoshopLassoMixedGesturesPreserveTheOriginalSelection()
    {
        Document d;
        QVERIFY(d.newDocument(100, 100, true));
        d.setTool("select");
        d.beginStroke(5, 5);
        d.continueStroke(20, 20);
        d.endStroke();
        const QRegion original = d.selectionRegion();
        d.setTool("lasso");
        d.setSelectionMode(1);
        d.beginStroke(50, 50);
        d.continueStroke(80, 50);
        d.continueStroke(65, 80);
        d.endStroke();
        QVERIFY(d.selectionRegion().contains(QPoint(10, 10)));
        QVERIFY(d.selectionRegion().contains(QPoint(65, 60)));
        const QRegion combined = d.selectionRegion();
        d.beginStroke(30, 30);
        d.continueStroke(45, 30);
        d.setToolModifiers(false, true, false);
        d.endStroke();
        QVERIFY(d.polygonLassoActive());
        d.addPolygonLassoPoint(45, 45);
        d.cancelPolygonLasso();
        QCOMPARE(d.selectionRegion(), combined);
        d.setTool("polygonalLasso");
        d.addPolygonLassoPoint(30, 30);
        d.setToolModifiers(true, false, false);
        d.addPolygonLassoPoint(50, 33);
        const auto path = d.selectionPath();
        QCOMPARE(path[0].toPointF().y(), path[1].toPointF().y());
        d.setToolModifiers(false, true, false);
        d.continuePolygonLasso(60, 50);
        d.continuePolygonLasso(40, 60);
        d.finishPolygonLasso();
        QVERIFY(d.selectionRegion().contains(QPoint(10, 10)));
        QVERIFY(d.selectionRegion().contains(QPoint(45, 45)));
        QVERIFY(!original.isEmpty());
    }
    void photoshopPaintAndShapeGestures()
    {
        Document d;
        QVERIFY(d.newDocument(100, 100, true));
        d.setBrushSize(3);
        d.setBrushHardness(1);
        d.setBrushSmoothing(0);
        d.setColor(Qt::red);
        d.setTool("brush");
        d.beginStroke(10, 10);
        d.endStroke();
        d.beginStroke(40, 40, false, true);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(25, 25).alpha() > 0);
        QCOMPARE(d.layerImage(0).pixelColor(25, 10).alpha(), 0);
        d.undo();
        QCOMPARE(d.layerImage(0).pixelColor(25, 25).alpha(), 0);
        d.beginStroke(10, 60);
        d.setToolModifiers(true, false, false);
        d.continueStroke(40, 67);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(30, 60).alpha() > 0);
        QCOMPARE(d.layerImage(0).pixelColor(30, 66).alpha(), 0);
        d.setTool("rectangle");
        d.setShapeNewLayer(false); // Exercise the explicit pixel mode in this gesture test.
        d.setShapeStrokeEnabled(false);
        d.setShapeFillColor(Qt::blue);
        d.beginStroke(60, 60, true, true);
        d.continueStroke(70, 80);
        d.endStroke();
        QCOMPARE(d.layerImage(0).pixelColor(41, 41), QColor(Qt::blue));
        QCOMPARE(d.layerImage(0).pixelColor(79, 79), QColor(Qt::blue));
        QCOMPARE(d.layerImage(0).pixelColor(39, 39).alpha(), 0);
        d.undo();
        d.setTool("move");
        d.beginStroke(0, 0, true);
        d.continueStroke(10, 0);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(10, 10).alpha() > 0);
        QCOMPARE(d.layers().size(), 2);
        QVERIFY(d.layerImage(1).pixelColor(20, 10).alpha() > 0);
        d.undo();
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.layerImage(0).pixelColor(20, 10).alpha(), 0);
    }
    void photoshopCropSliceAndRetouchModifiers()
    {
        Document d;
        QVERIFY(d.newDocument(100, 100, true));
        d.setTool("crop");
        d.setToolModifiers(true, true, false);
        d.beginCropGesture(50, 50);
        d.updateCropGesture(60, 70);
        d.endCropGesture();
        QCOMPARE(d.cropPoints().at(0).toMap().value("x").toReal(), 30.);
        QCOMPARE(d.cropPoints().at(2).toMap().value("x").toReal(), 70.);
        d.cancelCrop();
        d.setTool("slice");
        d.setToolModifiers(false, false, false);
        d.beginSliceGesture(50, 50);
        d.setToolModifiers(true, true, false);
        d.updateSliceGesture(60, 70);
        d.endSliceGesture();
        QCOMPARE(d.slices().first().toMap().value("width").toInt(), 40);
        QCOMPARE(d.slices().first().toMap().value("height").toInt(), 40);
        d.setTool("dodge");
        d.setColor(QColor(128, 128, 128));
        d.fillWithColor(true);
        d.setBrushSize(20);
        d.setToolStrength(1);
        d.beginStroke(50, 50, true);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(50, 50).red() < 128);
        d.undo();
        d.beginStroke(50, 50);
        d.endStroke();
        QVERIFY(d.layerImage(0).pixelColor(50, 50).red() > 128);
    }
    void lassoSelectionsFollowFreehandAndPolygonalContours()
    {
        Document d;
        QVERIFY(d.newDocument(36, 36, true));
        d.setColor(Qt::red);
        d.setTool("lasso");
        d.beginStroke(4, 4);
        d.continueStroke(31, 5);
        d.continueStroke(18, 31);
        d.endStroke();
        QCOMPARE(d.selectionShape(), 4);
        QVERIFY(d.hasSelection());
        QVERIFY(d.selectionPath().size() >= 3);
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(18, 12), QColor(Qt::red));
        QCOMPARE(d.composite().pixelColor(3, 31).alpha(), 0);

        d.deselect();
        d.setColor(Qt::blue);
        d.setTool("polygonalLasso");
        d.addPolygonLassoPoint(5, 5);
        d.addPolygonLassoPoint(30, 5);
        d.addPolygonLassoPoint(30, 30);
        QVERIFY(d.polygonLassoActive());
        QCOMPARE(d.selectionPath().size(), 3);
        d.removeLastPolygonLassoPoint();
        QCOMPARE(d.selectionPath().size(), 2);
        d.addPolygonLassoPoint(30, 30);
        d.addPolygonLassoPoint(5, 30);
        d.finishPolygonLasso();
        QVERIFY(!d.polygonLassoActive());
        QCOMPARE(d.selectionShape(), 5);
        QVERIFY(d.hasSelection());
        d.fillWithColor(true);
        QCOMPARE(d.composite().pixelColor(18, 18), QColor(Qt::blue));
        QCOMPARE(d.composite().pixelColor(2, 2).alpha(), 0);
    }
    void localRetouchToolsUseBrushCoverageAndRemainUndoable()
    {
        Document d;
        QVERIFY(d.newDocument(48, 48, true));
        d.setColor(QColor(128, 128, 128));
        d.fillWithColor(true);
        d.setBrushSize(18);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.setToolStrength(1);

        d.setTool("dodge");
        d.beginStroke(24, 24);
        d.endStroke();
        QVERIFY(d.composite().pixelColor(24, 24).red() > 128);
        d.undo();
        QCOMPARE(d.composite().pixelColor(24, 24).red(), 128);

        d.setTool("burn");
        d.beginStroke(24, 24);
        d.endStroke();
        QVERIFY(d.composite().pixelColor(24, 24).red() < 128);
        d.undo();

        d.setColor(Qt::red);
        d.fillWithColor(true);
        d.setSpongeSaturate(false);
        d.setTool("sponge");
        d.beginStroke(24, 24);
        d.endStroke();
        QVERIFY(d.composite().pixelColor(24, 24).green() > 0);

        d.undo();
        d.setColor(Qt::black);
        d.setTool("pencil");
        d.setBrushSize(8);
        d.beginStroke(24, 24);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(24, 24), QColor(Qt::black));
        const QColor untouched = d.composite().pixelColor(4, 4);
        d.setBrushSize(20);
        d.setTool("blur");
        d.beginStroke(24, 24);
        d.endStroke();
        QVERIFY(d.composite().pixelColor(27, 24).red() > 0);
        QCOMPARE(d.composite().pixelColor(4, 4), untouched);
        d.undo();
        QCOMPARE(d.composite().pixelColor(27, 24), QColor(Qt::black));
    }
    void retouchCoverageAndWritesStayRegional()
    {
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.setBrushSize(12);
        d.setBrushSmoothing(0);
        const auto original   = d.gpuLayerStack().layers.first().image;
        const auto heapBefore = d.memoryUsage()["tileHeapBytes"].toLongLong();
        for (const auto &tool : {"blur", "sharpen", "dodge", "burn", "sponge"}) {
            d.setTool(tool);
            d.beginStroke(100, 100);
            d.continueStroke(110, 110);
            const auto usage = d.memoryUsage();
            QVERIFY(usage["strokeCoverageTiles"].toInt() > 0);
            QVERIFY(usage["strokeCoverageBytes"].toLongLong() <= 256LL * 256 * 8);
            QVERIFY(usage["tileHeapBytes"].toLongLong() - heapBefore <= 256LL * 256 * 8);
            d.cancelStroke();
            QCOMPARE(d.gpuLayerStack().layers.first().image.regionKey({0, 0, 256, 256}),
                     original.regionKey({0, 0, 256, 256}));
            QCOMPARE(d.memoryUsage()["strokeCoverageBytes"].toLongLong(), qint64(0));
        }
        QCOMPARE(errors.size(), 0);
    }
    void retouchTileBoundariesKeepNativePixels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            QImage image(523, 531,
                         bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                    : QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    image.setPixelColor(x, y,
                                        QColor::fromRgba64((x * 197 + y * 31) % 65536,
                                                           (y * 173 + x * 17) % 65536,
                                                           (x * 113 + y * 227) % 65536,
                                                           20001 + (x * 67 + y * 13) % 45535));
            const auto url = QUrl::fromLocalFile(directory.filePath("retouch.png"));
            QVERIFY(image.save(url.toLocalFile()));
            for (const auto &tool : {"blur", "sharpen", "dodge", "burn", "sponge"}) {
                Document d;
                QVERIFY(d.openFile(url));
                const auto before = d.layerImage(0);
                d.setTool("select");
                d.beginStroke(246, 242);
                d.continueStroke(280, 277);
                d.endStroke();
                d.modifySelection("feather", 3);
                d.setTool(tool);
                d.setBrushSize(27);
                d.setBrushOpacity(.63);
                d.setBrushFlow(.47);
                d.setBrushSmoothing(0);
                d.setToolStrength(.81);
                d.beginStroke(253, 251);
                d.continueStroke(266, 263);
                d.endStroke();
                const auto after = d.layerImage(0);
                QCOMPARE(after.format(), before.format());
                QVERIFY(after != before);
                // The gesture crosses both tile axes with a feathered selection.
                // Pixels beyond its local brush envelope remain byte-identical.
                for (const QRect &outside : QRegion(before.rect()) - QRegion(235, 233, 50, 50))
                    QCOMPARE(after.copy(outside), before.copy(outside));
                qInfo() << "Retouch pixels" << bits << tool
                        << QCryptographicHash::hash(
                               QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                              after.sizeInBytes()),
                               QCryptographicHash::Sha256)
                               .toHex();
                d.undo();
                QCOMPARE(d.layerImage(0), before);
                d.redo();
                QCOMPARE(d.layerImage(0), after);
                d.beginStroke(511, 520, true);
                d.cancelStroke();
                QCOMPARE(d.layerImage(0), after);
            }
        }
    }
    void brushHardnessFlowOpacityAndSpacingFollowDabs()
    {
        Document soft;
        QVERIFY(soft.newDocument(64, 64, true));
        soft.setColor(Qt::black);
        soft.setBrushSize(20);
        soft.setBrushHardness(0);
        soft.beginStroke(32, 32);
        soft.endStroke();
        QVERIFY(soft.composite().pixelColor(32, 32).alpha() > 225);
        const int softEdge = soft.composite().pixelColor(40, 32).alpha();
        QVERIFY(softEdge > 0 && softEdge < 180);

        Document flow;
        QVERIFY(flow.newDocument(64, 64, true));
        flow.setColor(Qt::black);
        flow.setBrushSize(20);
        flow.setBrushFlow(.25);
        flow.beginStroke(32, 32);
        flow.endStroke();
        const int oneDab = flow.composite().pixelColor(32, 32).alpha();
        QVERIFY(oneDab >= 60 && oneDab <= 70);
        flow.undo();
        flow.setBrushSpacing(.01);
        flow.setBrushSmoothing(0);
        flow.beginStroke(30, 32);
        flow.continueStroke(34, 32);
        flow.endStroke();
        QVERIFY(flow.composite().pixelColor(32, 32).alpha() > oneDab);

        Document capped;
        QVERIFY(capped.newDocument(64, 64, true));
        capped.setColor(Qt::black);
        capped.setBrushSize(20);
        capped.setBrushOpacity(.5);
        capped.setBrushFlow(1);
        capped.setBrushSpacing(.01);
        capped.setBrushSmoothing(0);
        capped.beginStroke(30, 32);
        capped.continueStroke(34, 32);
        capped.endStroke();
        const int cappedAlpha = capped.composite().pixelColor(32, 32).alpha();
        QVERIFY(cappedAlpha >= 125 && cappedAlpha <= 130);

        Document spaced;
        QVERIFY(spaced.newDocument(64, 32, true));
        spaced.setColor(Qt::black);
        spaced.setBrushSize(10);
        spaced.setBrushSpacing(2);
        spaced.setBrushSmoothing(0);
        spaced.beginStroke(10, 16);
        spaced.continueStroke(50, 16);
        spaced.endStroke();
        QCOMPARE(spaced.composite().pixelColor(20, 16).alpha(), 0);
        QCOMPARE(spaced.composite().pixelColor(30, 16).alpha(), 255);

        Document mode;
        QVERIFY(mode.newDocument(32, 32));
        mode.setTool("fill");
        mode.setColor(Qt::green);
        mode.beginStroke(0, 0);
        mode.setTool("brush");
        mode.setColor(Qt::red);
        mode.setBrushSize(12);
        mode.setBrushBlend(3);
        mode.beginStroke(16, 16);
        mode.endStroke();
        const QColor multiplied = mode.composite().pixelColor(16, 16);
        QVERIFY(multiplied.red() < 5 && multiplied.green() < 5 && multiplied.blue() < 5);
    }
    void layerOpacityVisibilityAndOrder()
    {
        Document d;
        d.newDocument(16, 16);
        d.addLayer();
        d.setTool("fill");
        d.setColor(Qt::red);
        d.beginStroke(0, 0);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::red));
        d.setLayerOpacity(1, .5);
        const auto c = d.composite().pixelColor(8, 8);
        QCOMPARE(c.red(), 255);
        QVERIFY(qAbs(c.green() - 128) <= 1);
        d.setLayerVisible(1, false);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::white));
        d.setLayerVisible(1, true);
        d.moveLayer(-1);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::white));
        d.undo();
        QCOMPARE(d.activeLayer(), 1);
    }
    void altClickIsolationRestoresPreviousLayerVisibility()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16));
        d.addLayer();
        d.addLayer();
        d.setLayerVisible(1, false);
        d.toggleLayerIsolation(2);
        for (const QVariant &entry : d.layers()) {
            const QVariantMap layer = entry.toMap();
            QCOMPARE(layer.value("visible").toBool(), layer.value("layerIndex").toInt() == 2);
        }

        d.toggleLayerIsolation(2);
        for (const QVariant &entry : d.layers()) {
            const QVariantMap layer = entry.toMap();
            const int         index = layer.value("layerIndex").toInt();
            QCOMPARE(layer.value("visible").toBool(), index != 1);
        }
    }
    void clippingMasksRestrictRenderingAndPersist()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32, true));
        d.setColor(Qt::black);
        d.setBrushSize(12);
        d.beginStroke(8, 16);
        d.endStroke();
        QVERIFY(d.composite().pixelColor(8, 16).alpha() > 0);
        QCOMPARE(d.composite().pixelColor(28, 16).alpha(), 0);

        d.addLayer();
        d.setTool("fill");
        d.setColor(Qt::red);
        d.beginStroke(0, 0);
        QCOMPARE(d.composite().pixelColor(28, 16), QColor(Qt::red));

        d.setClippingMask(true);
        QVERIFY(d.layers().first().toMap().value("clippingMask").toBool());
        QCOMPARE(d.composite().pixelColor(8, 16), QColor(Qt::red));
        QCOMPARE(d.composite().pixelColor(28, 16).alpha(), 0);
        d.undo();
        QCOMPARE(d.composite().pixelColor(28, 16), QColor(Qt::red));
        d.redo();
        QCOMPARE(d.composite().pixelColor(28, 16).alpha(), 0);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QUrl url = QUrl::fromLocalFile(dir.filePath("clipping-mask.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        QVERIFY(loaded.layers().first().toMap().value("clippingMask").toBool());
        QCOMPARE(loaded.composite(), d.composite());
    }
    void clippedAdjustmentsOnlyReadTheirBase()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(40, 32, true, bits));
            d.setColor(Qt::blue);
            d.fillWithColor(true);
            d.addLayer();
            d.setColor(Qt::red);
            d.setBrushSize(12);
            d.setBrushHardness(1);
            const QPoint center(12, 16), outside(32, 16);
            d.beginStroke(center.x(), center.y());
            d.endStroke();
            d.setLayerOpacity(1, .5);
            const QImage before = d.composite();

            d.addAdjustmentLayer("invert");
            d.setClippingMask(true);
            QVERIFY(!d.gpuLayerStack().valid);
            const QRect  region(7, 9, 27, 14);
            const QImage regional = d.compositeRegion(region);
            const QImage result   = d.composite();
            QCOMPARE(regional, result.copy(region));
            QCOMPARE(result.pixelColor(outside), QColor(Qt::blue));
            const auto adjusted = result.pixelColor(center);
            QCOMPARE(adjusted.red(), 0);
            QVERIFY(qAbs(adjusted.green() - 128) <= 1);
            QCOMPARE(adjusted.blue(), 255);

            d.setLayerVisible(0, false);
            const auto isolated = d.composite().pixelColor(center);
            QCOMPARE(isolated.red(), 0);
            QCOMPARE(isolated.green(), 255);
            QCOMPARE(isolated.blue(), 255);
            QVERIFY(qAbs(isolated.alpha() - 128) <= 1);
            QCOMPARE(d.composite().pixelColor(outside).alpha(), 0);
            d.setLayerVisible(0, true);

            d.addAdjustmentLayer("invert");
            d.setClippingMask(true);
            QCOMPARE(d.composite(), before);
            d.setLayerVisible(3, false);
            QCOMPARE(d.composite(), result);
            d.setLayerVisible(1, false);
            QCOMPARE(d.composite().pixelColor(center), QColor(Qt::blue));

            d.setLayerVisible(1, true);
            d.setLayerOpacity(1, 1.);
            d.selectLayer(1);
            d.addLayerMask();
            d.setColor(QColor(128, 128, 128));
            d.fillWithColor(true);
            d.setEditingMask(false);
            const auto masked = d.composite().pixelColor(center);
            QCOMPARE(masked.red(), 0);
            QVERIFY(qAbs(masked.green() - 128) <= 1);
            QCOMPARE(masked.blue(), 255);
            QCOMPARE(d.composite().pixelColor(outside), QColor(Qt::blue));
        }
    }
    void integerAlphaMultiplicationMatchesScalarReference()
    {
        for (int channel = 0; channel < 256; ++channel) {
            const QRgb pixel = qRgba(channel, 255 - channel, (channel * 17) % 256, channel);
            for (int alpha = 0; alpha < 256; ++alpha) {
                const QRgb expected = qRgba(
                    qRound(qRed(pixel) * alpha / 255.), qRound(qGreen(pixel) * alpha / 255.),
                    qRound(qBlue(pixel) * alpha / 255.), qRound(qAlpha(pixel) * alpha / 255.));
                QCOMPARE(ImageUtils::multiplyAlpha8(pixel, alpha), expected);
            }
        }
    }
    void integerNativeAlphaMultiplicationMatchesScalarReference()
    {
        using P = ImageUtils::PixelAccess<QRgba64>;
        for (int channel = 0; channel < 65536; ++channel) {
            const auto pixel =
                QRgba64::fromRgba64(channel, 65535 - channel, (channel * 17) % 65536, channel);
            for (int alpha = 0; alpha < 256; ++alpha) {
                const auto expected =
                    P::rgba(P::red(pixel) * alpha / 255., P::green(pixel) * alpha / 255.,
                            P::blue(pixel) * alpha / 255., P::alpha(pixel) * alpha / 255.);
                const auto actual = ImageUtils::multiplyAlpha16(pixel, alpha);
                if (actual != expected) {
                    qInfo() << "native channel and coverage" << channel << alpha;
                    QCOMPARE(actual, expected);
                }
            }
        }
    }
    void alphaCoverageMatchesQtAcrossAllAlphaValues()
    {
        QImage original(256, 256, QImage::Format_RGBA64);
        for (int y = 0; y < 256; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(original.scanLine(y));
            for (int x = 0; x < 256; ++x)
                row[x] = QRgba64::fromRgba64(12345, 45678, 32768, ushort(y * 256 + x));
        }
        for (auto format :
             {QImage::Format_RGBA64, QImage::Format_RGBA64_Premultiplied, QImage::Format_ARGB32,
              QImage::Format_ARGB32_Premultiplied, QImage::Format_RGB32, QImage::Format_RGBA8888,
              QImage::Format_RGB888, QImage::Format_Grayscale8}) {
            const QImage source    = original.convertToFormat(format);
            const QImage reference = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            const auto   key       = source.cacheKey();
            for (qreal opacity : {-.5, 0., .003, .37, .63, 1., 2.}) {
                const QImage coverage = PhotoCrap::alphaCoverage(source, opacity);
                QCOMPARE(coverage.size(), source.size());
                QCOMPARE(coverage.format(), QImage::Format_Grayscale8);
                for (int y = 0; y < 256; ++y) {
                    const auto *row  = reinterpret_cast<const QRgb *>(reference.constScanLine(y));
                    const auto *mask = coverage.constScanLine(y);
                    for (int x = 0; x < 256; ++x)
                        QCOMPARE(int(mask[x]), qRound(qAlpha(row[x]) * qBound(0., opacity, 1.)));
                }
            }
            QCOMPARE(source.cacheKey(), key);
        }
        QVERIFY(PhotoCrap::alphaCoverage({}, 1.).isNull());
    }
    void clippingStacksReuseOnlyTheirCurrentBase()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(64, 32, true, bits));
            d.setTool("brush");
            d.setBrushSize(12);
            d.setBrushHardness(1);
            d.setColor(Qt::red);
            d.beginStroke(10, 16);
            d.endStroke();
            d.setLayerOpacity(0, .5);
            for (const QColor color : {QColor(Qt::green), QColor(Qt::blue)}) {
                d.addLayer();
                d.setColor(color);
                d.fillWithColor(true);
                d.setClippingMask(true);
            }
            const QColor first = d.composite().pixelColor(10, 16);
            QVERIFY(first.blue() > first.green());
            QCOMPARE(d.composite().pixelColor(48, 16).alpha(), 0);
            d.setLayerOpacity(0, .2);
            QVERIFY(d.composite().pixelColor(10, 16).alpha() < first.alpha());
            d.setLayerOpacity(0, .5);
            QCOMPARE(d.composite().pixelColor(10, 16), first);
            d.setLayerOpacity(0, 0);
            QCOMPARE(d.composite().pixelColor(10, 16).alpha(), 0);
            d.setLayerOpacity(0, .5);
            QCOMPARE(d.composite().pixelColor(10, 16), first);
            d.setLayerVisible(2, false);
            const QColor hiddenTop = d.composite().pixelColor(10, 16);
            QVERIFY(hiddenTop.green() > hiddenTop.blue());
            d.setLayerVisible(2, true);
            d.setLayerVisible(0, false);
            QCOMPARE(d.composite().pixelColor(10, 16).alpha(), 0);
            d.setLayerVisible(0, true);
            d.addLayer();
            d.setTool("brush");
            d.setColor(Qt::red);
            d.beginStroke(48, 16);
            d.endStroke();
            d.addLayer();
            d.setColor(Qt::yellow);
            d.fillWithColor(true);
            d.setClippingMask(true);
            const QImage result = d.composite();
            QCOMPARE(result.pixelColor(10, 16), first);
            const QColor right = result.pixelColor(48, 16);
            QVERIFY(right.red() > 200 && right.green() > 200 && right.blue() < 30);
            d.setLayerVisible(3, false);
            QCOMPARE(d.composite().pixelColor(48, 16).alpha(), 0);
            QCOMPARE(d.composite().pixelColor(10, 16), first);
        }
    }
    void zeroOpacityLayersPreservePixelsAndRegionalRendering()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(128, 96, true, bits));
            d.setColor(QColor::fromRgba64(17389, 42467, 61357, 23456));
            d.fillWithColor(true);
            const QImage base = d.composite();
            d.addLayer();
            d.setColor(Qt::blue);
            d.fillWithColor(true);
            d.setLayerOpacity(1, 0);
            for (int mode = 0; mode < 27; ++mode) {
                d.setLayerBlend(1, mode);
                QCOMPARE(d.composite(), base);
            }
            d.addAdjustmentLayer("mosaic");
            d.setLayerOpacity(2, 0);
            QCOMPARE(d.composite(), base);
            const auto before = d.composite().cacheKey();
            d.setActiveLayer(0);
            d.setTool("brush");
            d.setBrushSize(4);
            d.setColor(Qt::red);
            d.beginStroke(64, 48);
            d.endStroke();
            const QImage edited = d.composite();
            QVERIFY(edited != base);
            const QRect region = d.compositeUpdateRegion(before, edited.cacheKey());
            QVERIFY(!region.isEmpty());
            QVERIFY(region.width() < d.width() && region.height() < d.height());
            d.setLayerOpacity(2, 1);
            QVERIFY(d.composite() != edited);
            d.setLayerOpacity(2, 0);
            QCOMPARE(d.composite(), edited);
            d.setActiveLayer(2);
            d.setClippingMask(true);
            d.setLayerOpacity(2, 1);
            QCOMPARE(d.composite(), edited);
            d.setLayerVisible(1, false);
            QCOMPARE(d.composite(), edited);
        }
    }
    void compactBlackMasksSkipEffectsAndInvalidateWhenEnabled()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(128, 96, true, bits));
            d.setColor(Qt::blue);
            d.fillWithColor(true);
            d.addAdjustmentLayer("mosaic");
            d.addLayerMask(false);
            d.invertLayerMask(); // Adjustment layers already have a white mask.
            QCOMPARE(d.maskImage(1).pixelColor(0, 0), QColor(Qt::black));
            d.setEditingMask(false);
            const QImage before = d.composite();
            const auto   key    = before.cacheKey();
            d.setActiveLayer(0);
            d.setTool("brush");
            d.setColor(Qt::red);
            d.setBrushSize(4);
            d.beginStroke(64, 48);
            d.endStroke();
            const QImage edited = d.composite();
            QVERIFY(edited != before);
            const QRect region = d.compositeUpdateRegion(key, edited.cacheKey());
            QVERIFY(!region.isEmpty() && region.width() < d.width() &&
                    region.height() < d.height());
            d.setActiveLayer(1);
            d.setMaskEnabled(false);
            QVERIFY(d.composite() != edited);
            d.setMaskEnabled(true);
            QCOMPARE(d.composite(), edited);
            d.beginLayerPreview();
            d.previewLayerParameter("_maskDensity", 0);
            d.finishLayerPreview();
            QVERIFY(d.composite() != edited);
            d.beginLayerPreview();
            d.previewLayerParameter("_maskDensity", 100);
            d.finishLayerPreview();
            QCOMPARE(d.composite(), edited);
            // A clipped layer must not reuse coverage from the layer below
            // a fully hidden base.
            d.addLayer();
            d.setColor(Qt::yellow);
            d.fillWithColor(true);
            d.setClippingMask(true);
            QCOMPARE(d.composite(), edited);
        }
    }
    void multipleLayerSelectionCreatesPersistentPassThroughGroup()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Document d;
        QVERIFY(d.newDocument(24, 24));
        d.addLayer();
        d.addLayer();
        d.selectLayer(0);
        d.selectLayer(2, true);
        QCOMPARE(d.selectedLayerCount(), 2);
        QVERIFY(d.canGroupSelected());
        const QImage before = d.composite();

        d.groupSelectedLayers();
        QCOMPARE(d.layers().size(), 4);
        QCOMPARE(d.layers().first().toMap().value("kind").toString(), QString("group"));
        QVERIFY(d.canUngroupActive());
        QCOMPARE(d.composite(), before);
        const QString groupId = d.layers().first().toMap().value("groupId").toString();
        QVERIFY(!groupId.isEmpty());
        QCOMPARE(d.layers()[1].toMap().value("groupId").toString(), groupId);
        QCOMPARE(d.layers()[2].toMap().value("groupId").toString(), groupId);

        d.setLayerVisible(d.activeLayer(), false);
        QCOMPARE(d.composite().pixelColor(0, 0).alpha(), 0);
        d.undo();
        QCOMPARE(d.composite(), before);

        d.toggleGroupCollapsed(d.activeLayer());
        QCOMPARE(d.layers().size(), 2);
        QCOMPARE(d.layers().first().toMap().value("kind").toString(), QString("group"));
        const auto url = QUrl::fromLocalFile(dir.filePath("grouped.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        QCOMPARE(loaded.layers().first().toMap().value("kind").toString(), QString("group"));
        QCOMPARE(loaded.layers().size(), 2);
        QCOMPARE(loaded.composite(), before);
        loaded.toggleGroupCollapsed(loaded.activeLayer());
        QCOMPARE(loaded.layers().size(), 4);
        loaded.ungroupActiveLayers();
        QCOMPARE(loaded.layers().size(), 3);
        QVERIFY(!loaded.canUngroupActive());
        QCOMPARE(loaded.composite(), before);
    }
    void lockPreventsPixelChanges()
    {
        Document d;
        d.newDocument(32, 32);
        d.setLayerLocked(0, true);
        const QImage before  = d.composite();
        const int    history = d.historyIndex();
        d.beginStroke(10, 10);
        d.endStroke();
        d.applyFilter("invert");
        d.clearSelected();
        QCOMPARE(d.composite(), before);
        QCOMPARE(d.historyIndex(), history);
    }
    void cropFrameRatiosAndUndoPreservePixelsAndMasks()
    {
        Document d;
        d.newDocument(80, 60, true);
        d.setColor(QColor(40, 100, 220));
        d.fillWithColor(true);
        d.addLayerMask(true);
        const QImage original = d.composite();
        const int    history  = d.historyIndex();
        d.setTool("crop");
        d.setCropRatio(1);
        d.beginCropGesture(10, 10, 0);
        d.updateCropGesture(50, 30);
        d.endCropGesture();
        QVERIFY(d.hasCrop());
        QVERIFY(!d.hasSelection());
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.cropPoints()[2].toMap()["x"].toReal(), 50.);
        QCOMPARE(d.cropPoints()[2].toMap()["y"].toReal(), 50.);
        d.beginCropGesture(30, 30, 0);
        d.updateCropGesture(35, 35);
        d.endCropGesture();
        QCOMPARE(d.cropPoints()[0].toMap()["x"].toReal(), 15.);
        d.setCropOutputSize(QSize(20, 20));
        d.applyCrop();
        QVERIFY(d.cropBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.cropBusy(), 5000);
        QCOMPARE(d.width(), 20);
        QCOMPARE(d.height(), 20);
        QCOMPARE(d.composite().pixelColor(10, 10), original.pixelColor(35, 35));
        QVERIFY(d.layers().first().toMap()["hasMask"].toBool());
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.width(), 80);
        QCOMPARE(d.height(), 60);
        QCOMPARE(d.composite(), original);
        d.redo();
        QCOMPARE(d.width(), 20);
    }
    void perspectiveCropMapsAQuadAndRejectsCrossedCorners()
    {
        QTemporaryDir dir;
        QImage        image(80, 60, QImage::Format_ARGB32);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor(x * 3, y * 4, 0));
        QVERIFY(image.save(dir.filePath("perspective.png")));
        Document d;
        QVERIFY(d.openFile(QUrl::fromLocalFile(dir.filePath("perspective.png"))));
        d.setTool("perspectiveCrop");
        QCOMPARE(d.tool(), QString("perspectiveCrop"));
        d.beginStroke(10, 10);
        d.continueStroke(70, 50);
        d.endStroke();
        d.setCropCorner(0, 20, 10);
        d.setCropCorner(1, 60, 10);
        const QVariantList valid = d.cropPoints();
        d.setCropCorner(0, 80, 60);
        QCOMPARE(d.cropPoints(), valid);
        d.setCropCorner(0, std::numeric_limits<double>::quiet_NaN(), 5);
        QCOMPARE(d.cropPoints(), valid);
        d.setCropOutputSize(QSize(40, 30));
        const QImage before = d.composite();
        d.applyCrop();
        QTRY_VERIFY_WITH_TIMEOUT(!d.cropBusy(), 5000);
        QCOMPARE(d.width(), 40);
        QCOMPARE(d.height(), 30);
        const QImage cropped = d.composite();
        QVERIFY(qAbs(cropped.pixelColor(0, 0).red() - 60) <= 6);
        QVERIFY(qAbs(cropped.pixelColor(0, 0).green() - 40) <= 6);
        QVERIFY(qAbs(cropped.pixelColor(39, 29).red() - 210) <= 10);
        QVERIFY(qAbs(cropped.pixelColor(0, 29).red() - 30) <= 10);
        QVERIFY(qAbs(cropped.pixelColor(0, 29).green() - 200) <= 10);
        d.undo();
        QCOMPARE(d.composite(), before);
        d.resetCrop();
        d.cancelCrop();
        QVERIFY(!d.hasCrop());
    }
    void cropWorkerCannotReplaceANewerDocument()
    {
        Document d;
        d.newDocument(100, 80);
        d.setTool("perspectiveCrop");
        d.beginStroke(10, 10);
        d.continueStroke(90, 70);
        d.endStroke();
        d.applyCrop();
        d.newDocument(32, 24, true);
        QTRY_VERIFY_WITH_TIMEOUT(!d.cropBusy(), 5000);
        QCOMPARE(d.width(), 32);
        QCOMPARE(d.height(), 24);
        QCOMPARE(d.composite().pixelColor(10, 10).alpha(), 0);
        QCOMPARE(d.historyIndex(), 0);
    }
    void slicesAreMetadataWithCancelableGesturesDivisionAndExport()
    {
        QTemporaryDir dir;
        Document      d;
        d.newDocument(81, 61);
        const QImage original = d.composite();
        const int    revision = d.revision();
        d.setTool("slice");
        d.beginStroke(5, 5);
        d.continueStroke(46, 36);
        d.endStroke();
        QCOMPARE(d.slices().size(), 1);
        QCOMPARE(d.revision(), revision);
        QCOMPARE(d.composite(), original);
        d.setTool("sliceSelect");
        d.beginSliceGesture(20, 20, 0);
        d.updateSliceGesture(25, 25);
        d.endSliceGesture(true);
        QCOMPARE(d.slices().first().toMap()["x"].toInt(), 5);
        d.beginSliceGesture(20, 20, 0);
        d.updateSliceGesture(25, 25);
        d.endSliceGesture();
        QCOMPARE(d.slices().first().toMap()["x"].toInt(), 10);
        d.divideActiveSlice(2, 2);
        QCOMPARE(d.slices().size(), 4);
        int     area = 0;
        QRegion covered;
        for (const auto &value : d.slices()) {
            const auto  slice = value.toMap();
            const QRect rect(slice["x"].toInt(), slice["y"].toInt(), slice["width"].toInt(),
                             slice["height"].toInt());
            QVERIFY((covered & QRegion(rect)).isEmpty());
            covered += rect;
            area += rect.width() * rect.height();
        }
        QCOMPARE(area, 41 * 31);
        d.setSliceShowAuto(true);
        QVERIFY(d.slices().size() > 4);
        d.setSliceShowAuto(false);
        const auto project = QUrl::fromLocalFile(dir.filePath("sliced.pcr"));
        QVERIFY(d.saveProject(project));
        Document restored;
        QVERIFY(restored.openFile(project));
        QCOMPARE(restored.slices(), d.slices());
        d.exportSlices(QUrl::fromLocalFile(dir.path()));
        QTRY_VERIFY_WITH_TIMEOUT(!d.sliceBusy(), 5000);
        QImage exported(dir.filePath("tranche_01.png"));
        QCOMPARE(exported.size(), QSize(20, 15));
        QCOMPARE(exported.pixelColor(0, 0), QColor(Qt::white));
        d.exportSlices(QUrl::fromLocalFile(dir.path()));
        QTRY_VERIFY_WITH_TIMEOUT(!d.sliceBusy(), 5000);
        QVERIFY(QFile::exists(dir.filePath("tranche_01_1.png")));
        d.undo();
        QCOMPARE(d.slices().size(), 1);
        d.deleteActiveSlice();
        QCOMPARE(d.slices().size(), 0);
        d.undo();
        QCOMPARE(d.slices().size(), 1);
    }
    void selectionClipsPaintingAndCropping()
    {
        Document d;
        d.newDocument(32, 32, true);
        d.setTool("select");
        d.beginStroke(8, 8);
        d.continueStroke(15, 15);
        d.endStroke();
        QCOMPARE(d.selection(), QRect(8, 8, 8, 8));
        d.setTool("brush");
        d.setColor(Qt::green);
        d.setBrushSize(50);
        d.beginStroke(12, 12);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(0, 0).alpha(), 0);
        QCOMPARE(d.composite().pixelColor(12, 12), QColor(Qt::green));
        d.cropToSelection();
        QCOMPARE(d.width(), 8);
        QCOMPARE(d.height(), 8);
        QVERIFY(!d.hasSelection());
        d.undo();
        QCOMPARE(d.width(), 32);
        QCOMPARE(d.selection(), QRect(8, 8, 8, 8));
    }
    void repeatedProjectPlanesPreserveNativeSamples_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("asynchronous");
        for (int bits : {8, 16})
            for (bool async : {false, true})
                QTest::newRow(qPrintable(QString::number(bits) + (async ? "-async" : "-sync")))
                    << bits << async;
    }
    void repeatedProjectPlanesPreserveNativeSamples()
    {
        QFETCH(int, bits);
        QFETCH(bool, asynchronous);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(96, 64, true, bits));
        d.setColor(QColor::fromRgba64(23456, 34567, 45678, 50000));
        d.setBrushSize(20);
        d.beginStroke(30, 30);
        d.endStroke();
        d.addLayerMask();
        d.setColor(Qt::black);
        d.beginStroke(32, 32);
        d.endStroke();
        d.setEditingMask(false);
        d.setMaskEnabled(false);
        const auto source = d.layerImage(0);
        for (int i = 0; i < 4; ++i)
            d.duplicateLayer();
        d.setActiveLayer(0);
        d.addFrequencySeparation(7); // Sources reuse the pixel-layer payload.
        d.addLayer();
        d.duplicateLayer();             // Compact payloads are also repeatable.
        d.addAdjustmentLayer("invert"); // Null image field after cached data.
        const auto composite = d.composite();
        const auto path      = QUrl::fromLocalFile(directory.filePath("repeated.pcr"));
        d.setBackgroundEditThreshold(asynchronous ? 0 : -1);
        if (asynchronous) {
            QSignalSpy saved(&d, &Document::projectSaved);
            d.requestSaveProject(path);
            QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 10000);
        } else
            QVERIFY(d.saveProject(path));
        QFile file(path.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        ProjectReadIndex index;
        QVERIFY(index.read(file));
        QVERIFY(index.binary);
        QCOMPARE(index.layers.size(), d.layers().size());
        const auto format =
            bits == 16 ? QImage::Format_RGBA64_Premultiplied : QImage::Format_ARGB32_Premultiplied;
        for (int i = 0; i < index.layers.size(); ++i) {
            bool       valid = false;
            const auto layer = index.layer(i, valid);
            QVERIFY(valid);
            for (const QString &field :
                 {QStringLiteral("png"), QStringLiteral("mask"), QStringLiteral("source")}) {
                const auto payload = layer.payload(field);
                if (!payload.size)
                    continue;
                const bool compact =
                    field == "png" ? layer.metadata["compactPixels"].toBool()
                                   : field == "mask" && layer.metadata["compactMask"].toBool();
                const QSize size = compact ? QSize(1, 1) : QSize(d.width(), d.height());
                const auto  expected =
                    field == "png"    ? d.layerImage(i, compact ? QSize(1, 1) : QSize{})
                        : field == "mask" ? d.maskImage(i, compact ? QSize(1, 1) : QSize{})
                                          : source;
                QCOMPARE(
                    QImage(index.archive.plane(
                        payload.plane, size, field == "mask" ? QImage::Format_Grayscale8 : format)),
                    expected);
            }
        }
        Document loaded;
        QVERIFY(loaded.openFile(path));
        QCOMPARE(loaded.layers(), d.layers());
        QCOMPARE(loaded.composite(), composite);
        QVERIFY(!d.modified());
    }
    void largeRepeatedNativePlanesAreWrittenOnce()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage     noise(1536, 1536, QImage::Format_RGBA64_Premultiplied);
        quint32    random = 0x6a09e667;
        const auto next   = [&] {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            return random;
        };
        for (int y = 0; y < noise.height(); ++y)
            for (int x = 0; x < noise.width(); ++x)
                reinterpret_cast<QRgba64 *>(noise.scanLine(y))[x] =
                    QRgba64::fromRgba64(ushort(next()), ushort(next()), ushort(next()), 65535);
        const auto image = QUrl::fromLocalFile(directory.filePath("noise.png"));
        QVERIFY(noise.save(image.toLocalFile()));
        Document d;
        QVERIFY(d.openFile(image));
        const auto original = d.layerImage(0);
        d.duplicateLayer();
        d.duplicateLayer();
        const auto project = QUrl::fromLocalFile(directory.filePath("overflow.pcr"));
        QVERIFY(d.saveProject(project));
        QFile file(project.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        ProjectReadIndex index;
        QVERIFY(index.read(file));
        QVERIFY(index.binary);
        bool      valid   = false;
        const int payload = index.layer(0, valid).payload("png").plane;
        QVERIFY(valid);
        for (int i = 1; i < 3; ++i) {
            QCOMPARE(index.layer(i, valid).payload("png").plane, payload);
            QVERIFY(valid);
        }
        QVERIFY(QFileInfo(project.toLocalFile()).size() < original.sizeInBytes() + 512 * 1024);
        Document loaded;
        QVERIFY(loaded.openFile(project));
        for (int i = 0; i < 3; ++i)
            QCOMPARE(loaded.layerImage(i), original);
    }
    void repeatedPlaneSaveProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_REPEATED_SAVE_PROBE"))
            QSKIP("Set PHOTOCRAP_REPEATED_SAVE_PROBE=1 to measure repeated native payload saves.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        d.setBackgroundEditThreshold(-1);
        QVERIFY(d.newDocument(2048, 2048, false, 16));
        d.setTool("gradient");
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(0, 0);
        d.continueStroke(2048, 2048);
        d.endStroke();
        for (int i = 0; i < 9; ++i)
            d.duplicateLayer();
        const auto    before = d.memoryUsage()["tileHeapBytes"];
        const auto    url    = QUrl::fromLocalFile(directory.filePath("copies.pcr"));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(d.saveProject(url));
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(d.memoryUsage()["tileHeapBytes"], before);
        QFile file(url.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto layers = legacyProjectFixture(file)["layers"].toArray();
        QCOMPARE(layers.size(), 10);
        const auto payload = layers[0].toObject()["png"].toString();
        QVERIFY(payload.size() < 8 * 1024 * 1024);
        for (int i = 1; i < 10; ++i)
            QCOMPARE(layers[i].toObject()["png"].toString(), payload);
        qInfo() << "Repeated 4 MP / 16-bit save, ten layers, ns and cached payload size:" << elapsed
                << payload.size();
    }

    void largeExportsStreamWithoutMaterializingComposite()
    {
        QTemporaryDir directory;
        Document      d;
        QVERIFY(d.newDocument(2048, 2048, true, 16));
        d.setTool("pencil");
        d.setBrushSize(17);
        d.setColor(QColor::fromRgba64(17563, 27459, 48501, 33333));
        d.beginStroke(100, 100);
        d.endStroke();
        const auto sample  = d.gpuLayerStack().layers.first().image.region(QRect(100, 100, 1, 1));
        const auto history = d.history();
        QCOMPARE(d.memoryUsage()["compositeBytes"].toLongLong(), qint64(0));
        for (const QString &suffix : {QString("png"), QString("bmp")}) {
            const auto file = directory.filePath("stream." + suffix);
            QVERIFY(d.exportImage(QUrl::fromLocalFile(file)));
            QCOMPARE(d.memoryUsage()["compositeBytes"].toLongLong(), qint64(0));
            const QImage exported(file);
            QCOMPARE(exported.size(), QSize(2048, 2048));
            if (suffix == "png") {
                QCOMPARE(exported.depth(), 64);
                QCOMPARE(exported.pixelColor(100, 100).rgba64(), sample.pixelColor(0, 0).rgba64());
                QCOMPARE(exported.pixelColor(2047, 2047).alpha(), 0);
            } else {
                QImage white(1, 1, QImage::Format_RGB32);
                white.fill(Qt::white);
                QPainter painter(&white);
                painter.drawImage(0, 0, sample);
                painter.end();
                QCOMPARE(exported.pixelColor(100, 100), white.pixelColor(0, 0));
                QCOMPARE(exported.pixelColor(2047, 2047), QColor(Qt::white));
            }
            QCOMPARE(d.history(), history);
            QVERIFY(d.modified());
        }
    }

    void indexedProjectReadsKeepOneLayerAndValidateJson()
    {
        QJsonArray layers;
        for (int i = 0; i < 128; ++i)
            layers.append(QJsonObject{{"name", QString::fromUtf8("Texte é [ ] { } \\\" ")},
                                      {"png", QString(65536, 'A')},
                                      {"index", i}});
        const QJsonObject root{{"layers", layers},      {"width", 16},
                               {"height", 16},          {"version", 11},
                               {"format", "PhotoCrap"}, {"penPaths", QJsonArray{}}};
        QBuffer           device;
        device.setData(QJsonDocument(root).toJson());
        QVERIFY(device.open(QIODevice::ReadOnly));
        ProjectReadIndex index;
        QVERIFY(index.read(device));
        QCOMPARE(index.layers.size(), 128);
        QVERIFY(!index.metadata.contains("layers"));
        QCOMPARE(index.metadata.value("format").toString(), QString("PhotoCrap"));
        QVERIFY(index.largestRead <= 16 * 1024);
        for (int i : {0, 63, 127}) {
            bool valid = false;
            const auto layer = index.layer(i, valid);
            QVERIFY(valid);
            auto metadata = layers[i].toObject();
            metadata.remove("png");
            QCOMPARE(layer.metadata, metadata);
            ProjectPayloadDevice payload(device, layer.payload("png"), {});
            QCOMPARE(payload.readAll(), QByteArray(49152, '\0'));
            QVERIFY(!payload.failed());
        }
        QVERIFY(index.largestRead <= 16 * 1024);
        QVERIFY(!index.read(device, [] { return false; }));
        for (const QByteArray &bad :
             {QByteArray("{\"layers\":[{}],}"), QByteArray("{\"layers\":[{},]}"),
              QByteArray("{\"layers\":[{]}"), QByteArray("{\"layers\":[\"bad}"),
              QByteArray("{\"width\":falsex,\"layers\":[]}"), QByteArray("{} garbage")}) {
            device.close();
            device.setData(bad);
            QVERIFY(device.open(QIODevice::ReadOnly));
            QVERIFY(!index.read(device));
        }
        device.close();
        device.setData("{\"layers\":[{\"png\":}],\"width\":16}");
        QVERIFY(device.open(QIODevice::ReadOnly));
        QVERIFY(index.read(device));
        bool valid = true;
        index.layer(0, valid);
        QVERIFY(!valid);
        device.close();
        device.setData("{\"layers\":[0],\"layers\":[{\"png\":\"last\"}],\"width\":16}");
        QVERIFY(device.open(QIODevice::ReadOnly));
        QVERIFY(index.read(device));
        QCOMPARE(index.layers.size(), 1);
        const auto last = index.layer(0, valid);
        QVERIFY(valid);
        ProjectPayloadDevice payload(device, last.payload("png"), {});
        QCOMPARE(payload.readAll(), QByteArray::fromBase64("last"));
    }

    void indexedPayloadsDecodeEscapesAcrossBlocks()
    {
        const QByteArray original(16384, char(255));
        const auto       encoded = original.toBase64();
        auto             escaped = encoded;
        escaped.replace(16378, 1, "\\/"); // The first escape shifts this one to byte 16383.
        escaped.replace(0, 1, "\\u002f");
        QBuffer device;
        device.setData("{\"layers\":[{\"png\":\"AAAA\",\"p\\u006eg\":\"" + escaped +
                       "\",\"mask\":\"" + encoded + "AAAA\"}]}");
        QVERIFY(device.open(QIODevice::ReadOnly));
        ProjectReadIndex index;
        QVERIFY(index.read(device));
        bool       valid = false;
        const auto layer = index.layer(0, valid);
        QVERIFY(valid);
        ProjectPayloadDevice payload(device, layer.payload("png"), {});
        QCOMPARE(payload.readAll(), original);
        QVERIFY(!payload.failed());
        QVERIFY(payload.rewind());
        QCOMPARE(payload.read(19), original.first(19));
        ProjectPayloadDevice invalid(device, layer.payload("mask"), {});
        invalid.readAll();
        QVERIFY(invalid.failed());
        int reads = 0;
        ProjectPayloadDevice cancelled(device, layer.payload("png"), [&] { return ++reads < 2; });
        cancelled.readAll();
        QCOMPARE(reads, 2);
        QVERIFY(cancelled.failed());
        QVERIFY(index.largestRead <= 16 * 1024);
    }

    void streamedProjectPreservesNativePlanesAndEscapedMetadata()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(96, 64, true, bits));
            d.setColor(QColor::fromRgba64(23456, 34567, 45678, 50000));
            d.setBrushSize(20);
            d.setBrushHardness(1);
            d.beginStroke(30, 30);
            d.endStroke();
            d.addLayerMask();
            d.setEditingMask(true);
            d.setColor(Qt::black);
            d.beginStroke(32, 32);
            d.endStroke();
            d.setEditingMask(false);
            const QString name = QString::fromUtf8("Été \"中文\" \\ path\n👋");
            d.renameLayer(0, name);
            const auto pixels = d.layerImage(0), mask = d.maskImage(0);
            d.addLayer(); // A compact PNG followed by null adjustment pixels.
            d.addAdjustmentLayer("brightnessContrast");
            const auto path =
                QUrl::fromLocalFile(directory.filePath(QString::number(bits) + ".pcr"));
            QVERIFY(d.saveProject(path));
            QFile file(path.toLocalFile());
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto root = legacyProjectFixture(file);
            QVERIFY(!root.isEmpty());
            QCOMPARE(root["version"].toInt(), 9);
            QCOMPARE(root["channelBits"].toInt(), bits);
            const auto layers = root["layers"].toArray();
            QCOMPARE(layers.size(), 3);
            QCOMPARE(layers[0].toObject()["name"].toString(), name);
            QVERIFY(layers[1].toObject()["compactPixels"].toBool());
            QVERIFY(layers[2].toObject()["png"].toString().isEmpty());
            for (const auto &value : layers)
                for (const auto field : {"png", "mask", "source"}) {
                    const auto encoded = value.toObject()[field].toString();
                    if (encoded.isEmpty())
                        continue;
                    const auto bytes = QByteArray::fromBase64(
                        encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
                    QVERIFY(!bytes.isEmpty());
                    QVERIFY(!QImage::fromData(bytes, "PNG").isNull());
                }
            Document loaded;
            QVERIFY(loaded.openFile(path));
            QCOMPARE(loaded.layerImage(0), pixels);
            QCOMPARE(loaded.maskImage(0), mask);
            QCOMPARE(loaded.layers(), d.layers());
            QCOMPARE(loaded.channelBits(), bits);
        }
    }
    void projectRoundTripAndExport()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Document d;
        d.newDocument(24, 18, true);
        d.addLayer();
        d.setTool("fill");
        d.setColor(QColor(60, 140, 220, 180));
        d.beginStroke(0, 0);
        d.renameLayer(1, "Bleu");
        d.setLayerOpacity(1, .7);
        d.setLayerBlend(1, 2);
        d.setLayerLocked(1, true);
        auto url = QUrl::fromLocalFile(dir.filePath("test.pcr"));
        QVERIFY(d.saveProject(url));
        QVERIFY(!d.modified());
        const QImage expected = d.composite();
        Document     loaded;
        QVERIFY(loaded.openFile(url));
        QCOMPARE(loaded.composite(), expected);
        QCOMPARE(loaded.layers(), d.layers());
        QCOMPARE(loaded.activeLayer(), 1);
        QVERIFY(!loaded.modified());
        QVERIFY(loaded.exportImage(QUrl::fromLocalFile(dir.filePath("export.png"))));
        QCOMPARE(
            QImage(dir.filePath("export.png")).convertToFormat(QImage::Format_ARGB32_Premultiplied),
            expected);
        QVERIFY(loaded.exportImage(QUrl::fromLocalFile(dir.filePath("export.jpg"))));
        QVERIFY(!QImage(dir.filePath("export.jpg")).hasAlphaChannel());
        d.setLayerLocked(1, false);
        QVERIFY(d.modified());
        d.undo();
        QVERIFY(!d.modified());
    }
    void malformedProjectPreservesDocument()
    {
        QTemporaryDir dir;
        QFile         file(dir.filePath("broken.pcr"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{\"format\":\"PhotoCrap\",\"version\":1,\"width\":32,\"height\":32,\"layers\":["
                   "{\"png\":\"nonsense\"}]}");
        file.close();
        Document d;
        d.newDocument(8, 8);
        const QImage before = d.composite();
        QVERIFY(!d.openFile(QUrl::fromLocalFile(file.fileName())));
        QCOMPARE(d.composite(), before);
        QCOMPARE(d.width(), 8);
        QVERIFY(!d.newDocument(20000, 100));
        QCOMPARE(d.width(), 8);
        QVERIFY(!d.newDocument(-1, 100));
    }
    void creatingToolsOwnTheirLayers_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<int>("bits");
        for (const auto tool :
             {"text", "rectangle", "ellipse", "triangle", "polygon", "star", "line"})
            for (int bits : {8, 16})
                QTest::newRow(qPrintable(QString("%1-%2").arg(tool).arg(bits)))
                    << QString(tool) << bits;
    }
    void creatingToolsOwnTheirLayers()
    {
        QFETCH(QString, tool);
        QFETCH(int, bits);
        Document d;
        QVERIFY(d.newDocument(96, 80, true, bits));
        d.addAdjustmentLayer("brightnessContrast");
        d.setEditingMask(false);
        d.toggleMaskOnlyView(d.activeLayer());
        const auto base = d.layerImage(0), mask = d.maskImage(1);
        const auto history = d.historyIndex();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.setText("Abc");
        d.setTextSize(16);
        d.setColor(Qt::red);
        d.setShapeFillColor(Qt::red);
        d.setShapeStrokeColor(Qt::red);
        d.setTool(tool);
        d.beginStroke(10, 10);
        d.continueStroke(70, 60);
        d.endStroke();
        if (tool == "text") {
            d.setText("Abc");
            d.finishTextEdit();
        }
        QCOMPARE(errors.size(), 0);
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.activeLayer(), 2);
        QVERIFY(!d.editingMask());
        QCOMPARE(d.maskOnlyLayer(), -1);
        QCOMPARE(d.selectedLayerCount(), 1);
        QCOMPARE(d.layers().first().toMap().value("kind").toString(),
                 tool == "text" ? QString("text") : QString("pixel"));
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layerImage(0), base);
        QCOMPARE(d.maskImage(1), mask);
        const auto output = d.layerImage(2);
        QCOMPARE(ImageUtils::is16Bit(output), bits == 16);
        bool painted = false;
        for (int y = 0; y < output.height(); ++y)
            for (int x = 0; x < output.width(); ++x)
                painted |= output.pixelColor(x, y).alpha() > 0;
        QVERIFY(painted);
        d.undo();
        QCOMPARE(d.layers().size(), 2);
        QCOMPARE(d.activeLayer(), 1);
        QVERIFY(!d.editingMask());
        QCOMPARE(d.historyIndex(), history);
        d.redo();
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.layerImage(2), output);
    }
    void toolsPreferTheSelectedMask_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<int>("bits");
        for (const auto tool : {"brush",
                                "pencil",
                                "eraser",
                                "fill",
                                "gradient",
                                "rectangle",
                                "ellipse",
                                "triangle",
                                "polygon",
                                "star",
                                "line",
                                "text",
                                "cloneStamp",
                                "patternStamp",
                                "blur",
                                "sharpen",
                                "dodge",
                                "burn",
                                "smudge",
                                "mixerBrush",
                                "healing",
                                "spotHealing",
                                "historyBrush",
                                "artHistoryBrush",
                                "colorReplacement",
                                "magicEraser",
                                "move"})
            for (int bits : {8, 16})
                QTest::newRow(qPrintable(QString("%1-%2").arg(tool).arg(bits)))
                    << QString(tool) << bits;
    }
    void toolsPreferTheSelectedMask()
    {
        QFETCH(QString, tool);
        QFETCH(int, bits);
        Document d;
        QVERIFY(d.newDocument(160, 120, false, bits));
        d.addAdjustmentLayer("brightnessContrast");
        d.setEditingMask(true);
        d.setTool("pencil");
        d.setBrushSize(28);
        d.setColor(QColor(64, 64, 64));
        d.beginStroke(24, 60);
        d.endStroke();
        d.setHistoryBrushSource(d.historyIndex());
        d.setColor(Qt::white);
        d.beginStroke(24, 60);
        d.endStroke();
        d.setColor(QColor(128, 128, 128));
        d.setBrushSize(6);
        d.beginStroke(80, 60);
        d.endStroke();
        const auto before = d.maskImage(1), pixels = d.layerImage(0), adjustment = d.layerImage(1);
        const auto parameters = d.layers().first().toMap().value("parameters");
        const auto history    = d.historyIndex();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.setBrushSize(18);
        d.setColor(Qt::black);
        d.setSecondaryColor(Qt::black);
        d.setShapeFillColor(Qt::black);
        d.setShapeStrokeColor(Qt::black);
        d.setCloneSource(130, 60);
        d.setHealingSource(130, 60);
        d.setHealingMode(1);
        d.setProperty("gradientNewLayer", true);
        d.setProperty("gradientPreset", 2);
        d.setShapeNewLayer(true);
        d.setProperty("replacementMode", 3); // Luminosity has a meaningful grayscale effect.
        d.setTool(tool);
        d.beginStroke(tool == "historyBrush" || tool == "artHistoryBrush" ? 24 : 80, 60);
        d.continueStroke(115, 90);
        d.endStroke();
        if (tool == "text") {
            QVERIFY(d.textEditing());
            d.setText("Mask");
            d.moveTextBy(-50, -20);
            d.finishTextEdit();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!d.pixelEditBusy(), 10000);
        QCOMPARE(errors.size(), 0);
        QCOMPARE(d.layers().size(), 2);
        QCOMPARE(d.activeLayer(), 1);
        QVERIFY(d.editingMask());
        QCOMPARE(d.layerImage(0), pixels);
        QCOMPARE(d.layerImage(1), adjustment);
        QCOMPARE(d.layers().first().toMap().value("parameters"), parameters);
        const auto after = d.maskImage(1);
        QCOMPARE(after.format(), QImage::Format_Grayscale8);
        QVERIFY2(after != before, qPrintable(tool));
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.maskImage(1), before);
        d.redo();
        QCOMPARE(d.maskImage(1), after);
    }
    void maskRepairsAndPenShapesPreserveLayerContent_data()
    {
        QTest::addColumn<QString>("tool");
        for (const auto tool : {"remove", "patch", "contentAwareMove", "pen"})
            QTest::newRow(tool) << QString(tool);
    }
    void maskRepairsAndPenShapesPreserveLayerContent()
    {
        QFETCH(QString, tool);
        Document d;
        QVERIFY(d.newDocument(128, 96, false, 16));
        d.addLayerMask();
        d.setTool("pencil");
        d.setBrushSize(6);
        d.setColor(Qt::black);
        d.beginStroke(64, 48);
        d.endStroke();
        if (tool == "patch" || tool == "contentAwareMove") {
            d.setTool("select");
            d.beginStroke(60, 44);
            d.continueStroke(68, 52);
            d.endStroke();
        }
        const auto before = d.maskImage(0), pixels = d.layerImage(0);
        const auto history = d.historyIndex();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.setTool(tool);
        if (tool == "pen") {
            d.setPenMode("shape");
            d.beginStroke(20, 20);
            d.endStroke();
            d.beginStroke(80, 20);
            d.endStroke();
            d.beginStroke(80, 80);
            d.endStroke();
            d.closePenPath();
        } else {
            d.setBrushSize(12);
            d.setContentMoveMode(1);
            d.beginStroke(64, 48);
            d.continueStroke(tool == "remove" ? 65 : 100, 48);
            d.endStroke();
            if (tool == "remove")
                d.applyRemoval();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!d.pixelEditBusy(), 10000);
        QCOMPARE(errors.size(), 0);
        QCOMPARE(d.layers().size(), 1);
        QVERIFY(d.editingMask());
        QCOMPARE(d.layerImage(0), pixels);
        const auto after = d.maskImage(0);
        QVERIFY2(after != before, qPrintable(tool));
        QVERIFY(d.historyIndex() > history);
        const auto steps = d.historyIndex() - history;
        for (int i = 0; i < steps; ++i)
            d.undo();
        QCOMPARE(d.maskImage(0), before);
        for (int i = 0; i < steps; ++i)
            d.redo();
        QCOMPARE(d.maskImage(0), after);
    }
    void maskPenKeepsOtherEditsAndAllowsDeletingThePath()
    {
        Document d;
        QVERIFY(d.newDocument(100, 100, false));
        d.addLayerMask();
        d.setColor(Qt::black);
        d.setTool("pen");
        d.setPenMode("shape");
        d.beginStroke(20, 20);
        d.endStroke();
        d.beginStroke(70, 20);
        d.endStroke();
        d.beginStroke(70, 70);
        d.endStroke();
        d.closePenPath();
        d.fillMaskWithColor(QColor(128, 128, 128));
        d.beginPenGesture(20, 20, 6, true);
        d.updatePenGesture(10, 10);
        d.endPenGesture();
        QCOMPARE(d.maskImage(0).pixelColor(0, 99), QColor(128, 128, 128));
        const auto mask = d.maskImage(0);
        d.deletePenPath();
        QCOMPARE(d.activePenPath(), -1);
        QCOMPARE(d.maskImage(0), mask);
    }
    void switchingAwayFromAMaskCancelsPendingRepairs()
    {
        for (const auto tool : {"remove", "patch", "contentAwareMove"}) {
            Document d;
            QVERIFY(d.newDocument(128, 96, false));
            d.addLayerMask();
            d.setTool("pencil");
            d.setColor(Qt::black);
            d.setBrushSize(6);
            d.beginStroke(64, 48);
            d.endStroke();
            d.setTool("select");
            d.beginStroke(60, 44);
            d.continueStroke(68, 52);
            d.endStroke();
            const auto mask = d.maskImage(0), pixels = d.layerImage(0);
            const auto history = d.historyIndex();
            d.setTool(tool);
            d.beginStroke(64, 48);
            d.continueStroke(100, 48);
            d.endStroke();
            if (QString(tool) == "remove")
                d.applyRemoval();
            QVERIFY(d.pixelEditBusy());
            d.setEditingMask(false);
            QTest::qWait(30);
            QVERIFY(!d.pixelEditBusy());
            QCOMPARE(d.maskImage(0), mask);
            QCOMPARE(d.layerImage(0), pixels);
            QCOMPARE(d.historyIndex(), history);
        }
    }
    void colorOnlyToolsLeaveGrayMasksUnchanged()
    {
        for (const auto tool : {"redEye", "sponge"}) {
            Document d;
            QVERIFY(d.newDocument(64, 64, false, 16));
            d.addLayerMask();
            d.fillMaskWithColor(QColor(128, 128, 128));
            const auto mask = d.maskImage(0), pixels = d.layerImage(0);
            d.setTool(tool);
            d.setSpongeSaturate(true);
            d.beginStroke(20, 20);
            d.continueStroke(40, 40);
            d.endStroke();
            QCOMPARE(d.maskImage(0), mask);
            QCOMPARE(d.layerImage(0), pixels);
        }
    }
    void maskGradientPreservesSelectionOpacityAndCancellation()
    {
        Document d;
        QVERIFY(d.newDocument(100, 80, false, 16));
        d.addLayerMask();
        d.setTool("select");
        d.beginStroke(10, 10);
        d.continueStroke(80, 60);
        d.endStroke();
        d.modifySelection("feather", 3);
        d.setTool("gradient");
        d.setProperty("gradientNewLayer", true);
        d.setProperty("gradientPreset", 2);
        d.setBrushOpacity(.5);
        const auto before = d.maskImage(0), pixels = d.layerImage(0);
        d.beginStroke(20, 30);
        d.continueStroke(70, 30);
        QVERIFY(d.maskImage(0) != before);
        d.cancelStroke();
        QCOMPARE(d.maskImage(0), before);
        d.beginStroke(20, 30);
        d.continueStroke(70, 30);
        d.endStroke();
        const auto after = d.maskImage(0);
        QCOMPARE(after.pixelColor(0, 0), before.pixelColor(0, 0));
        QVERIFY(qAbs(after.pixelColor(20, 30).red() - 128) <= 2);
        QCOMPARE(d.layerImage(0), pixels);
        d.undo();
        QCOMPARE(d.maskImage(0), before);
    }
    void maskGradientDraftCommitsLastEndpointAtNativeResolution()
    {
        Document d;
        QVERIFY(d.newDocument(800, 640, false, 16));
        d.addLayerMask();
        d.setTool("gradient");
        d.setProperty("gradientPreset", 2);
        d.setPreviewSize(200, 160);
        const QImage original = d.maskImage(0);
        const int history = d.historyIndex();

        d.beginStroke(0, 100);
        d.continueStroke(200, 100);
        d.continueStroke(400, 100);
        QTRY_COMPARE(d.displayComposite().size(), QSize(200, 160));
        // In a white layer over transparency the composite alpha follows the mask.
        QTRY_VERIFY(qAbs(d.displayComposite().pixelColor(50, 25).alpha() - 128) < 4);
        d.toggleMaskOnlyView(0);
        QCOMPARE(d.displayComposite().size(), QSize(200, 160));
        QVERIFY(qAbs(d.displayComposite().pixelColor(50, 25).red() - 128) < 4);
        QCOMPARE(d.maskImage(0), original);

        d.continueStroke(600, 100);
        d.endStroke();
        QImage expected = original.copy();
        QLinearGradient ramp(0, 100, 600, 100);
        ramp.setColorAt(0, Qt::black);
        ramp.setColorAt(1, Qt::white);
        QPainter painter(&expected);
        painter.fillRect(expected.rect(), ramp);
        painter.end();
        QCOMPARE(d.maskImage(0), expected);
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QCOMPARE(d.maskImage(0), original);
        d.redo();
        QCOMPARE(d.maskImage(0), expected);

        d.beginStroke(400, 100);
        d.continueStroke(0, 100);
        d.cancelStroke();
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(d.maskImage(0), expected);
        QCOMPARE(d.displayComposite().size(), original.size());
        QCOMPARE(d.historyIndex(), history + 1);
    }
    void shapeLayerCancellationAndPixelMode()
    {
        Document d;
        QVERIFY(d.newDocument(64, 64, true));
        d.setLayerLocked(0, true);
        const auto before  = d.layerImage(0);
        const int  history = d.historyIndex();
        d.setTool("rectangle");
        d.beginStroke(4, 4);
        d.continueStroke(40, 40);
        QCOMPARE(d.layers().size(), 2);
        d.cancelStroke();
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.activeLayer(), 0);
        QCOMPARE(d.historyIndex(), history);
        QCOMPARE(d.layerImage(0), before);
        d.beginStroke(4, 4);
        d.endStroke(); // A click without a drag leaves no empty layer or undo step.
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.historyIndex(), history);
        d.setShapeNewLayer(false);
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.beginStroke(4, 4);
        d.continueStroke(40, 40);
        d.endStroke();
        QCOMPARE(errors.size(), 1);
        QCOMPARE(d.layers().size(), 1);
        d.setLayerLocked(0, false);
        d.beginStroke(4, 4);
        d.continueStroke(40, 40);
        d.endStroke();
        QCOMPARE(d.layers().size(), 1);
        QVERIFY(d.layerImage(0) != before);
        d.setTool("gradient"); // The existing classic raster gradient keeps its target.
        d.beginStroke(0, 0);
        d.continueStroke(50, 50);
        d.endStroke();
        QCOMPARE(d.layers().size(), 1);
    }
    void gradientOptionsControlRasterAndLayerCreation()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(128, 96, true, bits));
            d.setTool("gradient");
            QVERIFY(d.setProperty("gradientPreset", 2));
            QVERIFY(d.setProperty("gradientMethod", 1));
            QVERIFY(d.setProperty("gradientShape", 1));
            const auto drag = [&] {
                d.beginStroke(40.5, 40.5);
                QVERIFY(d.gradientDragging());
                d.continueStroke(80.5, 40.5);
                QCOMPARE(d.gradientEnd(), QPointF(80.5, 40.5));
                d.endStroke();
                QVERIFY(!d.gradientDragging());
            };
            drag();
            auto image = d.layerImage(0);
            QCOMPARE(image.depth(), bits * 4);
            QCOMPARE(image.pixelColor(40, 40), QColor(Qt::black));
            QCOMPARE(image.pixelColor(80, 40), QColor(Qt::white));
            QVERIFY(qAbs(image.pixelColor(60, 40).red() - 188) <= 1);
            d.undo();

            QVERIFY(d.setProperty("gradientMethod", 2));
            drag();
            image = d.layerImage(0);
            QVERIFY(qAbs(image.pixelColor(60, 40).red() - 99) <= 1);
            d.undo();

            QVERIFY(d.setProperty("gradientMethod", 0));
            QVERIFY(d.setProperty("gradientShape", 2));
            drag();
            image = d.layerImage(0);
            QVERIFY(qAbs(image.pixelColor(40, 20).red() - 64) <= 1);
            d.undo();

            QVERIFY(d.setProperty("gradientShape", 3));
            drag();
            image = d.layerImage(0);
            QCOMPARE(image.pixelColor(20, 40), image.pixelColor(60, 40));
            QVERIFY(qAbs(image.pixelColor(60, 40).red() - 128) <= 1);
            d.undo();

            QVERIFY(d.setProperty("gradientShape", 4));
            drag();
            QCOMPARE(d.layerImage(0).pixelColor(60, 60), QColor(Qt::white));
            d.undo();

            QVERIFY(d.setProperty("gradientShape", 1));
            QVERIFY(d.setProperty("gradientMethod", 2));
            QVERIFY(d.setProperty("gradientNewLayer", true));
            QVERIFY(d.setProperty("gradientReverse", true));
            QVERIFY(d.setProperty("gradientDither", true));
            drag();
            QCOMPARE(d.layers().size(), 2);
            QVERIFY(d.dynamicGradientActive());
            image = d.composite();
            QCOMPARE(image.pixelColor(40, 40), QColor(Qt::white));
            QCOMPARE(image.pixelColor(80, 40), QColor(Qt::black));
            QCOMPARE(d.layerImage(0).pixelColor(40, 40).alpha(), 0);
            QCOMPARE(d.dynamicGradientStops().size(), 2);
            d.addGradientStop(.5);
            QCOMPARE(d.dynamicGradientStops().size(), 3);
            d.setGradientStopColor(1, Qt::red);
            QCOMPARE(d.composite().pixelColor(60, 40).rgba(), QColor(Qt::red).rgba());
            QVERIFY(d.beginGradientHandle(-1));
            d.updateGradientHandle(100.5, 40.5);
            d.endStroke();
            QCOMPARE(d.gradientEnd(), QPointF(100.5, 40.5));
            QVERIFY(d.beginGradientHandle(1));
            d.updateGradientHandle(55.5, 40.5);
            d.cancelStroke();
            QCOMPARE(d.dynamicGradientStops()[1].toMap().value("position").toDouble(), .5);

            QTemporaryDir directory;
            const auto url = QUrl::fromLocalFile(directory.filePath("gradient.pcr"));
            QVERIFY(d.saveProject(url));
            Document reopened;
            QVERIFY(reopened.openFile(url));
            reopened.setTool("gradient");
            QVERIFY(reopened.dynamicGradientActive());
            QCOMPARE(reopened.gradientEnd(), d.gradientEnd());
            QCOMPARE(reopened.dynamicGradientStops(), d.dynamicGradientStops());
            QCOMPARE(reopened.composite(), d.composite());
            for (int i = 0; i < 4; ++i)
                d.undo();
            QCOMPARE(d.layers().size(), 1);
        }
    }
    void creatingLayerFinalizesPreviousPropertiesSession()
    {
        Document d;
        QVERIFY(d.newDocument(64, 64, true));
        d.addAdjustmentLayer("brightnessContrast");
        d.beginLayerPropertiesSession();
        d.previewLayerParameter("brightness", 30.);
        d.setTool("rectangle");
        d.beginStroke(5, 5);
        d.continueStroke(40, 40);
        d.endStroke();
        QCOMPARE(d.layers().size(), 3);
        const auto result = d.layerImage(2);
        d.cancelLayerPreview();
        d.cancelLayerPropertiesSession(); // Closing the old panel cannot discard the new drawing.
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.layerImage(2), result);
        d.undo();
        QCOMPARE(d.layers().size(), 2);
        QCOMPARE(
            d.layers().first().toMap().value("parameters").toMap().value("brightness").toDouble(),
            30.);
        d.undo();
        QCOMPARE(
            d.layers().first().toMap().value("parameters").toMap().value("brightness").toDouble(),
            0.);
    }
    void paintLayerFallbackRespectsMasksAndPreference()
    {
        for (const auto tool : {"brush", "pencil"}) {
            Document d;
            QVERIFY(d.newDocument(32, 32, true, 16));
            d.addAdjustmentLayer("brightnessContrast");
            d.setTool(tool);
            d.setColor(Qt::red);
            const int  history = d.historyIndex();
            QSignalSpy errors(&d, &Document::errorOccurred);
            d.beginStroke(10, 10);
            d.endStroke();
            QCOMPARE(errors.size(), 0);
            QCOMPARE(d.layers().size(), 3);
            QCOMPARE(d.layerImage(2).pixelColor(10, 10), QColor(Qt::red));
            QCOMPARE(d.historyIndex(), history + 1);
            d.beginStroke(20, 20);
            d.endStroke();
            QCOMPARE(d.layers().size(), 3); // Subsequent strokes use the new pixel layer.
            d.undo();
            d.undo();
            QCOMPARE(d.layers().size(), 2);
            d.setEditingMask(true);
            d.setColor(Qt::black);
            d.beginStroke(10, 10);
            d.endStroke();
            QCOMPARE(d.layers().size(), 2);
            QVERIFY(d.maskImage(1).pixelColor(10, 10).red() < 255);
            d.setEditingMask(false);
            d.setAutoCreatePaintLayer(false);
            d.beginStroke(10, 10);
            d.endStroke();
            QCOMPARE(errors.size(), 1);
            QCOMPARE(d.layers().size(), 2);
        }
    }
    void toolLayersFollowGroupPlacementAndCapacity()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32, true));
        d.addLayer();
        d.selectAllLayers();
        d.groupSelectedLayers();
        const int     group   = d.activeLayer();
        const QString groupId = d.layers().first().toMap().value("groupId").toString();
        d.toggleGroupCollapsed(group);
        QCOMPARE(d.layers().size(), 1);
        d.setTool("rectangle");
        d.beginStroke(2, 2);
        d.continueStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.activeLayer(), group);
        QCOMPARE(d.layers().size(), 4); // Creating content reveals a collapsed target folder.
        QCOMPARE(d.layers()[1].toMap().value("groupId").toString(), groupId);
        d.undo();
        d.setLayerLocked(group, true);
        d.beginStroke(2, 2);
        d.continueStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.activeLayer(), group + 1);
        QVERIFY(d.layers().first().toMap().value("groupId").toString().isEmpty());
        d.undo();
        QVERIFY(d.newDocument(8, 8, true));
        for (int i = 1; i < 512; ++i)
            d.addLayer();
        const int  history = d.historyIndex();
        QSignalSpy errors(&d, &Document::errorOccurred);
        d.beginStroke(1, 1);
        d.continueStroke(6, 6);
        d.endStroke();
        QCOMPARE(errors.size(), 1);
        QCOMPARE(d.layers().size(), 512);
        QCOMPARE(d.historyIndex(), history);
    }
    void shapeTileBordersKeepFillStrokeAndSelection()
    {
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (const auto &tool : {"rectangle", "ellipse", "triangle", "polygon", "star", "line"})
                for (int style = 0; style < 3; ++style) {
                    Document d;
                    QVERIFY(d.newDocument(523, 531, false, bits));
                    d.setShapeNewLayer(false);
                    d.setTool("ellipticalSelect");
                    d.beginStroke(235, 233);
                    d.continueStroke(293, 295);
                    d.endStroke();
                    d.modifySelection("feather", 2);
                    d.setTool(tool);
                    d.setShapeFillColor(QColor::fromRgba64(21984, 43210, 14321, 43000));
                    d.setShapeStrokeColor(QColor(30, 80, 220, 180));
                    d.setShapeStrokeWidth(style == 0 ? 14 : 3.5);
                    d.setShapeStrokeStyle(style);
                    d.setFilledShapes(style != 2);
                    d.setShapeCornerRadius(7);
                    d.setShapeAlignPixels(style != 1);
                    d.setShapeSides(7);
                    d.setShapeStarRatio(.2);
                    d.setBrushOpacity(.63);
                    const auto before  = d.layerImage(0);
                    const auto history = d.historyIndex();
                    d.beginStroke(246.25, 244.5);
                    d.continueStroke(280.75, 276.25);
                    d.continueStroke(270, 262);
                    d.continueStroke(280.75, 276.25);
                    d.endStroke();
                    const auto after = d.layerImage(0);
                    QVERIFY(after != before);
                    QCOMPARE(after.format(), before.format());
                    QCOMPARE(d.historyIndex(), history + 1);
                    pixels.addData(QByteArrayView(reinterpret_cast<const char *>(after.constBits()),
                                                  after.sizeInBytes()));
                    for (const QRect &outside : QRegion(after.rect()) - QRegion(200, 200, 130, 130))
                        QCOMPARE(after.copy(outside), before.copy(outside));
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(0), after);
                }
        qInfo() << "Shape pixels, thirty-six combinations" << pixels.result().toHex();
    }
    void regionalStarKeepsThickMiterJoins()
    {
        for (int bits : {8, 16})
            for (bool reverse : {false, true}) {
                Document d;
                QVERIFY(d.newDocument(301, 289, true, bits));
                d.setShapeNewLayer(false);
                d.setTool("star");
                d.setShapeSides(3);
                d.setShapeStarRatio(.05);
                d.setShapeStrokeWidth(40);
                d.setShapeStrokeColor(Qt::blue);
                d.setShapeFillColor(Qt::red);
                d.setShapeAlignPixels(false);
                const QPointF a      = reverse ? QPointF(200.4, 190.7) : QPointF(100.2, 90.3);
                const QPointF b      = reverse ? QPointF(100.2, 90.3) : QPointF(200.4, 190.7);
                const QRectF  bounds = QRectF(a, b).normalized();
                QPolygonF     star;
                for (int i = 0; i < 6; ++i) {
                    const qreal scale = i % 2 ? .05 : 1.;
                    const qreal angle = -M_PI_2 + i * M_PI / 3.;
                    star.append(bounds.center() +
                                QPointF(std::cos(angle) * bounds.width() * scale / 2.,
                                        std::sin(angle) * bounds.height() * scale / 2.));
                }
                QImage   expected = d.layerImage(0);
                QPainter painter(&expected);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(QPen(Qt::blue, 40, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
                painter.setBrush(Qt::red);
                painter.drawPolygon(star);
                painter.end();
                d.beginStroke(a.x(), a.y());
                d.continueStroke(b.x(), b.y());
                d.endStroke();
                QCOMPARE(d.layerImage(0), expected);
            }
    }
    void smallShapePreviewsKeepTwentyFourMegapixelPlanesCompact()
    {
        for (const auto &tool : {"rectangle", "ellipse", "triangle", "polygon", "star", "line"})
            for (bool newLayer : {false, true}) {
                Document d;
                QVERIFY(d.newDocument(6000, 4000, true, 16));
                d.setShapeNewLayer(newLayer);
                d.setTool(tool);
                d.setShapeFillColor(Qt::red);
                d.setShapeStrokeColor(Qt::blue);
                d.setShapeStrokeWidth(4);
                const auto bytes   = d.memoryUsage()["layerBytes"].toLongLong();
                const int  history = d.historyIndex();
                d.beginStroke(100, 100);
                d.continueStroke(140, 145);
                d.continueStroke(120, 125);
                QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= bytes + 256LL * 256 * 8);
                d.continueStroke(100, 100); // Returning to the anchor erases the preview.
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), bytes + (newLayer ? 8 : 0));
                d.endStroke();
                QCOMPARE(d.layers().size(), 1);
                QCOMPARE(d.historyIndex(), history);
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), bytes);
                d.beginStroke(100, 100);
                d.continueStroke(140, 145);
                d.cancelStroke();
                QCOMPARE(d.layers().size(), 1);
                QCOMPARE(d.historyIndex(), history);
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), bytes);
            }
    }
    void shrinkingShapePreviewInvalidatesItsPreviousFootprint()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(523, 531, true, bits));
            d.setShapeNewLayer(false);
            d.setTool("rectangle");
            d.setShapeFillColor(Qt::red);
            d.setShapeStrokeEnabled(false);
            const QImage before = d.composite();
            d.beginStroke(100, 100);
            d.continueStroke(490, 495);
            QVERIFY(d.composite().pixelColor(480, 480).alpha() > 0);
            d.continueStroke(140, 145);
            const QImage small = d.composite();
            QCOMPARE(small, d.layerImage(0));
            QCOMPARE(small.pixelColor(480, 480).alpha(), 0);
            QVERIFY(small.pixelColor(120, 120).alpha() > 0);
            d.continueStroke(100, 100);
            QCOMPARE(d.composite(), before);
            d.endStroke();
            QCOMPARE(d.historyIndex(), 0);
            d.beginStroke(100, 100);
            d.continueStroke(140, 145);
            QSignalSpy thumbnails(&d, &Document::thumbnailsChanged);
            d.endStroke();
            QCOMPARE(thumbnails.size(), 1);
            QCOMPARE(d.composite(), small);
            d.undo();
            QCOMPARE(d.composite(), before);
            d.redo();
            QCOMPARE(d.composite(), small);
        }
    }
    void fullGradientBandsMatchNativePainter()
    {
        for (int bits : {8, 16})
            for (bool transparent : {true, false})
                for (const QPointF end :
                     {QPointF(800.75, 1066.25), QPointF(17.3, 45.8), QPointF(256.25, 244.5)}) {
                    Document d;
                    QVERIFY(d.newDocument(1057, 1103, transparent, bits));
                    const QImage    before = d.layerImage(0);
                    const QPointF   start(256.25, 244.5);
                    const QColor    foreground(200, 40, 70, 180), background(20, 190, 150, 210);
                    QImage          expected = before.copy();
                    QLinearGradient gradient(start, end);
                    gradient.setColorAt(0, foreground);
                    gradient.setColorAt(1, background);
                    QPainter painter(&expected);
                    painter.setRenderHint(QPainter::Antialiasing);
                    painter.setOpacity(.63);
                    painter.fillRect(expected.rect(), gradient);
                    painter.end();
                    d.setTool("gradient");
                    d.setColor(foreground);
                    d.setSecondaryColor(background);
                    d.setBrushOpacity(.63);
                    d.beginStroke(start.x(), start.y());
                    d.continueStroke(end.x(), end.y());
                    QCOMPARE(d.layerImage(0), expected);
                    d.endStroke();
                    QCOMPARE(d.historyIndex(), 1);
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(0), expected);
                    d.beginStroke(10, 10);
                    d.continueStroke(1000, 1000);
                    d.cancelStroke();
                    QCOMPARE(d.layerImage(0), expected);
                    QCOMPARE(d.historyIndex(), 1);
                }
    }
    void selectedGradientMatchesFullImagePainter()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(523, 531, false, bits));
            d.setTool("ellipticalSelect");
            d.beginStroke(235, 233);
            d.continueStroke(293, 295);
            d.endStroke();
            d.modifySelection("feather", 2);
            const auto      before   = d.layerImage(0);
            QImage          expected = before.copy();
            const QColor    foreground(200, 40, 70, 180), background(20, 190, 150, 210);
            QLinearGradient gradient(QPointF(246.25, 244.5), QPointF(280.75, 276.25));
            gradient.setColorAt(0, foreground);
            gradient.setColorAt(1, background);
            QPainter painter(&expected);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setClipRegion(d.selectionRegion());
            painter.setOpacity(.63);
            painter.fillRect(expected.rect(), gradient);
            painter.end();
            SelectionCoverage::blend(expected, before, d.selectionMask(), expected.rect());
            d.setTool("gradient");
            d.setColor(foreground);
            d.setSecondaryColor(background);
            d.setBrushOpacity(.63);
            const auto history = d.historyIndex();
            d.beginStroke(246.25, 244.5);
            d.continueStroke(280.75, 276.25);
            d.endStroke();
            QCOMPARE(d.layerImage(0), expected);
            QCOMPARE(d.historyIndex(), history + 1);
            d.undo();
            QCOMPARE(d.layerImage(0), before);
            d.redo();
            QCOMPARE(d.layerImage(0), expected);
        }
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setTool("select");
        d.beginStroke(100, 100);
        d.continueStroke(132, 128);
        d.endStroke();
        d.setTool("gradient");
        d.setColor(Qt::red);
        d.beginStroke(100, 100);
        d.continueStroke(132, 128);
        QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= 256LL * 256 * 8);
        d.endStroke();
    }
    void shapePreviewIsSingleUndoOperation()
    {
        Document d;
        d.newDocument(64, 64, true);
        d.setTool("rectangle");
        d.setColor(Qt::blue);
        d.setBrushSize(2);
        d.beginStroke(5, 5);
        d.continueStroke(25, 25);
        d.continueStroke(45, 45);
        d.endStroke();
        QCOMPARE(d.historyIndex(), 1);
        QCOMPARE(d.composite().pixelColor(40, 40), QColor(Qt::blue));
        d.undo();
        QCOMPARE(d.composite().pixelColor(40, 40).alpha(), 0);
        d.redo();
        d.setTool("eraser");
        d.setBrushSize(10);
        d.beginStroke(20, 20);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(20, 20).alpha(), 0);
    }
    void rectangleUsesIndependentFillStrokeAndCorners()
    {
        Document d;
        d.newDocument(64, 64, true);
        d.setTool("rectangle");
        d.setShapeFillColor(Qt::red);
        d.setShapeStrokeColor(Qt::blue);
        d.setShapeStrokeWidth(4);
        d.setShapeCornerRadius(8);
        d.setShapeStrokeStyle(1);
        d.setShapeAlignPixels(true);
        d.beginStroke(8.2, 8.2);
        d.continueStroke(48.4, 48.4);
        d.endStroke();

        QCOMPARE(d.shapeFillColor(), QColor(Qt::red));
        QCOMPARE(d.shapeStrokeColor(), QColor(Qt::blue));
        QCOMPARE(d.shapeStrokeWidth(), 4.);
        QCOMPARE(d.shapeCornerRadius(), 8.);
        QCOMPARE(d.shapeStrokeStyle(), 1);
        QCOMPARE(d.composite().pixelColor(28, 28), QColor(Qt::red));
        QVERIFY(d.composite().pixelColor(8, 8).alpha() < 32);

        d.setFilledShapes(false);
        d.setShapeStrokeEnabled(false);
        d.beginStroke(12, 12);
        d.continueStroke(36, 36);
        d.endStroke();
        QVERIFY(!d.filledShapes());
        QVERIFY(!d.shapeStrokeEnabled());
    }
    void lineUsesShapeStrokeOptions()
    {
        Document d;
        d.newDocument(64, 64, true);
        d.setTool("line");
        d.setShapeStrokeEnabled(true);
        d.setShapeStrokeColor(Qt::green);
        d.setShapeStrokeWidth(3);
        d.setShapeStrokeStyle(0);
        d.setShapeAlignPixels(true);
        d.beginStroke(5.3, 24.3);
        d.continueStroke(54.4, 24.4);
        d.endStroke();

        const QColor center = d.composite().pixelColor(30, 24);
        QVERIFY(center.green() > 180);
        QVERIFY(center.red() < 80);
        QCOMPARE(d.historyIndex(), 1);
    }
    void bucketOptionsMatchIslandsAndPreserveNativeDepth()
    {
        using namespace PhotoCrap::Tools;
        for (auto format :
             {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA64_Premultiplied}) {
            QImage image(40, 12, format);
            image.fill(Qt::black);
            QPainter painter(&image);
            painter.fillRect(2, 2, 8, 8, QColor(100, 110, 120));
            painter.fillRect(22, 2, 8, 8, QColor(105, 115, 125));
            painter.end();
            PixelPlane       source(image);
            FloodFillOptions options;
            options.size          = image.size();
            options.overlayFormat = format;
            options.replacement   = Qt::red;
            options.tolerance     = 6;
            const auto local      = floodFill(source, {4, 4}, options);
            QVERIFY(local.valid);
            QCOMPARE(local.image.region(image.rect()).pixelColor(24, 4), image.pixelColor(24, 4));
            options.contiguous = false;
            const auto global  = floodFill(source, {4, 4}, options);
            QVERIFY(global.valid);
            QCOMPARE(global.filledPixels, qint64(128));
            QCOMPARE(global.image.region(image.rect()).pixelColor(24, 4), QColor(Qt::red));
            QCOMPARE(global.image.format(), format);
            QCOMPARE(global.image.region(image.rect()).pixelColor(15, 4), QColor(Qt::black));

            options.antialias = true;
            const auto smooth = floodFill(source, {4, 4}, options);
            QVERIFY(smooth.valid);
            const auto pixels = smooth.image.region(image.rect());
            QCOMPARE(pixels.pixelColor(4, 4), QColor(Qt::red));
            const auto edge = pixels.pixelColor(2, 2);
            QVERIFY(edge.red() > 100 && edge.red() < 255);
            QCOMPARE(pixels.pixelColor(1, 2), QColor(Qt::black));

            options.antialias   = false;
            options.selection   = QRegion(0, 0, 12, 12);
            const auto selected = floodFill(source, {4, 4}, options);
            QVERIFY(selected.valid);
            QCOMPARE(selected.filledPixels, qint64(64));
            QCOMPARE(selected.image.region(image.rect()).pixelColor(24, 4),
                     image.pixelColor(24, 4));

            options.selection  = {};
            options.contiguous = true;
            options.sample     = source;
            QImage blank(1, 1, format);
            blank.fill(Qt::transparent);
            const auto sampled = floodFill(PixelPlane(blank), {4, 4}, options);
            QVERIFY(sampled.valid);
            QCOMPARE(sampled.image.region(image.rect()).pixelColor(4, 4), QColor(Qt::red));
            QCOMPARE(sampled.image.region(image.rect()).pixelColor(24, 4).alpha(), 0);
        }
    }
    void bucketPatternsStayAlignedAcrossTilesAndBlendAtNativeDepth()
    {
        using namespace PhotoCrap::Tools;
        for (auto format :
             {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA64_Premultiplied}) {
            QImage source(600, 4, format);
            source.fill(Qt::white);
            QImage pattern(7, 1, format);
            pattern.fill(Qt::red);
            pattern.setPixelColor(0, 0, Qt::blue);
            FloodFillOptions options;
            options.size          = source.size();
            options.overlayFormat = format;
            options.replacement   = Qt::black;
            options.pattern       = pattern;
            options.selection     = QRegion(3, 0, 594, 4);
            const auto result     = floodFill(PixelPlane(source), {4, 2}, options);
            QVERIFY(result.valid);
            const auto pixels = result.image.region(source.rect());
            for (int x = 3; x < 597; ++x)
                QCOMPARE(pixels.pixelColor(x, 2), pattern.pixelColor(x % 7, 0));
            QCOMPARE(pixels.pixelColor(2, 2), QColor(Qt::white));
        }
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(20, 12, false, bits));
            d.setColor(QColor(128, 128, 128));
            d.fillWithColor(true);
            d.setTool("fill");
            d.setColor(Qt::red);
            d.setBrushOpacity(.5);
            d.setProperty("fillBlend", 3); // Multiply
            const auto before = d.layerImage(0);
            d.beginStroke(3, 3);
            const auto after = d.layerImage(0);
            QCOMPARE(after.format(), before.format());
            const auto color = after.pixelColor(3, 3);
            QVERIFY(qAbs(color.red() - 128) <= 1);
            QVERIFY(qAbs(color.green() - 64) <= 1);
            QVERIFY(qAbs(color.blue() - 64) <= 1);
            d.undo();
            QCOMPARE(d.layerImage(0), before);

            d.addLayerMask(true);
            const auto maskBefore = d.maskImage(0);
            d.setColor(Qt::black);
            d.beginStroke(3, 3);
            const auto maskAfter = d.maskImage(0);
            QCOMPARE(maskAfter.format(), maskBefore.format());
            QVERIFY(qAbs(maskAfter.pixelColor(3, 3).red() - 128) <= 1);
            d.undo();
            QCOMPARE(d.maskImage(0), maskBefore);
        }
    }
    void bucketSamplesVisibleLayersButPaintsOnlyTheActiveLayer()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(48, 24, false, bits));
            d.setTool("pencil");
            d.setBrushSize(4);
            d.setColor(Qt::black);
            d.beginStroke(24, 0);
            d.continueStroke(24, 24);
            d.endStroke();
            const auto base = d.layerImage(0);
            d.addLayer();
            d.setTool("fill");
            d.setColor(Qt::red);
            d.setProperty("fillSampleAllLayers", true);
            d.setProperty("fillContiguous", false);
            d.setProperty("fillTolerance", 0);
            d.beginStroke(2, 12);
            const auto overlay = d.layerImage(1);
            QCOMPARE(overlay.pixelColor(2, 12), QColor(Qt::red));
            QCOMPARE(overlay.pixelColor(44, 12), QColor(Qt::red));
            QCOMPARE(overlay.pixelColor(24, 12).alpha(), 0);
            QCOMPARE(d.layerImage(0), base);
            d.undo();
            QCOMPARE(d.layerImage(1).pixelColor(2, 12).alpha(), 0);
            d.redo();
            QCOMPARE(d.layerImage(1), overlay);
        }
    }
    void bucketFillCancelsDuringSparseTraversal()
    {
        QImage pixel(1, 1, QImage::Format_RGBA64_Premultiplied);
        pixel.fill(Qt::white);
        const PixelPlane                   source(pixel);
        const auto                         key = source.cacheKey();
        PhotoCrap::Tools::FloodFillOptions options;
        options.size          = {6000, 4000};
        options.replacement   = Qt::blue;
        options.overlayFormat = pixel.format();
        const auto cancelled  = std::make_shared<std::atomic_bool>(false);
        const auto progress   = std::make_shared<std::atomic_int>(-1);
        auto       future     = QtConcurrent::run([source, options, cancelled, progress] {
            return PhotoCrap::Tools::floodFill(source, {100, 100}, options, cancelled, progress);
        });
        const auto cleanup    = qScopeGuard([&] {
            cancelled->store(true);
            future.waitForFinished();
        });
        QTRY_VERIFY_WITH_TIMEOUT(progress->load() >= 1, 10000);
        QVERIFY(progress->load() < 50);
        cancelled->store(true);
        QTRY_VERIFY_WITH_TIMEOUT(future.isFinished(), 5000);
        const auto result = future.result();
        QVERIFY(result.cancelled);
        QVERIFY(!result.valid);
        QVERIFY(result.filledPixels > 0);
        QCOMPARE(source.cacheKey(), key);
        QCOMPARE(source.size(), QSize(1, 1));
    }
    void bucketFillInvalidatesOnlyItsComponentAndUpdatesThumbnails()
    {
        Document d;
        QVERIFY(d.newDocument(80, 60, false, 16));
        d.setColor(Qt::red);
        d.setBrushSize(16);
        d.setBrushHardness(1);
        d.beginStroke(30, 30);
        d.endStroke();
        const auto before = d.composite();
        d.setTool("fill");
        d.setColor(Qt::blue);
        QSignalSpy thumbs(&d, &Document::thumbnailsChanged), images(&d, &Document::imageChanged);
        d.beginStroke(30, 30);
        const auto after  = d.composite();
        const auto region = d.compositeUpdateRegion(before.cacheKey(), after.cacheKey());
        QVERIFY(!region.isEmpty());
        QVERIFY(region.width() < d.width());
        QVERIFY(region.height() < d.height());
        QCOMPARE(after.pixelColor(30, 30), QColor(Qt::blue));
        QCOMPARE(after.pixelColor(2, 2), before.pixelColor(2, 2));
        QCOMPARE(thumbs.size(), 1);
        QCOMPARE(images.size(), 1);
        d.undo();
        QCOMPARE(d.composite(), before);
    }
    void bucketFillAllocatesSparseCoverageAndKeepsMappedSource()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (auto format : {QImage::Format_ARGB32_Premultiplied,
                            QImage::Format_RGBA64_Premultiplied, QImage::Format_Grayscale8}) {
            QImage pixel(1, 1, format);
            pixel.fill(Qt::black);
            PixelPlane source(pixel);
            QImage     basin(32, 32, format);
            basin.fill(Qt::red);
            const QSize size(6000, 4000);
            QVERIFY(source.writeRegion({96, 96}, basin, size));
            ScratchImageCache cache({directory.path(), 8 * 1024 * 1024, 0});
            QVERIFY(source.offload(cache));
            QVERIFY(source.heapBlocks().isEmpty());
            const auto                         key = source.cacheKey();
            PhotoCrap::Tools::FloodFillOptions options;
            options.size          = size;
            options.replacement   = format == QImage::Format_Grayscale8 ? QColor(180, 180, 180)
                                                                        : QColor(40, 80, 210, 123);
            options.opacity       = .63;
            options.overlayFormat = format == QImage::Format_ARGB32_Premultiplied
                                        ? format
                                        : QImage::Format_RGBA64_Premultiplied;
            const auto result     = PhotoCrap::Tools::floodFill(source, {100, 100}, options);
            QVERIFY(result.valid);
            QCOMPARE(result.visitedTiles, 1);
            QCOMPARE(result.visitedBytes, qint64(256 * 256));
            QCOMPARE(result.filledPixels, qint64(32 * 32));
            QCOMPARE(result.region, QRect(96, 96, 32, 32));
            QVERIFY(result.image.cacheKey() != key);
            qint64 heap = 0;
            for (auto bytes : result.image.heapBlocks())
                heap += bytes;
            QVERIFY(heap <= qint64(256) * 256 * pixel.depth() / 8);
            QCOMPARE(source.cacheKey(), key);
            QVERIFY(source.heapBlocks().isEmpty());
            cache.clear();
            QCOMPARE(source.region({96, 96, 32, 32}), basin);
            QVERIFY(result.image.region({96, 96, 32, 32}) != basin);
            const auto cancelled = std::make_shared<std::atomic_bool>(true);
            QVERIFY(PhotoCrap::Tools::floodFill(source, {100, 100}, options, cancelled).cancelled);
            options.overlayFormat = QImage::Format_Grayscale8;
            QVERIFY(!PhotoCrap::Tools::floodFill(source, {100, 100}, options).valid);
        }
    }
    void bucketFillKeepsNativeAlphaAndSelectionComponents()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int bits : {8, 16}) {
            QImage image(523, 531,
                         bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                    : QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor(40, 60, 90, 230));
            {
                QPainter p(&image);
                p.fillRect(240, 240, 48, 48, Qt::black);
                p.fillRect(244, 244, 40, 40, QColor::fromRgba64(12345, 23456, 34567, 43000));
                p.setCompositionMode(QPainter::CompositionMode_Source);
                p.fillRect(320, 300, 16, 16, Qt::transparent);
            }
            const auto url = QUrl::fromLocalFile(directory.filePath("bucket.png"));
            QVERIFY(image.save(url.toLocalFile()));
            for (bool mask : {false, true})
                for (int selection = 0; selection < 4; ++selection) {
                    Document d;
                    QVERIFY(d.openFile(url));
                    if (mask) {
                        d.addLayerMask(false);
                        d.setTool("select");
                        d.beginStroke(244, 244);
                        d.continueStroke(283, 283);
                        d.endStroke();
                        d.setColor(Qt::white);
                        d.fillWithColor(true);
                        d.deselect();
                    }
                    if (selection == 1) {
                        d.setTool("ellipticalSelect");
                        d.beginStroke(245, 245);
                        d.continueStroke(275, 275);
                        d.endStroke();
                        d.modifySelection("feather", 3);
                    } else if (selection == 2) {
                        d.setTool("select");
                        d.beginStroke(246, 246);
                        d.continueStroke(256, 256);
                        d.endStroke();
                        d.setSelectionMode(1);
                        d.beginStroke(270, 270);
                        d.continueStroke(278, 278);
                        d.endStroke();
                    }
                    const auto before = mask ? d.maskImage(0) : d.layerImage(0);
                    d.setTool("fill");
                    d.setColor(QColor(200, 120, 40, 112));
                    d.setBrushOpacity(.63);
                    d.beginStroke(selection == 3 ? 326 : 250, selection == 3 ? 306 : 250);
                    const auto after = mask ? d.maskImage(0) : d.layerImage(0);
                    QVERIFY(after != before);
                    if (selection == 2)
                        QCOMPARE(after.pixelColor(274, 274), before.pixelColor(274, 274));
                    QCOMPARE(after.format(), before.format());
                    const QImage hashed =
                        mask ? after.convertToFormat(QImage::Format_ARGB32_Premultiplied) : after;
                    pixels.addData(QByteArrayView(
                        reinterpret_cast<const char *>(hashed.constBits()), hashed.sizeInBytes()));
                    d.undo();
                    QCOMPARE(mask ? d.maskImage(0) : d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(mask ? d.maskImage(0) : d.layerImage(0), after);
                }
        }
        qInfo() << "Bucket fill pixels, sixteen combinations" << pixels.result().toHex();
    }
    void fillIsContiguousAndHandlesPartialAlpha()
    {
        Document d;
        d.newDocument(24, 24);
        d.setColor(Qt::black);
        d.setBrushSize(2);
        d.beginStroke(12, 0);
        d.continueStroke(12, 24);
        d.endStroke();
        d.setTool("fill");
        d.setColor(Qt::red);
        d.setBrushOpacity(.5);
        d.beginStroke(0, 0);
        QVERIFY(d.composite().pixelColor(3, 3).green() < 200);
        QCOMPARE(d.composite().pixelColor(20, 3), QColor(Qt::white));
    }
    void transformsFiltersAndMerge()
    {
        Document d;
        d.newDocument(12, 8);
        d.addLayer();
        d.setTool("fill");
        d.setColor(Qt::red);
        d.beginStroke(0, 0);
        d.applyFilter("invert");
        QCOMPARE(d.composite().pixelColor(0, 0), QColor(Qt::cyan));
        d.applyFilter("grayscale");
        auto c = d.composite().pixelColor(0, 0);
        QCOMPARE(c.red(), c.green());
        d.applyFilter("blur", 2);
        d.applyFilter("sharpen");
        d.transformImage("rotateRight");
        QCOMPARE(d.width(), 8);
        QCOMPARE(d.height(), 12);
        d.resizeImage(20, 30);
        QCOMPARE(d.width(), 20);
        QCOMPARE(d.height(), 30);
        QImage before = d.composite();
        d.mergeDown();
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.composite(), before);
        d.undo();
        QCOMPARE(d.layers().size(), 2);
    }
    void sixteenBitBoxBlurMatchesScalarReference()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QSize size : {QSize(1, 13), QSize(17, 1), QSize(37, 29)}) {
            QImage source(size, QImage::Format_RGBA64_Premultiplied);
            source.setColorSpace(QColorSpace::SRgb);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    source.setPixelColor(
                        x, y,
                        QColor::fromRgba64(ushort((x * 4093 + y * 337) % 65536),
                                           ushort((x * 211 + y * 5147) % 65536),
                                           ushort((x * 3251 + y * 1789) % 65536),
                                           ushort((x * 613 + y * 1237 + 5000) % 65536)));
            const QString path =
                dir.filePath(QString("%1x%2.png").arg(size.width()).arg(size.height()));
            QVERIFY(source.save(path));
            for (int radius : {1, 7, 30}) {
                Document document;
                QVERIFY(document.openFile(QUrl::fromLocalFile(path)));
                const QImage original = document.layerImage(0);
                QCOMPARE(original.format(), QImage::Format_RGBA64_Premultiplied);
                const int window = radius * 2 + 1;
                auto      pass   = [&](const QImage &input, bool vertical) {
                    QImage output = ImageUtils::blank(size, QImage::Format_RGBA64_Premultiplied);
                    for (int y = 0; y < size.height(); ++y) {
                        auto *dst = reinterpret_cast<QRgba64 *>(output.scanLine(y));
                        for (int x = 0; x < size.width(); ++x) {
                            quint64 r = 0, g = 0, b = 0, a = 0;
                            for (int k = -radius; k <= radius; ++k) {
                                const int  sx = vertical ? x : qBound(0, x + k, size.width() - 1);
                                const int  sy = vertical ? qBound(0, y + k, size.height() - 1) : y;
                                const auto c =
                                    reinterpret_cast<const QRgba64 *>(input.constScanLine(sy))[sx];
                                r += c.red();
                                g += c.green();
                                b += c.blue();
                                a += c.alpha();
                            }
                            dst[x] =
                                QRgba64::fromRgba64(r / window, g / window, b / window, a / window);
                        }
                    }
                    return output;
                };
                const QImage expected = pass(pass(original, false), true);
                document.applyFilter("blur", radius);
                QCOMPARE(document.layerImage(0), expected);
            }
        }
    }
    void eightBitBoxBlurStaysWithinScalarRounding()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (const QSize size : {QSize(1, 13), QSize(17, 1), QSize(37, 29)}) {
            QImage source(size, QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    source.setPixelColor(
                        x, y, QColor((x * 37 + y * 17) % 256, (x * 13 + y * 53) % 256,
                                     (x * 71 + y * 29) % 256, (x * 19 + y * 41) % 256));
            const auto path = directory.filePath("blur.png");
            QVERIFY(source.save(path));
            for (const int radius : {1, 7, 30}) {
                Document document;
                QVERIFY(document.openFile(QUrl::fromLocalFile(path)));
                const auto original = document.layerImage(0);
                QCOMPARE(original.format(), QImage::Format_ARGB32_Premultiplied);
                document.applyFilter("blur", radius);
                const auto blurred = document.layerImage(0);
                QCOMPARE(blurred.format(), original.format());
                const int window = 2 * radius + 1;
                for (int y = 0; y < size.height(); ++y)
                    for (int x = 0; x < size.width(); ++x) {
                        int sums[4] = {};
                        for (int dy = -radius; dy <= radius; ++dy)
                            for (int dx = -radius; dx <= radius; ++dx) {
                                const auto *pixel = original.constScanLine(
                                    qBound(0, y + dy, size.height() - 1)) +
                                    4 * qBound(0, x + dx, size.width() - 1);
                                for (int channel = 0; channel < 4; ++channel)
                                    sums[channel] += pixel[channel];
                            }
                        const auto *actual = blurred.constScanLine(y) + 4 * x;
                        for (int channel = 0; channel < 4; ++channel)
                            QVERIFY2(
                                qAbs(int(actual[channel]) - sums[channel] / (window * window)) <= 1,
                                "Box blur differs from the scalar average by more than one level");
                    }
            }
        }
    }
    void gpuUniformMaskMetadataAvoidsRedundantPasses()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto url = QUrl::fromLocalFile(directory.filePath("masks.pcr"));
        for (int bits : {8, 16}) {
            Document original;
            QVERIFY(original.newDocument(83, 79, false, bits));
            original.addLayer();
            original.setColor(QColor(31, 61, 91));
            original.fillWithColor(true);
            original.setLayerOpacity(1, .6);
            original.addLayerMask();
            original.setEditingMask(false);
            QVERIFY(original.saveProject(url));
            QFile file(url.toLocalFile());
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto source = legacyProjectFixture(file);
            file.close();
            for (bool compact : {false, true})
                for (int value : {0, 127, 255})
                    for (int density : {0, 63, 100})
                        for (int feather : {0, 4}) {
                            QImage mask(compact ? QSize(1, 1) : QSize(83, 79),
                                        QImage::Format_Grayscale8);
                            mask.fill(value);
                            QByteArray bytes;
                            QBuffer    buffer(&bytes);
                            QVERIFY(buffer.open(QIODevice::WriteOnly));
                            QVERIFY(mask.save(&buffer, "PNG"));
                            auto root            = source;
                            auto layers          = root["layers"].toArray();
                            auto layer           = layers[1].toObject();
                            layer["mask"]        = QString::fromLatin1(bytes.toBase64());
                            layer["compactMask"] = compact;
                            layer["parameters"] =
                                QJsonObject{{"_maskDensity", density}, {"_maskFeather", feather}};
                            layers[1]      = layer;
                            root["layers"] = layers;
                            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
                            QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
                            file.close();
                            Document d;
                            QVERIFY(d.openFile(url));
                            const auto heap   = d.memoryUsage()["tileHeapBytes"];
                            const auto stack  = d.gpuLayerStack();
                            const bool empty  = value == 0 && density == 100;
                            const bool masked = value != 255 && density > 0;
                            QVERIFY(stack.valid);
                            {
                                int entries = 0;
                                for (const auto &entry : stack.layers)
                                    if (!entry.reset)
                                        ++entries;
                                QCOMPARE(entries, empty ? 1 : 2);
                                if (!empty)
                                    QCOMPARE(stack.layers.last().mask.isNull(), !masked);
                                QCOMPARE(stack.halo, 0);
                            }
                            QCOMPARE(d.memoryUsage()["tileHeapBytes"], heap);
                        }
        }
    }

    void opaqueUniformCoverDigest()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        const QSize        size(83, 79);
        const auto         encoded = [](const QImage &_image) {
            QByteArray bytes;
            QBuffer    buffer(&bytes);
            if (!buffer.open(QIODevice::WriteOnly) || !_image.save(&buffer, "PNG"))
                return QString{};
            return QString::fromLatin1(bytes.toBase64());
        };
        int cases = 0;
        for (int bits : {8, 16}) {
            const auto format = bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                           : QImage::Format_ARGB32_Premultiplied;
            QImage     source(size, format), overlay(1, 1, format);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    source.setPixelColor(
                        x, y, QColor((x * 7) % 256, (y * 11) % 256, ((x + y) * 13) % 256, 191));
            overlay.fill(QColor(213, 53, 113, 173));
            const auto png = encoded(source), top = encoded(overlay);
            QVERIFY(!png.isEmpty());
            QVERIFY(!top.isEmpty());
            for (bool compact : {false, true})
                for (const QString kind :
                     {QString("plain"), QString("white"), QString("zero"), QString("disabled"),
                      QString("opacity"), QString("alpha"), QString("blend"), QString("clipped"),
                      QString("gray"), QString("black"), QString("hidden"), QString("hiddenGroup"),
                      QString("visibleGroup"), QString("nonuniform")}) {
                    QImage cover(compact && kind != "nonuniform" ? QSize(1, 1) : size, format);
                    cover.fill(QColor::fromRgba64(12345, 45678, 23456,
                                                  kind == "alpha" ? (bits == 16 ? 65534 : 254 * 257)
                                                                  : 65535));
                    if (kind == "nonuniform")
                        cover.setPixelColor(17, 19, QColor(27, 61, 93));
                    const bool masked = kind == "white" || kind == "zero" || kind == "disabled" ||
                                        kind == "gray" || kind == "black";
                    QImage     mask(size, QImage::Format_Grayscale8);
                    mask.fill(kind == "white" ? 255 : kind == "gray" ? 127 : 0);
                    QJsonObject base{{"kind", "pixel"}, {"png", png}, {"opacity", 1}, {"blend", 0}};
                    QJsonObject frequency{
                        {"kind", "frequencyLow"},
                        {"source", png},
                        {"opacity", .65},
                        {"blend", 0},
                        {"parameters", QJsonObject{{"radius", 3}, {"pairId", "solo"}}}};
                    QJsonObject layer{
                        {"kind", "pixel"},
                        {"png", encoded(cover)},
                        {"compactPixels", cover.size() == QSize(1, 1)},
                        {"visible", kind != "hidden"},
                        {"opacity", kind == "opacity" ? .999999 : 1.},
                        {"blend", kind == "blend" ? 5 : 0},
                        {"clippingMask", kind == "clipped"},
                        {"maskEnabled", kind != "disabled"},
                        {"mask", masked ? encoded(mask) : QString{}},
                        {"compactMask", false},
                        {"parameters", QJsonObject{{"_maskDensity", kind == "zero" ? 0 : 100},
                                                   {"_maskFeather", 4}}}};
                    QJsonObject clipped{{"kind", "pixel"}, {"png", top}, {"compactPixels", true},
                                        {"opacity", .8},   {"blend", 0}, {"clippingMask", true}};
                    QJsonArray  layers{base, frequency, layer, clipped};
                    if (kind.endsWith("Group")) {
                        layer["groupId"]   = "cover-group";
                        clipped["groupId"] = "cover-group";
                        layers[2]          = layer;
                        layers[3]          = clipped;
                        layers.append(QJsonObject{{"kind", "group"},
                                                  {"groupId", "cover-group"},
                                                  {"visible", kind == "visibleGroup"},
                                                  {"opacity", 1},
                                                  {"blend", 0}});
                    }
                    QJsonObject root{{"format", "PhotoCrap"},   {"version", 9},
                                     {"width", size.width()},   {"height", size.height()},
                                     {"channelBits", bits},     {"layers", layers},
                                     {"penPaths", QJsonArray{}}};
                    const auto  url = QUrl::fromLocalFile(directory.filePath("opaque.pcr"));
                    QFile       file(url.toLocalFile());
                    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
                    QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
                    file.close();
                    Document d;
                    QVERIFY(d.openFile(url));
                    QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), qint64(0));
                    const auto gpu      = d.gpuLayerStack();
                    const bool eligible = kind == "plain" || kind == "white" || kind == "zero" ||
                                          kind == "disabled" || kind == "visibleGroup" ||
                                          kind == "nonuniform";
                    QCOMPARE(gpu.valid, eligible);
                    if (eligible) {
                        QCOMPARE(gpu.layers.size(), qsizetype(2));
                        QVERIFY(gpu.layers.last().clipped);
                        QVERIFY(gpu.layers.first().mask.isNull());
                        QCOMPARE(gpu.halo, 0);
                    }
                    const auto  before = d.historyIndex();
                    const QRect sample(13, 17, 27, 31);
                    const auto  region = d.compositeRegion(sample), full = d.composite();
                    QCOMPARE(region, full.copy(sample));
                    QCOMPARE(d.historyIndex(), before);
                    const bool covered = kind == "plain" || kind == "white" || kind == "zero" ||
                                         kind == "disabled" || kind == "visibleGroup" ||
                                         kind == "nonuniform";
                    const auto cache   = d.memoryUsage()["frequencyCacheBytes"].toLongLong();
                    if (covered)
                        QCOMPARE(cache, qint64(0));
                    else
                        QVERIFY2(cache > 0, qPrintable(kind));

                    for (int y = 0; y < full.height(); ++y)
                        hash.addData(
                            QByteArrayView(reinterpret_cast<const char *>(full.constScanLine(y)),
                                           full.width() * full.depth() / 8));
                    ++cases;
                }
        }
        QCOMPARE(cases, 56);
        QCOMPARE(
            hash.result().toHex(),
            filterReference("993ab1b5af16ca8702cc04efc780eafcacf5f56ec1ab01b36b0ec2171866dfe7",
                            "51188a22e3391e86a0f4e4ea476865574befde98674e9b2c739f9e9c8c7a2fa7",
                            "601542fc69cfe907d5c16e1d422b5a060504a0b32493329606893afa15ffc599",
                            "601542fc69cfe907d5c16e1d422b5a060504a0b32493329606893afa15ffc599",
                            "e79c878f9759fae8c974750761e6161d374e8f2a563df8f85fd63b74d9e33435"));
    }
    void opaqueUniformCoverProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_OPAQUE_COVER_PROBE"))
            QSKIP("Set PHOTOCRAP_OPAQUE_COVER_PROBE=1 for an opaque 24 MP cover.");
        Document d;
        d.setBackgroundEditThreshold(-1);
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setTool("gradient");
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(0, 0);
        d.continueStroke(6000, 4000);
        d.endStroke();
        d.addFrequencySeparation(8);
        d.setLayerOpacity(2, .75);
        d.addLayer();
        d.setColor(Qt::white);
        d.fillWithColor(true);
        QCOMPARE(d.layers().size(), 4);
        QCOMPARE(d.memoryUsage()["frequencyCacheBytes"].toLongLong(), qint64(0));
        const auto    before = d.historyIndex();
        QElapsedTimer timer;
        timer.start();
        const auto result  = d.composite();
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(result.pixelColor(200, 200), QColor(Qt::white));
        QCOMPARE(result.pixelColor(5700, 3700), QColor(Qt::white));
        QCOMPARE(d.historyIndex(), before);
        qInfo() << "24 MP / 16-bit, two frequency bands under an opaque cover, render ns:"
                << elapsed;
    }

    void uniformCompositeMetadataMatchesExpandedPlanes()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QSize size(67, 71);
        const auto  encoded = [](const QImage &_image) {
            QByteArray bytes;
            QBuffer    buffer(&bytes);
            if (!buffer.open(QIODevice::WriteOnly) || !_image.save(&buffer, "PNG"))
                return QString{};
            return QString::fromLatin1(bytes.toBase64());
        };
        const auto load = [&](Document &document, const QJsonObject &project) {
            QFile file(directory.filePath("uniform.pcr"));
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                file.write(QJsonDocument(project).toJson()) <= 0)
                return false;
            file.close();
            return document.openFile(QUrl::fromLocalFile(file.fileName()));
        };
        int cases = 0;
        for (int bits : {8, 16}) {
            const auto format = bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                           : QImage::Format_ARGB32_Premultiplied;
            QImage pixels(size, format), empty(size, format), base(1, 1, format), top(1, 1, format);
            empty.fill(Qt::transparent);
            // Exact native channels at both alpha values keep the PNG round
            // trip independent of the raster path used for each plane size.
            base.fill(QColor(255, 0, 255, 197));
            top.fill(QColor(0, 255, 0, 173));
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x)
                    pixels.setPixelColor(
                        x, y,
                        QColor::fromRgba64(ushort(x * 887), ushort(y * 811), ushort((x + y) * 431),
                                           ushort(20000 + (x * 97 + y * 163) % 40000)));
            const QString source = encoded(pixels), transparent = encoded(empty);
            const auto    expandedBase = encoded(base.scaled(size));
            const auto    expandedTop  = encoded(top.scaled(size));
            QVERIFY(!source.isEmpty());
            QVERIFY(!transparent.isEmpty());
            for (const QString kind : {QString("pixel"), QString("adjustment"),
                                       QString("frequencyLow"), QString("empty")})
                for (int mode = 0; mode < 6; ++mode)
                    for (bool clipped : {false, true}) {
                        const int value = mode == 2 ? 255 : mode == 4 ? 127 : 0;
                        QImage    mask(size, QImage::Format_Grayscale8);
                        mask.fill(value);
                        QJsonObject target{
                            {"kind", kind == "empty" ? QString("pixel") : kind},
                            {"png", kind == "empty" ? transparent : source},
                            {"compactPixels", false},
                            {"source", source},
                            {"mask", encoded(mask)},
                            {"compactMask", false},
                            {"maskEnabled", mode != 5},
                            {"clippingMask", clipped},
                            {"opacity", .65},
                            {"blend", mode % 3 == 0   ? 0
                                      : mode % 3 == 1 ? 1
                                                      : 5},
                            {"adjustmentType", "invert"},
                            {"parameters",
                             QJsonObject{
                                 {"radius", 3},
                                 {"pairId", "solo"},
                                 {"_maskDensity", mode == 3                ? 0
                                                  : mode == 2 || mode == 4 ? 63
                                                                           : 100},
                                 {"_maskFeather", mode == 1 || mode == 2 || mode == 3 ? 4 : 0}}}};
                        QJsonObject background{{"kind", "pixel"},
                                               {"png", encoded(base)},
                                               {"compactPixels", true},
                                               {"opacity", .75},
                                               {"blend", 0}};
                        QJsonObject overlay{
                            {"kind", "pixel"}, {"png", encoded(top)}, {"compactPixels", true},
                            {"opacity", .8},   {"blend", 0},          {"clippingMask", true}};
                        QJsonObject root{{"format", "PhotoCrap"},
                                         {"version", 9},
                                         {"width", size.width()},
                                         {"height", size.height()},
                                         {"channelBits", bits},
                                         {"layers", QJsonArray{background, target, overlay}},
                                         {"penPaths", QJsonArray{}}};
                        Document    d;
                        QVERIFY(load(d, root));
                        const auto   before = d.historyIndex();
                        const QRect  sample(13, 17, 23, 29);
                        const QImage region = d.compositeRegion(sample), full = d.composite();
                        QCOMPARE(region, full.copy(sample));
                        QCOMPARE(d.historyIndex(), before);
                        background["png"]           = expandedBase;
                        background["compactPixels"] = false;
                        overlay["png"]              = expandedTop;
                        overlay["compactPixels"]    = false;
                        root["layers"]              = QJsonArray{background, target, overlay};
                        Document expanded;
                        QVERIFY(load(expanded, root));
                        QVERIFY2(full == expanded.composite(),
                                 qPrintable(QString("%1-bit %2 mode %3, clipped=%4")
                                                .arg(bits)
                                                .arg(kind)
                                                .arg(mode)
                                                .arg(clipped)));
                        ++cases;
                    }
        }
        QCOMPARE(cases, 96);
    }
    void uniformCompositionKeepsLowNativeAlphaAndPaintedCoverage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QSize size(67, 71);
        for (int bits : {8, 16}) {
            const auto format = bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                           : QImage::Format_ARGB32_Premultiplied;
            for (int alpha : {1, 127, 128, 257, 65535}) {
                QImage image(size, format);
                image.fill(QColor::fromRgba64(65535, 32768, 0, alpha));
                const auto url = QUrl::fromLocalFile(directory.filePath("alpha.png"));
                QVERIFY(image.save(url.toLocalFile()));
                Document d;
                QVERIFY(d.openFile(url));
                const auto native = d.layerImage(0);
                QCOMPARE(native.format(), format);
                if (bits == 16)
                    QCOMPARE(reinterpret_cast<const QRgba64 *>(native.constScanLine(0))[0].alpha(),
                             ushort(alpha));
                if (bits == 16) {
                    const auto stack = d.gpuLayerStack();
                    QVERIFY(stack.valid);
                    QCOMPARE(stack.layers.size(), qsizetype(1));
                    QVERIFY(!stack.layers.first().reset);
                    QCOMPARE(stack.layers.first().image.region({0, 0, 1, 1}),
                             native.copy(0, 0, 1, 1));
                }
                // Compare the decoded native plane: PNG conversion and the
                // sRGB import tag are separate from compositor coverage.
                // A full-size alpha of 1/65535 must not be treated as zero.
                QCOMPARE(d.composite(), native);
            }
            Document d;
            QVERIFY(d.newDocument(size.width(), size.height(), false, bits));
            d.addLayerMask(false);
            d.setTool("pencil");
            d.setBrushSize(5);
            d.setColor(Qt::white);
            d.beginStroke(31.5, 35.5);
            d.endStroke();
            d.setEditingMask(false);
            const auto coverage = d.maskImage(0);
            QVERIFY(coverage.pixelColor(31, 35).red() > 0);
            QVERIFY(coverage.pixelColor(0, 0).red() == 0);
            QImage expected(size, format);
            expected.setColorSpace(QColorSpace::SRgb);
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width(); ++x) {
                    const int alpha = coverage.constScanLine(y)[x];
                    expected.setPixelColor(x, y, QColor(255, 255, 255, alpha));
                }
            QCOMPARE(d.compositeRegion(QRect(27, 31, 10, 10)),
                     expected.copy(QRect(27, 31, 10, 10)));
            QCOMPARE(d.composite(), expected);
        }
    }

    void logicalUniformCompositionProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_UNIFORM_COMPOSITE_PROBE"))
            QSKIP("Set PHOTOCRAP_UNIFORM_COMPOSITE_PROBE=1 for 24 MP uniform composition.");
        for (const QString kind :
             {QString("empty"), QString("black"), QString("white"), QString("zeroDensity")}) {
            Document d;
            d.setBackgroundEditThreshold(-1);
            QVERIFY(d.newDocument(6000, 4000, kind == "empty", 16));
            if (kind != "empty") {
                d.addLayerMask(kind == "white");
                // Keep a full-size native uniform mask rather than the compact
                // one-pixel form: this reproduces reopened/dynamic native plans.
                QImage expanded(d.width(), d.height(), QImage::Format_Grayscale8);
                expanded.fill(kind == "white" ? 255 : 0);
                QTemporaryDir directory;
                QVERIFY(directory.isValid());
                const auto url = QUrl::fromLocalFile(directory.filePath("uniform.pcr"));
                QVERIFY(d.saveProject(url));
                QFile file(url.toLocalFile());
                QVERIFY(file.open(QIODevice::ReadOnly));
                auto root = legacyProjectFixture(file);
                file.close();
                QByteArray png;
                QBuffer    buffer(&png);
                QVERIFY(buffer.open(QIODevice::WriteOnly));
                QVERIFY(expanded.save(&buffer, "PNG"));
                auto layers          = root["layers"].toArray();
                auto layer           = layers[0].toObject();
                layer["mask"]        = QString::fromLatin1(png.toBase64());
                layer["compactMask"] = false;
                layer["parameters"] = QJsonObject{{"_maskDensity", kind == "zeroDensity" ? 0 : 100},
                                                  {"_maskFeather", 7}};
                layers[0]           = layer;
                root["layers"]      = layers;
                QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
                QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
                file.close();
                QVERIFY(d.openFile(url));
            }
            for (int i = 1; i < 8; ++i)
                d.duplicateLayer();
            QCOMPARE(d.layers().size(), 8);
            const auto    history = d.historyIndex();
            QElapsedTimer timer;
            timer.start();
            const auto result  = d.composite();
            const auto elapsed = timer.nsecsElapsed();
            QCOMPARE(d.historyIndex(), history);
            QCOMPARE(result.pixelColor(200, 200),
                     QColor(kind == "empty" || kind == "black" ? Qt::transparent : Qt::white));
            qInfo() << "24 MP / 16-bit, eight native uniform layers, kind and render ns:" << kind
                    << elapsed;
        }
    }

    void maskedCompositionMatchesScalarReference()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16}) {
            for (QSize size : {QSize(23, 17), QSize(320, 240)}) {
                QImage input(size, bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                              : QImage::Format_ARGB32_Premultiplied);
                QImage mask(size, QImage::Format_Grayscale8);
                for (int y = 0; y < size.height(); ++y) {
                    for (int x = 0; x < size.width(); ++x) {
                        input.setPixelColor(
                            x, y,
                            QColor::fromRgba64(ushort((x * 347 + y * 199) % 65536),
                                               ushort((x * 101 + y * 887) % 65536),
                                               ushort((x * 271 + y * 463) % 65536),
                                               ushort((x * 119 + y * 313 + 5000) % 65536)));
                        mask.scanLine(y)[x] = uchar((x * 13 + y * 17) % 256);
                    }
                }
                const QString imagePath   = directory.filePath("mask-source.png");
                const QString projectPath = directory.filePath("masked.pcr");
                QVERIFY(input.save(imagePath));
                Document initial;
                QVERIFY(initial.openFile(QUrl::fromLocalFile(imagePath)));
                initial.addLayerMask();
                QVERIFY(initial.saveProject(QUrl::fromLocalFile(projectPath)));
                QFile file(projectPath);
                QVERIFY(file.open(QIODevice::ReadOnly));
                auto root = legacyProjectFixture(file);
                file.close();
                QByteArray encoded;
                QBuffer    buffer(&encoded);
                QVERIFY(buffer.open(QIODevice::WriteOnly));
                QVERIFY(mask.save(&buffer, "PNG"));
                auto layers          = root["layers"].toArray();
                auto layer           = layers[0].toObject();
                layer["mask"]        = QString::fromLatin1(encoded.toBase64());
                layer["compactMask"] = false;
                for (double density : {0., 1., 12.34567, 49.999, 50., 63., 99.999, 100., 120.}) {
                    auto parameters            = layer["parameters"].toObject();
                    parameters["_maskDensity"] = density;
                    layer["parameters"]        = parameters;
                    layers[0]                  = layer;
                    root["layers"]             = layers;
                    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
                    QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
                    file.close();
                    Document document;
                    QVERIFY(document.openFile(QUrl::fromLocalFile(projectPath)));
                    const QImage original  = document.layerImage(0);
                    QImage       reference = original.copy();
                    for (int y = 0; y < size.height(); ++y) {
                        for (int x = 0; x < size.width(); ++x) {
                            const double weight = qBound(0., density / 100., 1.);
                            double       a      = 255 - (255 - mask.constScanLine(y)[x]) * weight;
                            if (bits == 8) {
                                a           = qRound(a);
                                auto *pixel = reinterpret_cast<QRgb *>(reference.scanLine(y)) + x;
                                *pixel      = qRgba(qRound(qRed(*pixel) * a / 255),
                                                    qRound(qGreen(*pixel) * a / 255),
                                                    qRound(qBlue(*pixel) * a / 255),
                                                    qRound(qAlpha(*pixel) * a / 255));
                            } else {
                                auto *pixel =
                                    reinterpret_cast<QRgba64 *>(reference.scanLine(y)) + x;
                                const auto scale = [a](int channel) {
                                    return qRound((channel / 257. * a / 255.) * 257.);
                                };
                                *pixel = QRgba64::fromRgba64(
                                    scale(pixel->red()), scale(pixel->green()),
                                    scale(pixel->blue()), scale(pixel->alpha()));
                            }
                        }
                    }
                    QImage   expected = ImageUtils::blank(size, original.format());
                    QPainter painter(&expected);
                    painter.drawImage(0, 0, reference);
                    painter.end();
                    QCOMPARE(document.composite(), expected);
                    if (size.width() == 320 && (density == 63 || density == 100)) {
                        auto future = QtConcurrent::run([projectPath] {
                            Document worker;
                            return worker.openFile(QUrl::fromLocalFile(projectPath))
                                       ? QImage(worker.composite())
                                       : QImage{};
                        });
                        future.waitForFinished();
                        QCOMPARE(future.result(), expected);
                    }
                }
            }
        }
    }
    void layerMasksCanBePaintedAndToggled()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addLayerMask(false);
        QVERIFY(d.editingMask());
        QCOMPARE(d.composite().pixelColor(16, 16).alpha(), 0);
        d.invertLayerMask();
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
        d.setTool("brush");
        d.setBrushSize(8);
        d.beginStroke(16, 16);
        d.endStroke();
        QCOMPARE(d.maskImage(0).pixelColor(16, 16).red(), 0);
        QCOMPARE(d.composite().pixelColor(16, 16).alpha(), 0);
        d.beginLayerPreview();
        d.previewLayerParameter("_maskDensity", 0);
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
        d.cancelLayerPreview();
        QCOMPARE(d.composite().pixelColor(16, 16).alpha(), 0);
        d.setMaskEnabled(false);
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
        d.undo();
        QCOMPARE(d.composite().pixelColor(16, 16).alpha(), 0);
        d.undo();
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
    }
    void adjustmentLayersRenderAndPreviewAsOneEdit()
    {
        Document d;
        QVERIFY(d.newDocument(12, 12));
        d.addAdjustmentLayer("invert");
        QCOMPARE(d.layers().size(), 2);
        QVERIFY(!d.maskImage(1).isNull());
        QCOMPARE(d.composite().pixelColor(4, 4), QColor(Qt::black));
        d.undo();
        QCOMPARE(d.layers().size(), 1);

        d.addAdjustmentLayer("brightnessContrast");
        const int before = d.historyIndex();
        d.beginLayerPreview();
        d.previewLayerParameter("brightness", -20);
        d.previewLayerParameter("brightness", -40);
        QCOMPARE(d.historyIndex(), before);
        QVERIFY(d.composite().pixelColor(4, 4).red() < 200);
        d.finishLayerPreview("Luminosité");
        QCOMPARE(d.historyIndex(), before + 1);
        d.undo();
        QCOMPARE(d.composite().pixelColor(4, 4), QColor(Qt::white));
    }
    void layerPropertiesSessionCanCancelOrKeepSeveralEdits()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addAdjustmentLayer("brightnessContrast");
        const int historyBefore = d.historyIndex();

        d.beginLayerPropertiesSession();
        d.beginLayerPreview();
        d.previewLayerParameter("brightness", -60);
        d.finishLayerPreview("Luminosité");
        QVERIFY(d.composite().pixelColor(4, 4).red() < 150);
        d.cancelLayerPropertiesSession();
        QCOMPARE(d.composite().pixelColor(4, 4), QColor(Qt::white));
        QCOMPARE(d.historyIndex(), historyBefore);

        d.beginLayerPropertiesSession();
        d.beginLayerPreview();
        d.previewLayerParameter("brightness", -30);
        d.finishLayerPreview("Luminosité");
        d.acceptLayerPropertiesSession();
        QVERIFY(d.composite().pixelColor(4, 4).red() < 220);
        QCOMPARE(d.historyIndex(), historyBefore + 1);
    }
    void sharedAdjustmentResetRestoresDefaultsAndIsUndoable()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addAdjustmentLayer("light");
        d.beginLayerPreview();
        d.previewLayerParameter("exposure", -2.);
        d.finishLayerPreview("Exposition");
        QVERIFY(d.composite().pixelColor(4, 4).red() < 100);

        d.resetAdjustmentLayer();
        const QVariantMap parameters = d.layers().first().toMap().value("parameters").toMap();
        QCOMPARE(parameters.value("exposure").toDouble(), 0.);
        QCOMPARE(parameters.value("contrast").toInt(), 0);
        QCOMPARE(parameters.value("_maskDensity").toDouble(), 100.);
        QCOMPARE(d.composite().pixelColor(4, 4), QColor(Qt::white));

        d.undo();
        QVERIFY(d.composite().pixelColor(4, 4).red() < 100);
    }
    void everyAdjustmentTypeProducesAComposite()
    {
        const QStringList types = {
            "light",      "color",       "solidColor",   "brightnessContrast", "levels",
            "curves",     "exposure",    "vibrance",     "hueSaturation",      "colorBalance",
            "blackWhite", "photoFilter", "channelMixer", "colorLookup",        "invert",
            "posterize",  "threshold",   "gradientMap",  "selectiveColor",     "gaussianBlur",
            "motionBlur", "boxBlur",     "unsharpMask",  "highPass",           "mosaic",
            "noise"};
        Document d;
        QVERIFY(d.newDocument(4, 4));
        for (const auto &type : types) {
            const int count = d.layers().size();
            d.addAdjustmentLayer(type);
            QCOMPARE(d.layers().size(), count + 1);
            QVERIFY(!d.composite().isNull());
            d.undo();
        }
    }
    void colorLookupProvidesNamedStylesAndAdjustableStrength()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16, true));
        const QColor sourceColor("#5276a4");
        d.setColor(sourceColor);
        d.setTool("fill");
        d.beginStroke(8, 8);
        d.endStroke();
        const QImage source = d.composite();

        d.addAdjustmentLayer("colorLookup");
        const QVariantMap parameters = d.layers().first().toMap().value("parameters").toMap();
        QCOMPARE(d.layers().first().toMap().value("name").toString(),
                 QString("Style colorimétrique (LUT)"));
        QCOMPARE(parameters.value("strength").toInt(), 100);
        QVERIFY(!parameters.value("preserveLuminosity").toBool());
        QVERIFY(d.composite() != source);

        d.beginLayerPreview();
        d.previewLayerParameter("strength", 0);
        QCOMPARE(d.composite(), source);
        d.previewLayerParameter("preset", 4);
        d.previewLayerParameter("strength", 100);
        const QImage tealAndOrange = d.composite();
        QVERIFY(tealAndOrange != source);
        d.finishLayerPreview("Modifier le style colorimétrique");
        QCOMPARE(d.layers().first().toMap().value("parameters").toMap().value("preset").toInt(), 4);
    }
    void selectiveColorTargetsNineFamiliesIndependently()
    {
        QImage source(2, 1, QImage::Format_ARGB32_Premultiplied);
        source.setPixelColor(0, 0, QColor(190, 52, 38));
        source.setPixelColor(1, 0, QColor(38, 72, 190));
        QVariantMap  parameters = PhotoCrap::Filters::defaultSelectiveColorParameters();
        const QImage unchanged  = PhotoCrap::Filters::applySelectiveColor(source, parameters);
        QCOMPARE(unchanged.pixelColor(0, 0), source.pixelColor(0, 0));
        QCOMPARE(unchanged.pixelColor(1, 0), source.pixelColor(1, 0));

        parameters["relative"]    = false;
        parameters["redsCyanRed"] = -60;
        const QImage adjusted     = PhotoCrap::Filters::applySelectiveColor(source, parameters);
        QVERIFY(adjusted.pixelColor(0, 0).red() < source.pixelColor(0, 0).red());
        QCOMPARE(adjusted.pixelColor(1, 0), source.pixelColor(1, 0));

        Document d;
        QVERIFY(d.newDocument(8, 8));
        d.addAdjustmentLayer("selectiveColor");
        const QVariantMap layerParameters = d.layers().first().toMap().value("parameters").toMap();
        QVERIFY(layerParameters.value("relative").toBool());
        QCOMPARE(layerParameters.value("magentasBlack").toInt(), 0);
        QCOMPARE(layerParameters.value("neutralsYellowBlue").toInt(), 0);
        QCOMPARE(layerParameters.value("whitesCyanRed").toInt(), 0);
    }
    void posterizeUsesTheRequestedNumberOfLevels()
    {
        QImage source(3, 1, QImage::Format_ARGB32_Premultiplied);
        source.setPixelColor(0, 0, QColor(0, 85, 170));
        source.setPixelColor(1, 0, QColor(42, 128, 230));
        source.setPixelColor(2, 0, QColor(255, 255, 255));

        const QImage result =
            PhotoCrap::Filters::applyPosterize(source, QVariantMap{{"levels", 4}});
        QCOMPARE(result.pixelColor(0, 0), QColor(0, 85, 170));
        QCOMPARE(result.pixelColor(1, 0), QColor(0, 170, 255));
        QCOMPARE(result.pixelColor(2, 0), QColor(255, 255, 255));
    }
    void thresholdSeparatesDarkAndLightTones()
    {
        QImage source(3, 1, QImage::Format_ARGB32_Premultiplied);
        source.setPixelColor(0, 0, QColor(30, 30, 30));
        source.setPixelColor(1, 0, QColor(127, 127, 127));
        source.setPixelColor(2, 0, QColor(220, 220, 220));

        const QImage result =
            PhotoCrap::Filters::applyThreshold(source, QVariantMap{{"level", 128}});
        QCOMPARE(result.pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(result.pixelColor(1, 0), QColor(Qt::black));
        QCOMPARE(result.pixelColor(2, 0), QColor(Qt::white));
    }
    void curvesAndLevelsUseDedicatedParametersAndHistogram()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        const QVariantList histogram = d.histogram();
        QCOMPARE(histogram.size(), 256);
        QCOMPARE(histogram.at(255).toDouble(), 1.);
        QCOMPARE(histogram.at(0).toDouble(), 0.);

        d.addAdjustmentLayer("curves");
        d.beginLayerPreview();
        d.previewLayerParameter("points", QVariantList{QVariantMap{{"x", 0}, {"y", 0}},
                                                       QVariantMap{{"x", 255}, {"y", 0}}});
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::black));
        d.cancelLayerPreview();
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
        d.undo();

        d.addAdjustmentLayer("levels");
        d.beginLayerPreview();
        d.previewLayerParameter("outputWhite", 96);
        const QColor limited = d.composite().pixelColor(16, 16);
        QVERIFY(limited.red() >= 95 && limited.red() <= 97);
        d.cancelLayerPreview();
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::white));
    }
    void colorHistogramSeparatesRgbChannels()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.setColor(Qt::red);
        d.setTool("fill");
        d.beginStroke(16, 16);
        d.endStroke();
        const QVariantMap  histogram = d.colorHistogram();
        const QVariantList red       = histogram.value("red").toList();
        const QVariantList green     = histogram.value("green").toList();
        const QVariantList blue      = histogram.value("blue").toList();
        const QVariantList luminance = histogram.value("luminance").toList();
        QCOMPARE(red.size(), 256);
        QCOMPARE(green.size(), 256);
        QCOMPARE(blue.size(), 256);
        QCOMPARE(luminance.size(), 256);
        QCOMPARE(red.at(255).toDouble(), 1.);
        QCOMPARE(green.at(0).toDouble(), 1.);
        QCOMPARE(blue.at(0).toDouble(), 1.);
        QVERIFY(luminance.at(54).toDouble() > 0.9);
    }
    void displayChannelsAreNonDestructive()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16));
        d.setColor(QColor(20, 100, 220));
        d.setTool("fill");
        d.beginStroke(8, 8);
        d.endStroke();
        const QImage composite = d.composite();

        d.setDisplayChannel(1);
        QCOMPARE(d.displayComposite().pixelColor(8, 8), QColor(20, 20, 20));
        d.setDisplayChannel(2);
        QCOMPARE(d.displayComposite().pixelColor(8, 8), QColor(100, 100, 100));
        d.setDisplayChannel(3);
        QCOMPARE(d.displayComposite().pixelColor(8, 8), QColor(220, 220, 220));
        QCOMPARE(d.composite(), composite);
        QCOMPARE(d.historyIndex(), 1);
        d.setDisplayChannel(0);
        QCOMPARE(d.displayComposite().pixelColor(8, 8), QColor(20, 100, 220));
    }
    void masksCanBeViewedAndFilledWithShortcutsWithoutChangingColors()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16));
        d.addLayerMask(false);
        d.setColor(QColor("#cc6633"));
        d.setSecondaryColor(QColor("#336699"));

        d.fillWithColor(false);
        const int backgroundGray = qGray(QColor("#336699").rgb());
        QCOMPARE(d.maskImage(0).pixelColor(8, 8).red(), backgroundGray);

        d.fillMaskWithColor(QColor("#90c030"));
        const int selectedGray = qGray(QColor("#90c030").rgb());
        QCOMPARE(d.maskImage(0).pixelColor(8, 8).red(), selectedGray);
        QCOMPARE(d.color(), QColor("#cc6633"));
        QCOMPARE(d.secondaryColor(), QColor("#336699"));

        d.fillMaskWithColor(Qt::black);
        d.setColor(Qt::white);
        d.setTool("brush");
        d.setBrushSize(6);
        d.beginStroke(8, 8);
        d.endStroke();
        QCOMPARE(d.maskImage(0).pixelColor(8, 8).red(), 255);

        const QImage composite = d.composite();
        d.toggleMaskOnlyView(0);
        QCOMPARE(d.maskOnlyLayer(), 0);
        QCOMPARE(d.displayComposite().pixelColor(8, 8), QColor(Qt::white));
        QCOMPARE(d.displayComposite().pixelColor(1, 1), QColor(Qt::black));
        QCOMPARE(d.composite(), composite);
        d.toggleMaskOnlyView(0);
        QCOMPARE(d.maskOnlyLayer(), -1);
        QCOMPARE(d.displayComposite(), composite);
    }
    void layerMasksCanBeCopiedOntoAnotherLayerWithUndo()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16, true));
        d.addLayerMask(false);
        d.setColor(Qt::white);
        d.setTool("brush");
        d.setBrushSize(6);
        d.beginStroke(8, 8);
        d.endStroke();
        const QImage sourceMask = d.maskImage(0);

        d.addLayer();
        QCOMPARE(d.activeLayer(), 1);
        d.copyLayerMask(0, 1);
        QCOMPARE(d.maskImage(1), sourceMask);
        QVERIFY(d.editingMask());
        QCOMPARE(d.history().last(), QString("Copier le masque de fusion"));

        d.setColor(Qt::black);
        d.beginStroke(8, 8);
        d.endStroke();
        QVERIFY(d.maskImage(1) != d.maskImage(0));
        d.undo();
        QCOMPARE(d.maskImage(1), sourceMask);
        d.undo();
        QVERIFY(d.maskImage(1).isNull());
    }
    void curveEyedroppersSampleColorsAndNeutralizeGray()
    {
        Document d;
        QVERIFY(d.newDocument(16, 16));
        const QColor cast(72, 128, 184);
        d.setColor(cast);
        d.setTool("fill");
        d.beginStroke(8, 8);
        d.endStroke();
        d.addAdjustmentLayer("curves");

        QCOMPARE(d.sampleCompositeColor(8, 8), cast);
        QCOMPARE(d.sampleCurvePoint("gray", 8, 8), cast);
        const QColor neutral = d.composite().pixelColor(8, 8);
        QVERIFY(qAbs(neutral.red() - neutral.green()) <= 1);
        QVERIFY(qAbs(neutral.green() - neutral.blue()) <= 1);
        d.undo();

        QCOMPARE(d.sampleCurvePoint("black", 8, 8), cast);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::black));
        d.undo();

        QCOMPARE(d.sampleCurvePoint("white", 8, 8), cast);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::white));
        d.resetCurveAdjustment();
        QCOMPARE(d.composite().pixelColor(8, 8), cast);
        d.undo();
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::white));
    }
    void pointAdjustmentPreviewsRemainInteractiveAtUhd()
    {
        Document d;
        QVERIFY(d.newDocument(3840, 2160));
        d.addAdjustmentLayer("blackWhite");
        d.beginLayerPreview();
        QElapsedTimer timer;
        timer.start();
        d.previewLayerParameter("reds", 65);
        const QImage first               = d.composite();
        const qint64 elapsedMilliseconds = timer.elapsed();
        QVERIFY(!first.isNull());
        QVERIFY2(
            elapsedMilliseconds < 2000,
            qPrintable(QString("UHD black-and-white preview took %1 ms").arg(elapsedMilliseconds)));
        d.cancelLayerPreview();
        d.undo();

        d.addAdjustmentLayer("brightnessContrast");
        d.beginLayerPreview();
        timer.restart();
        d.previewLayerParameter("brightness", 25);
        const QImage second                        = d.composite();
        const qint64 brightnessElapsedMilliseconds = timer.elapsed();
        QVERIFY(!second.isNull());
        QVERIFY2(brightnessElapsedMilliseconds < 2000,
                 qPrintable(QString("UHD brightness/contrast preview took %1 ms")
                                .arg(brightnessElapsedMilliseconds)));
        d.cancelLayerPreview();
    }
    void blackWhiteUsesSixColorFamiliesAutoAndTint()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.setColor(QColor(220, 80, 35));
        d.setTool("fill");
        d.beginStroke(16, 16);
        d.endStroke();
        d.addAdjustmentLayer("blackWhite");

        const QVariantMap parameters = d.layers().first().toMap().value("parameters").toMap();
        QCOMPARE(parameters.value("reds").toInt(), 40);
        QCOMPARE(parameters.value("yellows").toInt(), 60);
        QCOMPARE(parameters.value("greens").toInt(), 40);
        QCOMPARE(parameters.value("cyans").toInt(), 60);
        QCOMPARE(parameters.value("blues").toInt(), 20);
        QCOMPARE(parameters.value("magentas").toInt(), 80);
        QVERIFY(!parameters.value("tintEnabled").toBool());

        const QVariantList automatic = d.autoBlackWhiteValues();
        QCOMPARE(automatic.size(), 6);
        for (const QVariant &value : automatic)
            QVERIFY(value.toInt() >= -200 && value.toInt() <= 300);

        d.beginLayerPreview();
        d.previewLayerParameter("tintEnabled", true);
        d.previewLayerParameter("tintColor", QColor("#c05030"));
        const QColor tinted = d.composite().pixelColor(16, 16);
        QVERIFY(tinted.red() != tinted.green() || tinted.green() != tinted.blue());
        d.cancelLayerPreview();
        const QColor neutral = d.composite().pixelColor(16, 16);
        QCOMPARE(neutral.red(), neutral.green());
        QCOMPARE(neutral.green(), neutral.blue());
    }
    void asynchronousPreviewKeepsOnlyTheLatestRequestedValue()
    {
        Document d;
        QVERIFY(d.newDocument(1920, 1080));
        d.addAdjustmentLayer("brightnessContrast");
        d.beginLayerPreview();
        QSignalSpy    rendered(&d, &Document::imageChanged);
        QElapsedTimer scheduling;
        scheduling.start();
        d.previewLayerParameter("brightness", -10);
        d.previewLayerParameter("brightness", -40);
        d.previewLayerParameter("brightness", -20);
        QVERIFY2(scheduling.elapsed() < 100, "preview requests must not render on the UI thread");
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty(), 5000);
        const QImage latestPreview = d.displayComposite();
        const QColor latest =
            latestPreview.pixelColor(latestPreview.width() / 2, latestPreview.height() / 2);
        QVERIFY(latest.red() >= 203 && latest.red() <= 205);
        QCOMPARE(d.historyIndex(), 1);
        d.cancelLayerPreview();
    }
    void hiddenLayersDoNotPromoteScreenProxiesToSixteenBits_data()
    {
        QTest::addColumn<QString>("hiddenBy");
        QTest::newRow("visibility") << QStringLiteral("visibility");
        QTest::newRow("group") << QStringLiteral("group");
        QTest::newRow("opacity") << QStringLiteral("opacity");
        QTest::newRow("all-pixel-layers-hidden") << QStringLiteral("all");
    }
    void hiddenLayersDoNotPromoteScreenProxiesToSixteenBits()
    {
        QFETCH(QString, hiddenBy);
        Document d;
        QVERIFY(d.newDocument(640, 400, true, 16));
        d.fillSelectedWithColor(QColor("#905124"));
        d.addLayer();
        d.fillSelectedWithColor(QColor("#21c2e5"));
        const auto sourceKey = d.layerPixelVersion(1);
        if (hiddenBy == QStringLiteral("group")) {
            d.groupSelectedLayers();
            d.setLayerVisible(d.activeLayer(), false);
        } else if (hiddenBy == QStringLiteral("opacity"))
            d.setLayerOpacity(1, 0);
        else
            d.setLayerVisible(1, false);
        if (hiddenBy == QStringLiteral("all"))
            d.setLayerVisible(0, false);
        d.setPreviewSize(128, 80);
        QVector<QImage::Format> proxyFormats;
        connect(&d, &Document::imageChanged, &d, [&] {
            const QImage image = d.displayComposite();
            if (image.size() == QSize(128, 80))
                proxyFormats.append(image.format());
        });
        QSignalSpy rendered(&d, &Document::imageChanged);
        d.addAdjustmentLayer("light");
        QTRY_VERIFY_WITH_TIMEOUT(rendered.count() >= 3, 10000);
        QVERIFY(proxyFormats.size() >= 2);
        for (const auto format : std::as_const(proxyFormats))
            QCOMPARE(format, QImage::Format_ARGB32_Premultiplied);
        QCOMPARE(d.layerPixelVersion(1), sourceKey);
        QCOMPARE(d.channelBits(), 16);
        QCOMPARE(d.composite().format(), QImage::Format_RGBA64_Premultiplied);
    }
    void addingAnAdjustmentShowsAScreenProxyBeforeTheFullRender()
    {
        Document d;
        QVERIFY(d.newDocument(3840, 2160));
        d.setPreviewSize(800, 450);
        (void)d.composite();
        QSignalSpy     rendered(&d, &Document::imageChanged);
        QVector<QSize> renderedSizes;
        connect(&d, &Document::imageChanged, &d,
                [&] { renderedSizes.append(d.displayComposite().size()); });
        QElapsedTimer scheduling;
        scheduling.start();
        d.addAdjustmentLayer("gaussianBlur");
        const qint64 schedulingMilliseconds = scheduling.elapsed();
        QVERIFY2(schedulingMilliseconds < 500,
                 qPrintable(QStringLiteral("adding an adjustment took %1 ms; the UI thread must "
                                           "only schedule rendering")
                                .arg(schedulingMilliseconds)));
        QTRY_VERIFY_WITH_TIMEOUT(!rendered.isEmpty() && renderedSizes.contains(QSize(800, 450)),
                                 20000);
        QTRY_VERIFY_WITH_TIMEOUT(rendered.count() >= 3, 10000);
        QCOMPARE(d.composite().size(), QSize(3840, 2160));
        QCOMPARE(d.displayComposite().size(), QSize(800, 450));
    }
    void beginningSelectiveColorPreviewDoesNotComposeOnTheUiThread()
    {
        Document d;
        QVERIFY(d.newDocument(3840, 2160));
        d.setPreviewSize(800, 450);
        (void)d.composite();
        d.addAdjustmentLayer("selectiveColor");

        QElapsedTimer scheduling;
        scheduling.start();
        d.beginLayerPreview();
        QVERIFY2(scheduling.elapsed() < 100,
                 qPrintable(QStringLiteral("starting selective color preview took %1 ms")
                                .arg(scheduling.elapsed())));
        d.previewLayerParameter("redsCyanRed", -35);
        d.cancelLayerPreview();
    }
    void photoFilterPresetsPreserveLuminosity()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.setColor(QColor(110, 130, 150));
        d.setTool("fill");
        d.beginStroke(16, 16);
        d.endStroke();
        const QColor source = d.composite().pixelColor(16, 16);
        d.addAdjustmentLayer("photoFilter");
        const QVariantMap parameters = d.layers().first().toMap().value("parameters").toMap();
        QCOMPARE(parameters.value("preset").toInt(), 0);
        QCOMPARE(parameters.value("color").toString(), QString("#ec8a00"));
        QCOMPARE(parameters.value("density").toInt(), 25);
        QVERIFY(parameters.value("preserveLuminosity").toBool());

        QTRY_VERIFY_WITH_TIMEOUT(d.displayComposite().size() == QSize(32, 32), 5000);
        const QColor filtered  = d.composite().pixelColor(16, 16);
        const auto   luminance = [](const QColor &_color) {
            return .2126 * _color.red() + .7152 * _color.green() + .0722 * _color.blue();
        };
        QVERIFY(qAbs(luminance(filtered) - luminance(source)) < 2.);
        QVERIFY(filtered.red() > source.red());
        QVERIFY(filtered.blue() < source.blue());
    }
    void channelMixerSupportsOutputChannelsConstantsAndMonochrome()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.setColor(QColor(80, 140, 210));
        d.setTool("fill");
        d.beginStroke(16, 16);
        d.endStroke();
        d.addAdjustmentLayer("channelMixer");
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(80, 140, 210));

        d.beginLayerPreview();
        d.previewLayerParameter("redRed", 0);
        d.previewLayerParameter("redGreen", 100);
        QCOMPARE(d.composite().pixelColor(16, 16).red(), 140);
        d.cancelLayerPreview();

        d.beginLayerPreview();
        d.previewLayerParameter("monochrome", true);
        d.previewLayerParameter("monoRed", 0);
        d.previewLayerParameter("monoGreen", 100);
        d.previewLayerParameter("monoBlue", 0);
        const QColor monochrome = d.composite().pixelColor(16, 16);
        QCOMPARE(monochrome, QColor(140, 140, 140));
        d.previewLayerParameter("monoConstant", 10);
        QCOMPARE(d.composite().pixelColor(16, 16).red(), 166);
        d.cancelLayerPreview();
    }
    void blendModeHoverUsesDraftAndCommitsOnlyTheChosenMode()
    {
        Document d;
        QVERIFY(d.newDocument(1920, 1080));
        d.setPreviewSize(800, 450);
        d.addLayer();
        const int historyBefore = d.historyIndex();
        d.beginLayerPreview();
        d.previewLayerBlend(d.activeLayer(), 3);
        d.previewLayerBlend(d.activeLayer(), 12);
        QCOMPARE(d.historyIndex(), historyBefore);
        QTRY_COMPARE_WITH_TIMEOUT(d.displayComposite().size(), QSize(800, 450), 5000);
        d.finishLayerPreview("Mode de fusion");
        QCOMPARE(d.historyIndex(), historyBefore + 1);
        QCOMPARE(d.layers().first().toMap().value("blend").toInt(), 12);
        d.undo();
        QCOMPARE(d.layers().first().toMap().value("blend").toInt(), 0);

        d.beginLayerPreview();
        d.previewLayerBlend(d.activeLayer(), 8);
        d.cancelLayerPreview();
        QCOMPARE(d.layers().first().toMap().value("blend").toInt(), 0);
        QCOMPARE(d.historyIndex(), historyBefore);
    }
    void filterLayersAreNonDestructiveAndEditable()
    {
        Document d;
        QVERIFY(d.newDocument(64, 64));
        d.setColor(Qt::black);
        d.setBrushSize(9);
        d.beginStroke(32, 32);
        d.endStroke();
        const QImage      original = d.composite();
        const QStringList filters  = {"gaussianBlur", "motionBlur", "boxBlur", "unsharpMask",
                                      "highPass",     "mosaic",     "noise"};
        for (const auto &filter : filters) {
            d.addAdjustmentLayer(filter);
            QCOMPARE(d.layers().size(), 2);
            const QImage filtered = d.composite();
            QVERIFY2(filtered != original, qPrintable(filter + " should alter the image"));
            const int historyBefore = d.historyIndex();
            d.beginLayerPreview();
            const QString parameter = filter == "motionBlur" ? QStringLiteral("angle")
                                      : filter == "mosaic"   ? QStringLiteral("cellSize")
                                      : filter == "noise"    ? QStringLiteral("amount")
                                                             : QStringLiteral("radius");
            d.previewLayerParameter(parameter, filter == "motionBlur" ? 45 : 16);
            d.finishLayerPreview(QStringLiteral("Modifier le filtre"));
            QCOMPARE(d.historyIndex(), historyBefore + 1);
            d.undo();
            d.undo();
            QCOMPARE(d.composite(), original);
        }
    }
    void portraitCorrectionsAreLocalizedAndRespectSelection()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(10, 5, 180, 190),
                                  {QPointF(65, 80), QPointF(135, 80), QPointF(100, 113),
                                   QPointF(78, 143), QPointF(122, 143)}};
        QImage source(200, 200, QImage::Format_RGBA64);
        source.fill(QColor(158, 114, 90));
        const QList<QPoint> protectedSkin = {
            {100, 143}, {5, 5}, {65, 80}, {35, 79}, {164, 79}, // lips, background, eyes and canthi
            {57, 47}, {146, 45}, {68, 63}, {143, 64}           // brows and upper lid folds
        };
        for (QPoint p : protectedSkin)
            source.setPixelColor(p, QColor(160, 59, 65));
        source.setPixelColor(58, 120, QColor(160, 59, 65));
        source.setPixelColor(136, 99, QColor(124, 90, 74));
        // Diffuse flush on the other cheek remains after the isolated spot is healed.
        for (int y = 110; y <= 142; ++y) {
            for (int x = 120; x <= 152; ++x) {
                const double flush = std::clamp((16. - std::hypot(x - 136., y - 126.)) / 5., 0., 1.);
                source.setPixelColor(x, y, QColor(158, qRound(114 - 12 * flush), 90));
            }
        }
        const auto progress = [](int, int) { return true; };
        const auto layers = Portrait::correct(source, {face}, {}, progress);
        QVERIFY(layers[Portrait::Shine].pixels.isNull()); // Matte skin in this fixture.
        for (const auto correction : {Portrait::Redness, Portrait::UnderEyes, Portrait::Blemishes}) {
            const auto &layer = layers[correction];
            QVERIFY(!layer.pixels.isNull());
            QCOMPARE(layer.pixels.format(), QImage::Format_RGBA64);
            for (QPoint p : protectedSkin)
                QCOMPARE(layer.mask.constScanLine(p.y())[p.x()], 0);
        }
        const auto &finish = layers[Portrait::Complexion];
        QVERIFY(!finish.mask.isNull());
        QCOMPARE(finish.pixels.format(), QImage::Format_RGBA64);
        QVERIFY(finish.mask.constScanLine(120)[60] > 170);
        const QColor cheekFinish = finish.pixels.pixelColor(60, 120);
        // Linear Light values above neutral lift the skin, with a warmer red channel.
        QVERIFY(cheekFinish.red() > cheekFinish.green() && cheekFinish.green() > 128);
        for (QPoint p : {QPoint(5, 5), QPoint(65, 80), QPoint(100, 143),
                         QPoint(100, 125), QPoint(81, 128), QPoint(119, 128)})
            QCOMPARE(finish.mask.constScanLine(p.y())[p.x()], 0);
        const auto *aboveLip = finish.mask.constScanLine(128);
        QVERIFY(aboveLip[72] > 0 && aboveLip[72] < aboveLip[65]);
        QVERIFY(finish.mask.constScanLine(113)[100] > 170); // The nose tip keeps the finish.
        QVERIFY(layers[Portrait::Blemishes].mask.constScanLine(120)[58] > 100);
        QCOMPARE(layers[Portrait::Redness].mask.constScanLine(120)[58], 0);
        QVERIFY(layers[Portrait::Redness].mask.constScanLine(126)[136] > 100);
        QVERIFY(layers[Portrait::UnderEyes].mask.constScanLine(99)[136] > 40);
        QCOMPARE(layers[Portrait::Blemishes].mask.constScanLine(99)[136], 0);
        // The replacement must retain the measured warm skin color, on the flushed cheek.
        const QColor tint = layers[Portrait::Redness].pixels.pixelColor(136, 126);
        QVERIFY(tint.red() > tint.green() + 15);
        QVERIFY(tint.green() > tint.blue() + 12);
        QCOMPARE(tint.alpha(), 255);
        QImage coverage(source.size(), QImage::Format_Grayscale8);
        coverage.fill(0);
        coverage.scanLine(120)[58] = 128;
        const auto partial = Portrait::correct(source, {face}, coverage, progress);
        QVERIFY(partial[Portrait::UnderEyes].pixels.isNull());
        const auto &partialFinish = partial[Portrait::Complexion].mask;
        QVERIFY(!partialFinish.isNull());
        QVERIFY(qAbs(2 * partialFinish.constScanLine(120)[58] - finish.mask.constScanLine(120)[58]) <= 2);
        QCOMPARE(partialFinish.constScanLine(120)[59], 0);
        const int alpha = partial[Portrait::Blemishes].mask.constScanLine(120)[58];
        QVERIFY(qAbs(alpha * 2 - layers[Portrait::Blemishes].mask.constScanLine(120)[58]) <= 2);
    }

    void portraitStrengthReopensLegacyLayersAndPreservesEditableMasks()
    {
        QTemporaryDir dir;
        const auto url = QUrl::fromLocalFile(dir.filePath("portrait.pcr"));
        Document d;
        QVERIFY(d.newDocument(16, 16));
        d.setColor(QColor(180, 90, 95));
        d.fillWithColor(true);
        d.addLayer();
        d.setColor(QColor(180, 112, 90));
        d.fillWithColor(true);
        d.renameLayer(1, "Redness reduction");
        d.setLayerBlend(1, 25);
        d.addLayerMask(true);
        d.fillMaskWithColor(QColor(128, 128, 128));
        QVERIFY(d.saveProject(url));
        QVERIFY(d.openFile(url));
        QCOMPARE(d.portraitLayers().size(), 1);
        const QImage originalMask = d.maskImage(1);
        const QImage normal = d.composite();
        const int history = d.historyIndex();
        QList<int> previewGreens;
        const auto observe = connect(&d, &Document::imageChanged, &d, [&] {
            const auto frame = d.displayComposite();
            if (!frame.isNull())
                previewGreens.append(frame.pixelColor(4, 4).green());
        });
        d.previewPortraitStrength(1, 140);
        d.previewPortraitStrength(1, 200);
        QTRY_VERIFY(previewGreens.size() >= 2);
        QVERIFY(previewGreens.first() < previewGreens.last());
        disconnect(observe);
        d.finishLayerPreview("Portrait");
        QCOMPARE(d.historyIndex(), history + 1);
        const auto stronger = d.composite();
        QVERIFY(stronger.pixelColor(4, 4).green() > normal.pixelColor(4, 4).green() + 5);
        QCOMPARE(d.gpuLayerStack().layers.last().colorGain, 200);
        d.undo();
        QCOMPARE(d.composite(), normal);
        d.redo();
        d.renameLayer(1, "My cheek correction");
        QVERIFY(d.saveProject(url));
        QVERIFY(d.openFile(url));
        QCOMPARE(d.portraitLayers().first().toMap()["strength"].toInt(), 200);
        QCOMPARE(d.maskImage(1), originalMask);
        QCOMPARE(d.composite(), stronger);
        d.previewPortraitStrength(1, 0);
        d.finishLayerPreview("Portrait");
        QCOMPARE(d.composite().pixelColor(4, 4), QColor(180, 90, 95));

        // Dense cheek masks used to reach their final tint well before 200%.
        d.setActiveLayer(1);
        d.setEditingMask(true);
        d.fillMaskWithColor(QColor(204, 204, 204));
        const auto greenAt = [&](int strength) {
            d.previewPortraitStrength(1, strength);
            d.finishLayerPreview("Portrait");
            return d.composite().pixelColor(4, 4).green();
        };
        const int at100 = greenAt(100);
        const int at150 = greenAt(150);
        const int at200 = greenAt(200);
        QVERIFY(at100 < at150 && at150 < at200);
        d.fillMaskWithColor(Qt::white);
        QCOMPARE(greenAt(100), at200);
    }

    void portraitRednessCorrectsTheMiddleOfAFlushedCheek()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(10, 5, 180, 190),
                                  {QPointF(65, 80), QPointF(135, 80), QPointF(100, 113),
                                   QPointF(78, 143), QPointF(122, 143)}};
        QImage source(200, 200, QImage::Format_RGB32);
        source.fill(QColor(160, 116, 90));
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const double cheek = std::clamp((22. - std::hypot(x - 55., y - 124.)) / 10., 0., 1.);
                const double nose = std::clamp((10. - std::hypot(x - 100., y - 113.)) / 4., 0., 1.);
                const double blend = std::max(cheek, nose);
                source.setPixelColor(x, y, QColor(160, qRound(116 - 10 * blend), 90));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &redness = layers[Portrait::Redness];
        QVERIFY(!redness.mask.isNull());
        const auto *mask = redness.mask.constScanLine(124);
        QVERIFY(mask[55] > 160); // The whole sampling ring is inside the same flush.
        QVERIFY(mask[73] > 0 && mask[73] < mask[55]);
        QVERIFY(redness.mask.constScanLine(113)[100] > 100); // Diffuse flush at the nose tip.
        const auto &spots = layers[Portrait::Blemishes].mask;
        QVERIFY(spots.isNull() || spots.constScanLine(113)[100] == 0);
        QCOMPARE(mask[145], 0); // Unaffected cheek of the same person.
        const auto target = redness.pixels.pixelColor(55, 124);
        QVERIFY(target.red() - target.green() <= 46);
        QVERIFY(target.green() - target.blue() >= 23);
    }

    void portraitShineSeparatesReflectionsFromDiffuseSkin()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(16, 8, 560, 600),
                                  {QPointF(185, 252), QPointF(405, 252), QPointF(295, 350),
                                   QPointF(220, 446), QPointF(370, 446)}};
        const QPoint glossy(389, 359), matte(209, 358), eye(405, 252), nose(295, 350);
        QImage source(600, 620, QImage::Format_RGBA64);
        source.fill(QColor(152, 106, 83));
        for (const QPoint center : {glossy, matte, eye, nose}) {
            for (int j = -32; j <= 32; ++j) {
                for (int i = -32; i <= 32; ++i) {
                    const double q = std::exp(-(i * i + j * j) / 200.);
                    if (center == matte) {
                        const double factor = 1. + .33 * q;
                        source.setPixelColor(center + QPoint(i, j),
                                             QColor(qRound(152 * factor), qRound(106 * factor), qRound(83 * factor)));
                    } else {
                        const int added = qRound(38 * q);
                        source.setPixelColor(center + QPoint(i, j), QColor(152 + added, 106 + added, 83 + added));
                    }
                }
            }
        }
        const QPoint brightPore = glossy - QPoint(1, 0), shadedPore = glossy + QPoint(1, 0);
        source.setPixelColor(brightPore, QColor(198, 152, 129));
        source.setPixelColor(shadedPore, QColor(182, 136, 113));
        const auto progress = [](int, int) { return true; };
        const auto full = Portrait::correct(source, {face}, {}, progress);
        const auto &layer = full[Portrait::Shine];
        QVERIFY(!layer.mask.isNull());
        const int alpha = layer.mask.constScanLine(glossy.y())[glossy.x()];
        QVERIFY(alpha > 48);
        const auto correctedRed = [&](QPoint p) {
            return source.pixelColor(p).red() - layer.pixels.pixelColor(p).red() *
                   layer.mask.constScanLine(p.y())[p.x()] / 255.;
        };
        const double poreContrast = correctedRed(brightPore) - correctedRed(shadedPore);
        QVERIFY(poreContrast > 6. && poreContrast < 15.);
        QCOMPARE(layer.pixels.format(), QImage::Format_RGBA64);
        QCOMPARE(layer.mask.constScanLine(matte.y())[matte.x()], 0);
        QCOMPARE(layer.mask.constScanLine(eye.y())[eye.x()], 0);
        QVERIFY(layer.mask.constScanLine(nose.y())[nose.x()] > 48);
        const auto &blemishes = full[Portrait::Blemishes].mask;
        for (const QPoint p : {nose, glossy})
            QVERIFY(blemishes.isNull() || blemishes.constScanLine(p.y())[p.x()] == 0);
        QImage coverage(source.size(), QImage::Format_Grayscale8);
        coverage.fill(0);
        coverage.scanLine(glossy.y())[glossy.x()] = 128;
        const auto selected = Portrait::correct(source, {face}, coverage, progress);
        const auto &partial = selected[Portrait::Shine].mask;
        QVERIFY(!partial.isNull());
        QVERIFY(qAbs(2 * partial.constScanLine(glossy.y())[glossy.x()] - alpha) <= 2);
        QCOMPARE(partial.constScanLine(glossy.y())[glossy.x() + 1], 0);
    }

    void portraitShineFollowsForeheadHighlightsAcrossEyeProtection()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(16, 8, 560, 600),
                                  {QPointF(185, 252), QPointF(405, 252), QPointF(295, 350),
                                   QPointF(220, 446), QPointF(370, 446)}};
        const QPoint reflection(405, 146), forehead(295, 123);
        QImage source(600, 620, QImage::Format_RGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const double dx = x - reflection.x(), dy = y - reflection.y();
                const int lift = qRound(16. * qBound(0., (225. - y) / 40., 1.) +
                                        35. * std::exp(-(dx * dx + dy * dy) / 160.));
                source.setPixel(x, y, qRgb(152 + lift, 106 + lift, 83 + lift));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &mask = layers[Portrait::Shine].mask;
        QVERIFY(!mask.isNull());
        QVERIFY(mask.constScanLine(reflection.y())[reflection.x()] > 32);
        QCOMPARE(mask.constScanLine(forehead.y())[forehead.x()], 0);
        QCOMPARE(mask.constScanLine(252)[405], 0);
    }

    void portraitRegionalMasksRecoverDarkMarksWithSoftTransitions()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(16, 8, 560, 600),
                                  {QPointF(185, 252), QPointF(405, 252), QPointF(295, 350),
                                   QPointF(220, 446), QPointF(370, 446)}};
        const QPoint cheek(153, 370), jaw(290, 516);
        QImage source(600, 620, QImage::Format_RGB32);
        source.fill(qRgb(152, 106, 83));
        for (const QPoint center : {cheek, jaw}) {
            for (int y = -16; y <= 16; ++y) {
                for (int x = -16; x <= 16; ++x) {
                    const int shade = qRound(22. * std::exp(-(x * x + y * y) / 55.));
                    source.setPixel(center + QPoint(x, y), qRgb(152 - shade, 106 - shade, 83 - shade));
                }
            }
        }
        const auto progress = [](int, int) { return true; };
        const auto full = Portrait::correct(source, {face}, {}, progress);
        for (const auto &[kind, center] : {std::pair{Portrait::CheekMarks, cheek}, std::pair{Portrait::JawMarks, jaw}}) {
            const auto &mask = full[kind].mask;
            QVERIFY(!mask.isNull());
            const auto *row = mask.constScanLine(center.y());
            QVERIFY(row[center.x()] > 65);
            QVERIFY(row[center.x() + 6] > 5 && row[center.x() + 6] < row[center.x()]);
            for (int i = 0; i < 16; ++i)
                QVERIFY(std::abs(row[center.x() + i] - row[center.x() + i + 1]) < 45);
            QCOMPARE(mask.constScanLine(252)[405], 0);
            QCOMPARE(mask.constScanLine(446)[295], 0);
        }
        QCOMPARE(full[Portrait::CheekMarks].mask.constScanLine(jaw.y())[jaw.x()], 0);
        QCOMPARE(full[Portrait::JawMarks].mask.constScanLine(cheek.y())[cheek.x()], 0);
        QImage selection(source.size(), QImage::Format_Grayscale8);
        selection.fill(0);
        selection.scanLine(cheek.y())[cheek.x()] = 128;
        const auto selected = Portrait::correct(source, {face}, selection, progress);
        const auto &mask = selected[Portrait::CheekMarks].mask;
        QVERIFY(!mask.isNull());
        QVERIFY(std::abs(2 * mask.constScanLine(cheek.y())[cheek.x()] -
                         full[Portrait::CheekMarks].mask.constScanLine(cheek.y())[cheek.x()]) <= 2);
        QCOMPARE(mask.constScanLine(cheek.y())[cheek.x() + 1], 0);
        QVERIFY(selected[Portrait::JawMarks].mask.isNull());
    }

    void portraitBlemishRebuildsToneAndTexture_data()
    {
        QTest::addColumn<bool>("wide");
        QTest::newRow("8-bit") << false;
        QTest::newRow("16-bit") << true;
    }
    void portraitBlemishRebuildsToneAndTexture()
    {
        QFETCH(bool, wide);
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(10, 5, 180, 190),
                                  {QPointF(65, 80), QPointF(135, 80), QPointF(100, 113),
                                   QPointF(78, 143), QPointF(122, 143)}};
        QImage source(200, 200, wide ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
        const QPoint spot(58, 120);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                // Textured skin under a lighting gradient, with texture lost at the blemish.
                const int signal = x / 4 + (((x + y) % 2) ? 6 : -6);
                const QColor color = std::hypot(x - spot.x(), y - spot.y()) <= 2.5
                    ? QColor(155, 60, 50) : QColor(146 + signal, 102 + signal, 79 + signal);
                source.setPixelColor(x, y, color);
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &repair = layers[Portrait::Blemishes];
        QVERIFY(!repair.pixels.isNull());
        const QColor center = repair.pixels.pixelColor(spot);
        const QColor next = repair.pixels.pixelColor(spot + QPoint(1, 0));
        QVERIFY(repair.mask.constScanLine(spot.y())[spot.x()] > 245);
        QCOMPARE(center.alpha(), 255);
        QCOMPARE(next.alpha(), 255);
        // Both recover the local tone; their fine contrast comes from an intact donor patch.
        QVERIFY(qAbs((center.green() + next.green()) / 2 - 116) < 5);
        QVERIFY(qAbs(center.green() - next.green()) >= 8);
        QCOMPARE(repair.mask.constScanLine(spot.y())[spot.x() + 12], 0);
    }

    void portraitFadedSpotKeepsItsPores()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(20, 10, 360, 380),
                                  {QPointF(130, 160), QPointF(270, 160), QPointF(200, 226),
                                   QPointF(156, 286), QPointF(244, 286)}};
        const QPoint mark(116, 240);
        QImage source(400, 400, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const double r2 = (x - mark.x()) * (x - mark.x()) + (y - mark.y()) * (y - mark.y());
                const int stain = qRound(25. * std::exp(-r2 / 28.));
                const int grain = (x + y) % 2 ? 3 : -3;
                // Same warm hue and fine grain throughout, including the darker mark.
                source.setPixel(x, y, qRgb(166 + grain - stain, 123 + grain - stain,
                                           98 + grain - stain));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &repair = layers[Portrait::Blemishes];
        QVERIFY(!repair.mask.isNull());
        QVERIFY(repair.mask.constScanLine(mark.y())[mark.x()] > 200);
        for (int dx = -2; dx <= 2; ++dx) {
            const int expected = (mark.x() + dx + mark.y()) % 2 ? 126 : 120;
            QVERIFY(qAbs(repair.pixels.pixelColor(mark + QPoint(dx, 0)).green() - expected) <= 3);
        }
        QCOMPARE(repair.mask.constScanLine(mark.y())[mark.x() + 25], 0);
    }

    void portraitRepairKeepsPoreContrastAcrossAFlushedPatch()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(16, 8, 740, 800),
                                  {QPointF(240, 310), QPointF(540, 310), QPointF(390, 442),
                                   QPointF(288, 560), QPointF(492, 560)}};
        const QPoint center(207, 480);
        QImage source(780, 820, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const double radius = std::hypot(x - center.x(), y - center.y());
                const int flush = qRound(28. * std::clamp((18. - radius) / 8., 0., 1.));
                const int pores = qRound(5. * std::cos(.66 * x) * std::cos(.39 * y));
                source.setPixel(x, y, qRgb(166 + pores, 122 + pores - flush, 95 + pores - flush));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &repair = layers[Portrait::Blemishes];
        QVERIFY(!repair.mask.isNull());
        double nativeEnergy = 0., healedEnergy = 0.;
        for (int y = center.y() - 6; y <= center.y() + 6; ++y) {
            for (int x = center.x() - 6; x <= center.x() + 6; ++x) {
                QVERIFY(repair.mask.constScanLine(y)[x] > 230);
                const auto color = repair.pixels.pixelColor(x, y);
                QVERIFY(std::abs(color.green() - (color.red() - 44)) < 4);
                const int before = qRed(source.pixel(x, y)) - qRed(source.pixel(x - 1, y));
                const int after = color.green() - repair.pixels.pixelColor(x - 1, y).green();
                nativeEnergy += before * before;
                healedEnergy += after * after;
            }
        }
        QVERIFY(healedEnergy >= .60 * nativeEnergy);
        QVERIFY(healedEnergy <= 1.6 * nativeEnergy);
    }

    void portraitFindsMarksBetweenBrowsWithoutSelectingPores()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(50, 40, 700, 800),
                                  {QPointF(250, 355), QPointF(550, 355), QPointF(400, 520),
                                   QPointF(330, 640), QPointF(470, 640)}};
        const QPoint ring(349, 227), stain(401, 230), outerMark(664, 233);
        QImage source(800, 860, QImage::Format_RGBA64);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                // Both the blemishes and the isolated pores interrupt the same
                // gradient. Only the former have a coherent low-frequency footprint.
                const double r = std::hypot(x - ring.x(), y - ring.y());
                const double s = std::hypot(x - stain.x(), y - stain.y());
                const double rim = 19. * std::exp(-std::pow((r - 4.) / 2., 2));
                const double outer = std::hypot(x - outerMark.x(), y - outerMark.y());
                const double brown = 13. * std::exp(-s * s / 52.) + 28. * std::exp(-outer * outer / 21.);
                const double browLine = 243. + .0018 * (x - 518.) * (x - 518.);
                const bool brow = x >= 467 && x <= 680 && std::abs(y - browLine) < 9.;
                const int pore = (x % 17 == 0 && y % 13 == 0) ? 24 : 0;
                const int g = 130 - x / 60 - pore - (brow ? 56 + x % 8 : 0);
                source.setPixelColor(x, y, QColor(qRound(g + 28 - .55 * rim - brown),
                                                  qRound(g - rim - brown),
                                                  qRound(g - 8 - rim - 1.2 * brown)));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &mask = layers[Portrait::Blemishes].mask;
        QVERIFY(!mask.isNull());
        for (const QPoint p : {ring, stain, outerMark})
            QVERIFY(mask.constScanLine(p.y())[p.x()] > 200);
        for (int x = 470; x <= 678; ++x) {
            const int browY = qRound(243. + .0018 * (x - 518.) * (x - 518.));
            for (int y = browY - 8; y <= browY + 8; ++y)
                QCOMPARE(mask.constScanLine(y)[x], 0);
        }
        for (int y = 151; y < 186; ++y)
            for (int x = 321; x < 401; ++x)
                QCOMPARE(mask.constScanLine(y)[x], 0);
    }

    void portraitFindsSideLitReliefAgainstSkinTexture()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(20, 12, 700, 790),
                                  {QPointF(220, 315), QPointF(520, 315), QPointF(370, 465),
                                   QPointF(310, 600), QPointF(430, 600)}};
        const QPoint cheek(525, 498), forehead(370, 182);
        QImage source(740, 820, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const auto lobe = [&](QPoint p) {
                    const double dx = x - p.x(), dy = y - p.y();
                    return 8. * std::exp(-(dx * dx + dy * dy) / 9.);
                };
                const double relief = lobe(cheek - QPoint(3, 0)) - lobe(cheek + QPoint(3, 0)) +
                                      lobe(forehead + QPoint(0, 3)) - lobe(forehead - QPoint(0, 3));
                const double fold = 6. * std::exp(-std::pow((y - 520.) / 3., 2));
                // Repeated local texture has lobes too, but none stands
                // out from its neighbors. Fade it into the surrounding skin.
                const double patch = std::exp(-std::pow((x - 215.) / 65., 4)
                                              -std::pow((y - 504.) / 60., 4));
                const double pores = 6. * patch * std::sin(.42 * x) * std::cos(.36 * y);
                const int g = qRound(126. + .025 * x + relief - fold + pores) +
                              ((x + y) % 2 ? 3 : -3);
                source.setPixel(x, y, qRgb(g + 30, g, g - 9));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &repair = layers[Portrait::Blemishes];
        QVERIFY(!repair.mask.isNull());
        for (const QPoint p : {cheek, forehead})
            QVERIFY(repair.mask.constScanLine(p.y())[p.x()] > 200);
        for (const QRect region : {QRect(450, 508, 30, 23), QRect(190, 470, 45, 32)})
            for (int y = region.top(); y <= region.bottom(); ++y)
                for (int x = region.left(); x <= region.right(); ++x)
                    QCOMPARE(repair.mask.constScanLine(y)[x], 0);
    }

    void portraitFindsPinkMarksOnTexturedSkin()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(15, 10, 890, 985),
                                  {QPointF(275, 370), QPointF(650, 380), QPointF(480, 545),
                                   QPointF(345, 710), QPointF(560, 718)}};
        const QPoint cheek(290, 582), chin(465, 870);
        QImage source(920, 1000, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const auto mark = [&](QPoint p) {
                    const double dx = x - p.x(), dy = y - p.y();
                    return std::exp(-(dx * dx + dy * dy) / 65.);
                };
                const double pores = 14. * std::sin(.37 * x) * std::cos(.43 * y) +
                                      8. * std::sin(.51 * x + .27 * y);
                const int g = qRound(112. + .035 * x + pores);
                const double red = mark(cheek), pink = mark(chin);
                source.setPixel(x, y, qRgb(qRound(g + 42 - 6 * red + 9 * pink),
                                           qRound(g - 23 * red - 6 * pink),
                                           qRound(g - 20 - 22 * red + 4 * pink)));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &mask = layers[Portrait::Blemishes].mask;
        QVERIFY(!mask.isNull());
        for (const QPoint p : {cheek, chin})
            QVERIFY(mask.constScanLine(p.y())[p.x()] > 160);
        // Sample unmarked texture beyond the feather of the cheek repair.
        for (int y = 622; y < 682; ++y)
            for (int x = 210; x < 270; ++x)
                QCOMPARE(mask.constScanLine(y)[x], 0);
    }

    void portraitRetainsConnectedContours_data()
    {
        QTest::addColumn<QPoint>("start");
        QTest::addColumn<QPoint>("end");
        QTest::newRow("horizontal-cheek") << QPoint(80, 242) << QPoint(141, 242);
        QTest::newRow("diagonal-cheek") << QPoint(246, 230) << QPoint(284, 257);
        QTest::newRow("vertical-forehead") << QPoint(200, 57) << QPoint(200, 97);
    }

    void portraitRetainsConnectedContours()
    {
        QFETCH(QPoint, start);
        QFETCH(QPoint, end);
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(20, 10, 360, 380),
                                  {QPointF(130, 160), QPointF(270, 160), QPointF(200, 226),
                                   QPointF(156, 286), QPointF(244, 286)}};
        QImage source(400, 400, QImage::Format_ARGB32);
        source.fill(QColor(174, 124, 98));
        const QPoint mark(110, 280);
        {
            QPainter paint(&source);
            paint.setRenderHint(QPainter::Antialiasing);
            paint.setPen(QPen(QColor(92, 55, 41), 4, Qt::SolidLine, Qt::RoundCap));
            paint.drawLine(start, end);
            paint.setPen(Qt::NoPen);
            paint.setBrush(QColor(127, 61, 48));
            // Locally spot-like termination of a longer structure.
            paint.drawEllipse(end, 5, 5);
            paint.drawEllipse(mark, 4, 4);
        }
        QImage selection(source.size(), QImage::Format_Grayscale8);
        selection.fill(0);
        {
            QPainter paint(&selection);
            paint.fillRect(QRect(end - QPoint(6, 6), QSize(13, 13)), Qt::white);
            paint.fillRect(QRect(mark - QPoint(8, 8), QSize(17, 17)), Qt::white);
        }
        for (const auto &region : {QImage(), selection}) {
            const auto layers = Portrait::correct(source, {face}, region, [](int, int) { return true; });
            const auto &mask = layers[Portrait::Blemishes].mask;
            QVERIFY(!mask.isNull());
            QVERIFY(mask.constScanLine(mark.y())[mark.x()] > 200);
            for (int y = end.y() - 5; y <= end.y() + 5; ++y)
                for (int x = end.x() - 5; x <= end.x() + 5; ++x)
                    QCOMPARE(mask.constScanLine(y)[x], 0);
        }
    }

    void portraitHealsChinSpotAcrossLightingGradient()
    {
        namespace Portrait = PhotoCrap::Portrait;
        const Portrait::Face face{QRectF(10, 10, 405, 546),
                                  {QPointF(64, 228), QPointF(202, 219), QPointF(75, 342),
                                   QPointF(97, 423), QPointF(209, 415)}};
        const QPoint mark(155, 500);
        const auto skinGreen = [&](int x, int y) {
            return std::clamp(qRound(132. + .36 * (x - mark.x()) - .48 * (y - mark.y())), 50, 165);
        };
        QImage source(430, 570, QImage::Format_ARGB32);
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const int g = skinGreen(x, y);
                const int dx = x - mark.x(), dy = y - mark.y();
                const int stain = qRound(36. * std::exp(-(dx * dx + dy * dy) / 29.));
                source.setPixel(x, y, qRgb(g + 45, g - stain, g - 22 - stain));
            }
        }
        const auto layers = Portrait::correct(source, {face}, {}, [](int, int) { return true; });
        const auto &repair = layers[Portrait::Blemishes];
        QVERIFY(!repair.mask.isNull());
        QVERIFY(repair.mask.constScanLine(mark.y())[mark.x()] >= 235);
        // Compare the entire healed patch, including the join, with the known
        // unblemished lighting ramp. Mask coverage must taper before intact skin.
        bool feathered = false;
        for (int y = mark.y() - 20; y <= mark.y() + 20; ++y) {
            for (int x = mark.x() - 20; x <= mark.x() + 20; ++x) {
                const int alpha = repair.mask.constScanLine(y)[x];
                feathered |= alpha > 10 && alpha < 245;
                const double healed = std::lerp(double(source.pixelColor(x, y).green()),
                                                double(repair.pixels.pixelColor(x, y).green()),
                                                alpha / 255.);
                QVERIFY(qAbs(healed - skinGreen(x, y)) <= 4.);
            }
        }
        QVERIFY(feathered);
        QCOMPARE(repair.mask.constScanLine(mark.y())[mark.x() + 25], 0);
    }

    void frequencyRetouchMakesBothBandsEditable_data()
    {
        QTest::addColumn<int>("bits");
        QTest::newRow("8-bit") << 8;
        QTest::newRow("16-bit") << 16;
    }
    void frequencyRetouchMakesBothBandsEditable()
    {
        QFETCH(int, bits);
        QTemporaryDir dir;
        QImage        image(32, 32,
                            bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                       : QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const int texture = (x + y) % 3 == 0 ? 6000 : -3000;
                image.setPixelColor(x, y,
                                    QColor::fromRgba64(18001 + x * 400 + texture,
                                                       24003 + y * 300 + texture,
                                                       28007 + x * 100 + texture, 65535));
            }
        const auto input = QUrl::fromLocalFile(dir.filePath("texture.png"));
        QVERIFY(image.save(input.toLocalFile()));
        Document d;
        QVERIFY(d.openFile(input));
        const QImage original = d.layerImage(0);
        d.addFrequencySeparation(3);
        const QImage low     = d.layerImage(1).convertToFormat(ImageUtils::workingFormat(original));
        const QImage high    = d.layerImage(2);
        const QImage before  = d.composite();
        const int    history = d.historyIndex();
        QSignalSpy   errors(&d, &Document::errorOccurred);
        QVERIFY(d.prepareFrequencyRetouch());
        QVERIFY(d.frequencyRetouchBusy());
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QVERIFY(errors.isEmpty());
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layers().size(), 3);
        QCOMPARE(d.layers()[0].toMap()["kind"].toString(), QString("pixel"));
        QCOMPARE(d.layers()[1].toMap()["kind"].toString(), QString("pixel"));
        QCOMPARE(d.layers()[0].toMap()["blend"].toInt(), 16);
        QCOMPARE(d.layers()[0].toMap()["parameters"].toMap()["_frequencyBand"].toString(),
                 QString("high"));
        QCOMPARE(d.layers()[1].toMap()["parameters"].toMap()["_frequencyBand"].toString(),
                 QString("low"));
        QCOMPARE(d.layers()[0].toMap()["parameters"].toMap()["_frequencyRadius"].toDouble(), 3.0);
        QCOMPARE(d.layerImage(1), low);
        QCOMPARE(d.layerImage(2), high);
        QCOMPARE(d.channelBits(), bits);
        const auto rebuilt = d.composite();
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const auto a         = before.pixelColor(x, y).rgba64(),
                           b         = rebuilt.pixelColor(x, y).rgba64();
                const int  tolerance = bits == 16 ? 3 : 257;
                QVERIFY(qAbs(int(a.red()) - int(b.red())) <= tolerance);
                QVERIFY(qAbs(int(a.green()) - int(b.green())) <= tolerance);
                QVERIFY(qAbs(int(a.blue()) - int(b.blue())) <= tolerance);
            }
        d.setActiveLayer(1);
        d.setTool("brush");
        d.setColor(Qt::red);
        d.setBrushSize(5);
        d.setBrushHardness(1);
        d.setBrushOpacity(1);
        d.setBrushFlow(1);
        d.beginStroke(8, 8);
        d.endStroke();
        QCOMPARE(d.layerImage(1).pixelColor(8, 8), QColor(Qt::red));
        QCOMPARE(d.layerImage(2), high);
        QCOMPARE(d.layerImage(0), original);
        const QImage editedLow = d.layerImage(1);
        d.setActiveLayer(2);
        d.setTool("cloneStamp");
        d.setCloneSampleMode(0);
        QVERIFY(high.pixelColor(8, 8) != high.pixelColor(21, 21));
        d.setCloneSource(8, 8);
        d.beginStroke(21, 21);
        d.endStroke();
        QCOMPARE(d.layerImage(2).pixelColor(21, 21).rgba64(), high.pixelColor(8, 8).rgba64());
        QVERIFY(d.layerImage(2) != high);
        QCOMPARE(d.layerImage(1), editedLow);
        QCOMPARE(d.layerImage(0), original);
        const auto project = QUrl::fromLocalFile(dir.filePath("retouch.pcr"));
        QVERIFY(d.saveProject(project));
        Document loaded;
        QVERIFY(loaded.openFile(project));
        QCOMPARE(loaded.channelBits(), bits);
        QCOMPARE(loaded.layers()[0].toMap()["parameters"], d.layers()[0].toMap()["parameters"]);
        QCOMPARE(loaded.layers()[1].toMap()["parameters"], d.layers()[1].toMap()["parameters"]);
        QCOMPARE(loaded.layerImage(1), d.layerImage(1));
        QCOMPARE(loaded.layerImage(2), d.layerImage(2));
        QCOMPARE(loaded.composite(), d.composite());
        // Returning to the radius works after reload, without any saved undo history.
        loaded.setActiveLayer(1);
        loaded.setLayerLocked(2, true);
        QVERIFY(!loaded.restoreDynamicFrequency());
        QCOMPARE(loaded.layers()[0].toMap()["kind"].toString(), QString("pixel"));
        loaded.setLayerLocked(2, false);
        const auto   preparedLayers    = loaded.layers();
        const QImage preparedComposite = loaded.composite();
        QVERIFY(loaded.restoreDynamicFrequency());
        QCOMPARE(loaded.layers()[0].toMap()["kind"].toString(), QString("frequencyHigh"));
        QCOMPARE(loaded.layers()[1].toMap()["kind"].toString(), QString("frequencyLow"));
        QCOMPARE(loaded.layers()[1].toMap()["parameters"].toMap()["radius"].toDouble(), 3.0);
        QCOMPARE(loaded.layerImage(1).convertToFormat(ImageUtils::workingFormat(original)), low);
        QCOMPARE(loaded.layerImage(2), high);
        QCOMPARE(loaded.layerImage(0), original);
        loaded.undo();
        QCOMPARE(loaded.layers(), preparedLayers);
        QCOMPARE(loaded.layerImage(1), d.layerImage(1));
        QCOMPARE(loaded.layerImage(2), d.layerImage(2));
        QCOMPARE(loaded.composite(), preparedComposite);
        d.undo(); // Clone stroke.
        QCOMPARE(d.layerImage(2), high);
        d.undo(); // Brush stroke.
        QCOMPARE(d.layerImage(1), low);
        d.undo(); // Retouch preparation.
        QCOMPARE(d.layers()[0].toMap()["kind"].toString(), QString("frequencyHigh"));
        QCOMPARE(d.layers()[1].toMap()["kind"].toString(), QString("frequencyLow"));
        QCOMPARE(d.layerImage(0), original);
        QCOMPARE(d.composite(), before);
        d.redo();
        QCOMPARE(d.layerImage(1), low);
        QCOMPARE(d.layerImage(2), high);
    }
    void frequencyRetouchReadsOffloadedNativeSources_data()
    {
        QTest::addColumn<int>("bits");
        QTest::newRow("8-bit") << 8;
        QTest::newRow("16-bit") << 16;
    }
    void frequencyRetouchReadsOffloadedNativeSources()
    {
        QFETCH(int, bits);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(517, 523, false, bits));
        d.setTool("gradient");
        d.setColor(QColor(200, 40, 80));
        d.setSecondaryColor(QColor(30, 160, 220));
        d.beginStroke(0, 0);
        d.continueStroke(517, 523);
        d.endStroke();
        const QImage original = d.layerImage(0);
        d.addFrequencySeparation(7);
        const QImage low  = d.layerImage(1).convertToFormat(ImageUtils::workingFormat(original));
        const QImage high = d.layerImage(2).convertToFormat(ImageUtils::workingFormat(original));
        d.configureScratchCache(directory.path(), 32 * 1024 * 1024);
        d.configurePlaneRamMiB(0);
        QTRY_COMPARE_WITH_TIMEOUT(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0), 10000);
        QVERIFY(d.scratchCacheUsage()["diskBytes"].toLongLong() > 0);
        const int  history = d.historyIndex();
        QSignalSpy errors(&d, &Document::errorOccurred);
        QVERIFY(d.prepareFrequencyRetouch());
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QVERIFY(errors.isEmpty());
        QCOMPARE(d.historyIndex(), history + 1);
        QCOMPARE(d.layerImage(1), low);
        QCOMPARE(d.layerImage(2), high);
        QCOMPARE(d.layerImage(0), original);
        d.undo();
        QCOMPARE(d.layers()[0].toMap()["kind"].toString(), QString("frequencyHigh"));
        QCOMPARE(d.layerImage(1).convertToFormat(ImageUtils::workingFormat(original)), low);
        QCOMPARE(d.layerImage(2), high);
        d.redo();
        QCOMPARE(d.layerImage(1), low);
        QCOMPARE(d.layerImage(2), high);
    }

    void frequencyRetouchPreservesMasksAndLayerMetadata()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addFrequencySeparation(4);
        d.addLayerMask(false);
        d.setLayerOpacity(2, .6);
        d.setLayerBlend(2, 8);
        d.setActiveLayer(1);
        d.addLayerMask(true);
        d.setLayerOpacity(1, .8);
        d.setEditingMask(false);
        const auto   layers  = d.layers();
        const QImage lowMask = d.maskImage(1), highMask = d.maskImage(2);
        QVERIFY(d.prepareFrequencyRetouch());
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QCOMPARE(d.maskImage(1), lowMask);
        QCOMPARE(d.maskImage(2), highMask);
        QCOMPARE(d.layers()[0].toMap()["opacity"], layers[0].toMap()["opacity"]);
        QCOMPARE(d.layers()[1].toMap()["opacity"], layers[1].toMap()["opacity"]);
        QCOMPARE(d.layers()[0].toMap()["blend"], layers[0].toMap()["blend"]);
        QCOMPARE(d.layers()[1].toMap()["name"], layers[1].toMap()["name"]);
        QVERIFY(!d.layers()[1].toMap()["parameters"].toMap().contains("radius"));
        QVERIFY(d.layers()[1].toMap()["parameters"].toMap().contains("_maskDensity"));
        QVERIFY(d.restoreDynamicFrequency());
        QCOMPARE(d.maskImage(1), lowMask);
        QCOMPARE(d.maskImage(2), highMask);
        QCOMPARE(d.layers()[0].toMap()["opacity"], layers[0].toMap()["opacity"]);
        QCOMPARE(d.layers()[1].toMap()["opacity"], layers[1].toMap()["opacity"]);
        QCOMPARE(d.layers()[0].toMap()["blend"], layers[0].toMap()["blend"]);
        QCOMPARE(d.layers()[1].toMap()["name"], layers[1].toMap()["name"]);
        QCOMPARE(d.layers()[1].toMap()["parameters"].toMap()["radius"].toDouble(), 4.0);
    }
    void frequencyRadiusRestoreRejectsAmbiguousOrIncompletePairs()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addFrequencySeparation(4);
        QVERIFY(d.prepareFrequencyRetouch());
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        d.setActiveLayer(2);
        d.duplicateLayer();
        const auto ambiguousLayers = d.layers();
        const int  history         = d.historyIndex();
        QVERIFY(!d.restoreDynamicFrequency());
        QCOMPARE(d.layers(), ambiguousLayers);
        QCOMPARE(d.historyIndex(), history);
        d.undo();
        d.setActiveLayer(1);
        d.removeLayer();
        const auto incompleteLayers = d.layers();
        QVERIFY(!d.restoreDynamicFrequency());
        QCOMPARE(d.layers(), incompleteLayers);
    }
    void frequencyRetouchCancellationAndStaleResultsAreSafe()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addFrequencySeparation(4);
        const auto layers  = d.layers();
        const auto history = d.history();
        QVERIFY(d.prepareFrequencyRetouch());
        d.cancelFrequencyRetouch();
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QCOMPARE(d.layers(), layers);
        QCOMPARE(d.history(), history);
        d.beginLayerPropertiesSession();
        QVERIFY(d.prepareFrequencyRetouch());
        d.cancelLayerPropertiesSession();
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QCOMPARE(d.layers(), layers);
        QVERIFY(d.prepareFrequencyRetouch());
        QVERIFY(d.newDocument(16, 16, false, 16));
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QCOMPARE(d.layers().size(), 1);
        QCOMPARE(d.channelBits(), 16);
        QCOMPARE(d.layerImage(0).pixelColor(0, 0), QColor(Qt::white));
    }
    void frequencyRetouchRejectsLockedOrIncompletePairs()
    {
        Document d;
        QVERIFY(d.newDocument(32, 32));
        d.addFrequencySeparation(4);
        d.setLayerLocked(1, true);
        QVERIFY(!d.prepareFrequencyRetouch());
        QVERIFY(!d.frequencyRetouchBusy());
        d.setLayerLocked(1, false);
        d.removeLayer();
        QCOMPARE(d.layers().size(), 2);
        QVERIFY(!d.prepareFrequencyRetouch());
        QCOMPARE(d.layers()[0].toMap()["kind"].toString(), QString("frequencyLow"));
    }

    void frequencySourceNativeDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (bool mask : {false, true})
                for (bool enabled : {false, true}) {
                    Document d;
                    QVERIFY(d.newDocument(517, 523, true, bits));
                    d.setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
                    d.setBrushSize(81);
                    d.beginStroke(255, 256);
                    d.endStroke();
                    if (mask) {
                        d.addLayerMask();
                        d.setColor(Qt::black);
                        d.setBrushSize(31);
                        d.beginStroke(256, 255);
                        d.endStroke();
                        d.setMaskEnabled(enabled);
                        d.setEditingMask(false);
                    }
                    const QImage before = d.layerImage(0);
                    d.addFrequencySeparation(7);
                    QList<QImage> bands;
                    for (int index : {1, 2}) {
                        const QImage band = d.layerImage(index);
                        bands.append(band);
                        for (int y = 0; y < band.height(); ++y)
                            hash.addData(QByteArrayView(
                                reinterpret_cast<const char *>(band.constScanLine(y)),
                                band.width() * band.depth() / 8));
                    }
                    const QImage composed = d.composite();
                    for (int y = 0; y < composed.height(); ++y)
                        hash.addData(QByteArrayView(
                            reinterpret_cast<const char *>(composed.constScanLine(y)),
                            composed.width() * composed.depth() / 8));
                    d.setActiveLayer(0);
                    d.setTool("pencil");
                    d.setBrushSize(5);
                    d.setColor(Qt::blue);
                    d.beginStroke(255, 256);
                    d.endStroke();
                    QCOMPARE(d.layerImage(1), bands[0]);
                    QCOMPARE(d.layerImage(2), bands[1]);
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                }
        compareRasterDigest(
            hash.result().toHex(),
            filterReference("05f6ee8bb2a0fc1c457699d9babbf0ed07a0c7aee79b96d42f96b1266e17250d",
                            "36170c0ebf9a9e6e2ab623ae60a5930c8c32f18255c09337de74f44c09e79d30",
                            "b8648fb639e6f6abc2b4e8f05b9069840b71cad06fdd3d5f66106602fb17e38b",
                            "255f9dfc4ed6b6e66893b628ac29657cd9b6179e29a967ceadd8304f909b28d1",
                            "d446b7738c27a92ed638ccdcd4fa1f33bdb3656b57646c2cc0c505751a0efbfe"),
            "80de390de45cd4c163e0fd06364f1f480e85e21318c198f5a22bafc4e9fecaf2",
            "249e19f579def8b738a8396ddcd611830f92960d1a163bf9b9983efecc4cd9e2");
    }
    void frequencyNeutralMasksKeepNativeSources_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("compact");
        QTest::addColumn<QString>("maskKind");
        QTest::addColumn<int>("feather");
        for (int bits : {8, 16})
            for (bool compact : {false, true})
                for (const QString kind :
                     {QString("compactWhite"), QString("fullWhite"), QString("paintedZero"),
                      QString("blackZero"), QString("disabled")})
                    for (int feather : {0, 7})
                        QTest::newRow(qPrintable(
                            QString("%1-%2-%3-%4").arg(bits).arg(compact).arg(kind).arg(feather)))
                            << bits << compact << kind << feather;
    }
    void frequencyNeutralMasksKeepNativeSources()
    {
        QFETCH(int, bits);
        QFETCH(bool, compact);
        QFETCH(QString, maskKind);
        QFETCH(int, feather);
        Document d, reference;
        for (Document *doc : {&d, &reference}) {
            QVERIFY(doc->newDocument(517, 523, true, bits));
            if (compact)
                doc->addLayer();
            else {
                doc->setBrushSize(81);
                doc->setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
                doc->beginStroke(255, 256);
                doc->endStroke();
            }
        }
        const int index = d.activeLayer();
        if (maskKind == "fullWhite")
            d.selectAll();
        d.addLayerMask(maskKind != "blackZero" && maskKind != "disabled");
        d.deselect();
        if (maskKind == "paintedZero") {
            d.setTool("pencil");
            d.setBrushSize(31);
            d.setColor(Qt::black);
            d.beginStroke(255, 255);
            d.endStroke();
        }
        d.setEditingMask(false);
        if (maskKind == "disabled")
            d.setMaskEnabled(false);
        d.beginLayerPreview();
        d.previewLayerParameter("_maskFeather", feather);
        if (maskKind == "paintedZero" || maskKind == "blackZero")
            d.previewLayerParameter("_maskDensity", 0);
        d.finishLayerPreview("Mask");
        const auto mask     = d.maskImage(index);
        const auto original = d.layerImage(index);
        const auto heap     = d.memoryUsage()["tileHeapBytes"];
        const int  count    = d.layers().size();
        reference.addFrequencySeparation(7);
        d.addFrequencySeparation(7);
        const auto low  = reference.layerImage(index + 1);
        const auto high = reference.layerImage(index + 2);
        QCOMPARE(d.layerImage(index + 1), low);
        QCOMPARE(d.layerImage(index + 2), high);
        QCOMPARE(d.maskImage(index), mask);
        QCOMPARE(d.layerImage(index), original);
        QCOMPARE(d.memoryUsage()["tileHeapBytes"], heap);
        d.undo();
        QCOMPARE(d.layers().size(), count);
        d.redo();
        QCOMPARE(d.memoryUsage()["tileHeapBytes"], heap);
        QCOMPARE(d.layerImage(index + 1), low);
        QCOMPARE(d.layerImage(index + 2), high);
        d.setActiveLayer(index);
        d.setTool("pencil");
        d.setColor(Qt::blue);
        d.setBrushSize(5);
        d.beginStroke(80, 80);
        d.endStroke();
        QCOMPARE(d.layerImage(index + 1), low);
        QCOMPARE(d.layerImage(index + 2), high);
    }
    void frequencyNonNeutralMasksStillBakeTheSource_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("density");
        QTest::addColumn<int>("feather");
        for (int bits : {8, 16})
            for (int density : {50, 100})
                for (int feather : {0, 7})
                    QTest::newRow(
                        qPrintable(QString("%1-%2-%3").arg(bits).arg(density).arg(feather)))
                        << bits << density << feather;
    }
    void frequencyNonNeutralMasksStillBakeTheSource()
    {
        QFETCH(int, bits);
        QFETCH(int, density);
        QFETCH(int, feather);
        Document d, reference;
        for (Document *doc : {&d, &reference}) {
            QVERIFY(doc->newDocument(517, 523, true, bits));
            doc->setBrushSize(81);
            doc->setColor(QColor::fromRgba64(23456, 45678, 12345, 34567));
            doc->beginStroke(255, 256);
            doc->endStroke();
        }
        d.addLayerMask();
        d.setColor(QColor(127, 127, 127));
        d.fillWithColor(true);
        d.setEditingMask(false);
        d.beginLayerPreview();
        d.previewLayerParameter("_maskDensity", density);
        d.previewLayerParameter("_maskFeather", feather);
        d.finishLayerPreview("Mask");
        const auto original = d.layerImage(0);
        const auto before   = d.memoryUsage()["tileHeapBytes"].toLongLong();
        reference.addFrequencySeparation(7);
        d.addFrequencySeparation(7);
        QVERIFY(d.layerImage(1) != reference.layerImage(1));
        QVERIFY(d.layerImage(2) != reference.layerImage(2));
        QCOMPARE(d.layerImage(0), original);
        QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() > before);
    }

    void largeNeutralFrequencySourceProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_NEUTRAL_FREQUENCY_SOURCE_PROBE"))
            QSKIP(
                "Set PHOTOCRAP_NEUTRAL_FREQUENCY_SOURCE_PROBE=1 to measure neutral mask sources.");
        Document d;
        d.setBackgroundEditThreshold(-1);
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.setTool("gradient");
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(0, 0);
        d.continueStroke(6000, 4000);
        d.endStroke();
        d.addLayerMask();
        d.setEditingMask(false);
        const auto    before = d.memoryUsage()["tileHeapBytes"].toLongLong();
        QElapsedTimer timer;
        timer.start();
        d.addFrequencySeparation(8);
        const auto elapsed = timer.nsecsElapsed();
        const auto added   = d.memoryUsage()["tileHeapBytes"].toLongLong() - before;
        QCOMPARE(d.layers().size(), 3);
        qInfo() << "24 MP / 16-bit frequency creation with a neutral mask, ns and added heap:"
                << elapsed << added;
    }

    void frequencySourcesShareUnmaskedNativeTiles()
    {
        for (int bits : {8, 16})
            for (bool disabledMask : {false, true}) {
                Document d;
                QVERIFY(d.newDocument(517, 523, true, bits));
                d.setBrushSize(31);
                d.setColor(QColor(210, 70, 130, 197));
                d.beginStroke(255, 255);
                d.endStroke();
                if (disabledMask) {
                    d.addLayerMask();
                    d.setMaskEnabled(false);
                    d.setEditingMask(false);
                }
                const auto before = d.memoryUsage()["tileHeapBytes"];
                d.addFrequencySeparation(8);
                QCOMPARE(d.memoryUsage()["tileHeapBytes"], before);
                QCOMPARE(d.layers().size(), 3);
                d.undo();
                QCOMPARE(d.layers().size(), 1);
                d.redo();
                QCOMPARE(d.layers().size(), 3);
                QCOMPARE(d.memoryUsage()["tileHeapBytes"], before);
            }
    }

    void projectRepeatedPlanesAreDecodedOnce_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("variableMask");
        QTest::addColumn<bool>("disk");
        for (int bits : {8, 16})
            for (bool variable : {false, true})
                for (bool disk : {false, true})
                    QTest::newRow(qPrintable(QString::number(bits) +
                                             (variable ? "-variable-" : "-uniform-") +
                                             (disk ? "disk" : "ram")))
                        << bits << variable << disk;
    }
    void projectRepeatedPlanesAreDecodedOnce()
    {
        QFETCH(int, bits);
        QFETCH(bool, variableMask);
        QFETCH(bool, disk);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage input(517, 523,
                     bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                : QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < input.height(); ++y)
            for (int x = 0; x < input.width(); ++x)
                input.setPixelColor(
                    x, y,
                    QColor((x * 13 + y) % 256, (x + y * 5) % 256, (x * 3 + y * 7) % 256, 173));
        const auto image = QUrl::fromLocalFile(directory.filePath("source.png"));
        QVERIFY(input.save(image.toLocalFile()));
        Document d;
        QVERIFY(d.openFile(image));
        d.addLayerMask();
        if (variableMask) {
            d.setTool("pencil");
            d.setColor(Qt::black);
            d.setBrushSize(31);
            d.beginStroke(255, 255);
            d.endStroke();
        }
        d.setEditingMask(false);
        const auto bytes    = d.memoryUsage()["layerBytes"];
        const auto original = d.layerImage(0);
        const auto mask     = d.maskImage(0);
        for (int i = 0; i < 4; ++i)
            d.duplicateLayer();
        const auto reserved  = d.memoryUsage()["reservedLayerBytes"];
        const auto composite = d.composite();
        const auto project   = QUrl::fromLocalFile(directory.filePath("copies.pcr"));
        QVERIFY(d.saveProject(project));
        Document loaded;
        loaded.configureScratchCache(directory.filePath("cache"), 32 * 1024 * 1024);
        loaded.configurePlaneRamMiB(disk ? 0 : 4096);
        loaded.setBackgroundEditThreshold(0);
        loaded.requestOpenFile(project);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.operationBusy(), 10000);
        QCOMPARE(loaded.layers().size(), 5);
        if (qEnvironmentVariableIsSet("PHOTOCRAP_PROJECT_PLANES_PROBE"))
            qInfo() << "Repeated project bits, variable mask, disk, initial bytes, reopened bytes:"
                    << bits << variableMask << disk << bytes << loaded.memoryUsage()["layerBytes"];
        QCOMPARE(loaded.memoryUsage()["layerBytes"], bytes);
        QCOMPARE(loaded.memoryUsage()["reservedLayerBytes"], reserved);
        if (disk) {
            // A compact one-pixel mask remains in RAM, shared by all copies.
            QCOMPARE(loaded.memoryUsage()["tileHeapBytes"].toLongLong(),
                     variableMask ? qint64(0) : qint64(4));
            loaded.clearScratchCache();
        }
        QCOMPARE(loaded.composite(), composite);
        for (int i = 0; i < 5; ++i) {
            QCOMPARE(loaded.layerImage(i), original);
            QCOMPARE(loaded.maskImage(i), mask);
        }
        loaded.setActiveLayer(0);
        loaded.setEditingMask(false);
        loaded.setTool("pencil");
        loaded.setBrushSize(5);
        loaded.setColor(Qt::blue);
        loaded.beginStroke(100, 100);
        loaded.endStroke();
        QVERIFY(loaded.layerImage(0) != original);
        for (int i = 1; i < 5; ++i)
            QCOMPARE(loaded.layerImage(i), original);
        loaded.undo();
        QCOMPARE(loaded.composite(), composite);
        loaded.setEditingMask(true);
        loaded.setColor(Qt::black);
        loaded.beginStroke(100, 100);
        loaded.endStroke();
        QVERIFY(loaded.maskImage(0) != mask);
        for (int i = 1; i < 5; ++i)
            QCOMPARE(loaded.maskImage(i), mask);
        loaded.undo();
        QCOMPARE(loaded.composite(), composite);
    }
    void projectPlaneSharingIncludesTheNativeTargetFormat_data()
    {
        QTest::addColumn<int>("bits");
        QTest::newRow("8-bit") << 8;
        QTest::newRow("16-bit") << 16;
    }
    void projectPlaneSharingIncludesTheNativeTargetFormat()
    {
        QFETCH(int, bits);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(37, 31,
                     bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                : QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor(x * 5, y * 7, (x + y) * 3));
        const auto png = QUrl::fromLocalFile(directory.filePath("color.png"));
        QVERIFY(image.save(png.toLocalFile()));
        Document d;
        QVERIFY(d.openFile(png));
        const auto original = d.layerImage(0);
        const auto mask     = original.convertToFormat(QImage::Format_Grayscale8);
        const auto project  = QUrl::fromLocalFile(directory.filePath("color-mask.pcr"));
        QVERIFY(d.saveProject(project));
        QFile file(project.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto root = legacyProjectFixture(file);
        file.close();
        auto layer           = root["layers"].toArray()[0].toObject();
        layer["mask"]        = layer["png"]; // Exact same encoded PNG, different output formats.
        layer["compactMask"] = false;
        root["layers"]       = QJsonArray{layer, layer};
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
        file.close();
        Document loaded;
        QVERIFY(loaded.openFile(project));
        QCOMPARE(loaded.layerImage(0), original);
        QCOMPARE(loaded.layerImage(1), original);
        QCOMPARE(loaded.maskImage(0), mask);
        QCOMPARE(loaded.maskImage(1), mask);
        QCOMPARE(loaded.maskImage(0).format(), QImage::Format_Grayscale8);
        QCOMPARE(loaded.memoryUsage()["layerBytes"].toLongLong(),
                 original.sizeInBytes() + mask.sizeInBytes());
        loaded.setActiveLayer(0);
        loaded.setEditingMask(true);
        loaded.setTool("pencil");
        loaded.setBrushSize(5);
        loaded.setColor(Qt::black);
        loaded.beginStroke(17, 19);
        loaded.endStroke();
        QCOMPARE(loaded.maskImage(1), mask);
        QCOMPARE(loaded.layerImage(0), original);
        QCOMPARE(loaded.layerImage(1), original);
    }

    void projectFrequencySourcesShareTheirDecodedPlane_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("disk");
        for (int bits : {8, 16})
            for (bool disk : {false, true})
                QTest::newRow(qPrintable(QString::number(bits) + (disk ? "-disk" : "-ram")))
                    << bits << disk;
    }
    void projectFrequencySourcesShareTheirDecodedPlane()
    {
        QFETCH(int, bits);
        QFETCH(bool, disk);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage input(517, 523,
                     bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                : QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < input.height(); ++y)
            for (int x = 0; x < input.width(); ++x)
                input.setPixelColor(
                    x, y,
                    QColor((x * 13 + y) % 256, (x + y * 5) % 256, (x * 3 + y * 7) % 256, 173));
        const auto image = QUrl::fromLocalFile(directory.filePath("source.png"));
        QVERIFY(input.save(image.toLocalFile()));
        Document d;
        QVERIFY(d.openFile(image));
        const qint64 planeBytes = d.memoryUsage()["layerBytes"].toLongLong();
        QVERIFY(planeBytes > 0);
        d.addFrequencySeparation(7);
        const auto composite = d.composite();
        const auto project   = QUrl::fromLocalFile(directory.filePath("pair.pcr"));
        QVERIFY(d.saveProject(project));
        Document loaded;
        loaded.configureScratchCache(directory.filePath("cache"), 16 * 1024 * 1024);
        loaded.configurePlaneRamMiB(disk ? 0 : 4096);
        loaded.setBackgroundEditThreshold(0);
        loaded.requestOpenFile(project);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.operationBusy(), 10000);
        QCOMPARE(loaded.layers().size(), 3);
        if (qEnvironmentVariableIsSet("PHOTOCRAP_FREQUENCY_PROJECT_PROBE"))
            qInfo() << "Reloaded frequency project bits, disk, plane bytes, total native bytes:"
                    << bits << disk << planeBytes << loaded.memoryUsage()["layerBytes"];
        // The original and both frequency sources now share one decoded
        // native plane. Subsequent edits detach only their touched tiles.
        QCOMPARE(loaded.memoryUsage()["layerBytes"].toLongLong(), planeBytes);
        if (disk) {
            QCOMPARE(loaded.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0));
            QVERIFY(loaded.scratchCacheUsage()["diskBytes"].toLongLong() > 0);
            loaded.clearScratchCache();
        }
        QCOMPARE(loaded.composite(), composite);
        QCOMPARE(loaded.layerImage(1), d.layerImage(1));
        QCOMPARE(loaded.layerImage(2), d.layerImage(2));
        loaded.setActiveLayer(0);
        loaded.setTool("pencil");
        loaded.setBrushSize(5);
        loaded.setColor(Qt::blue);
        loaded.beginStroke(100, 100);
        loaded.endStroke();
        QCOMPARE(loaded.layerImage(1), d.layerImage(1));
        QCOMPARE(loaded.layerImage(2), d.layerImage(2));
        loaded.undo();
        QCOMPARE(loaded.composite(), composite);
    }
    void projectFrequencySourceSharingDoesNotTrustThePairId()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Document d;
        QVERIFY(d.newDocument(37, 31, false, 16));
        d.setColor(QColor(200, 40, 80, 173));
        d.setBrushSize(17);
        d.beginStroke(17, 19);
        d.endStroke();
        d.addFrequencySeparation(7);
        const auto before  = d.composite();
        const auto high    = d.layerImage(2);
        const auto project = QUrl::fromLocalFile(directory.filePath("pair.pcr"));
        QVERIFY(d.saveProject(project));
        QFile file(project.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto root = legacyProjectFixture(file);
        file.close();
        auto   layers = root["layers"].toArray();
        auto   layer  = layers[2].toObject();
        QImage source = d.layerImage(0);
        source.setPixelColor(17, 19, Qt::blue);
        QByteArray encoded;
        QBuffer    buffer(&encoded);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(source.save(&buffer, "PNG"));
        layer["source"] = QString::fromLatin1(encoded.toBase64());
        layers[2]       = layer;
        root["layers"]  = layers;
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
        file.close();
        Document loaded;
        QVERIFY(loaded.openFile(project));
        QCOMPARE(loaded.layerImage(1), d.layerImage(1));
        QVERIFY(loaded.layerImage(2) != high);
        QVERIFY(loaded.composite() != before);
        const auto valid = loaded.composite();
        layer["source"]  = "invalid PNG";
        layers[2]        = layer;
        root["layers"]   = layers;
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
        file.close();
        QVERIFY(!loaded.openFile(project));
        QCOMPARE(loaded.composite(), valid);
    }

    void frequencyCompactSourceDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        QTemporaryDir      directory;
        QVERIFY(directory.isValid());
        for (int bits : {8, 16})
            for (const QColor color : {QColor(Qt::white), QColor(Qt::transparent),
                                       QColor::fromRgba64(23456, 45678, 12345, 34567)}) {
                QImage pixel(1, 1,
                             bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                        : QImage::Format_ARGB32_Premultiplied);
                pixel.fill(color);
                QByteArray encoded;
                QBuffer    buffer(&encoded);
                QVERIFY(buffer.open(QIODevice::WriteOnly));
                QVERIFY(pixel.save(&buffer, "PNG"));
                const QJsonObject layer{{"kind", "pixel"},
                                        {"opacity", 1},
                                        {"blend", 0},
                                        {"compactPixels", true},
                                        {"png", QString::fromLatin1(encoded.toBase64())}};
                const QJsonObject root{
                    {"format", "PhotoCrap"},   {"version", 9},        {"width", 257},
                    {"height", 259},           {"channelBits", bits}, {"layers", QJsonArray{layer}},
                    {"penPaths", QJsonArray{}}};
                const auto url = QUrl::fromLocalFile(directory.filePath("compact.pcr"));
                QFile      file(url.toLocalFile());
                QVERIFY(file.open(QIODevice::WriteOnly));
                QVERIFY(file.write(QJsonDocument(root).toJson()) > 0);
                file.close();
                Document d;
                QVERIFY(d.openFile(url));
                const auto original = d.layerImage(0);
                d.addFrequencySeparation(7);
                QList<QImage> images{d.layerImage(1), d.layerImage(2), d.composite()};
                for (const auto &image : images)
                    for (int y = 0; y < image.height(); ++y)
                        hash.addData(
                            QByteArrayView(reinterpret_cast<const char *>(image.constScanLine(y)),
                                           image.width() * image.depth() / 8));
                const auto saved = QUrl::fromLocalFile(directory.filePath("pair.pcr"));
                QVERIFY(d.saveProject(saved));
                Document loaded;
                QVERIFY(loaded.openFile(saved));
                QCOMPARE(loaded.layerImage(1), images[0]);
                QCOMPARE(loaded.layerImage(2), images[1]);
                QCOMPARE(loaded.composite(), images[2]);

                d.undo();
                QCOMPARE(d.layers().size(), 1);
                QCOMPARE(d.layerImage(0), original);
                d.redo();
                QCOMPARE(d.layerImage(1), images[0]);
                QCOMPARE(d.layerImage(2), images[1]);
                d.setActiveLayer(0);
                d.setTool("pencil");
                d.setBrushSize(5);
                d.setColor(Qt::blue);
                d.beginStroke(17, 19);
                d.endStroke();
                QCOMPARE(d.layerImage(1), images[0]);
                QCOMPARE(d.layerImage(2), images[1]);
                d.undo();
                QCOMPARE(d.layerImage(0), original);
            }
        QCOMPARE(hash.result().toHex(),
                 QByteArray("673425be2a06febe99d94f4f4ffc959eb0faa328f16733a9cc617caa05674937"));
    }
    void largeCompactFrequencySourceProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_COMPACT_FREQUENCY_SOURCE_PROBE"))
            QSKIP(
                "Set PHOTOCRAP_COMPACT_FREQUENCY_SOURCE_PROBE=1 to measure uniform 24 MP sources.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.addLayer();
        QElapsedTimer timer;
        timer.start();
        d.addFrequencySeparation(8);
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(d.layers().size(), 4);
        qInfo() << "Compact 24 MP / 16-bit frequency creation ns:" << elapsed;
    }

    void largeFrequencySourceProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_FREQUENCY_SOURCE_PROBE"))
            QSKIP("Set PHOTOCRAP_FREQUENCY_SOURCE_PROBE=1 to measure dense 24 MP frequency "
                  "creation.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.setTool("gradient");
        d.beginStroke(0, 0);
        d.continueStroke(6000, 4000);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        const auto    before = d.memoryUsage()["tileHeapBytes"].toLongLong();
        QElapsedTimer timer;
        timer.start();
        d.addFrequencySeparation(8);
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(d.layers().size(), 3);
        const auto after = d.memoryUsage()["tileHeapBytes"].toLongLong();
        QCOMPARE(after, before);
        qInfo() << "Dense 24 MP / 16-bit frequency creation, ns and added heap bytes:" << elapsed
                << after - before;
    }

    void largeFrequencyRetouchSubmissionProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_FREQUENCY_RETOUCH_PROBE"))
            QSKIP("Set PHOTOCRAP_FREQUENCY_RETOUCH_PROBE=1 to measure 24 MP retouch submission.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.setTool("gradient");
        d.setColor(Qt::red);
        d.setSecondaryColor(Qt::blue);
        d.beginStroke(0, 0);
        d.continueStroke(6000, 4000);
        d.endStroke();
        QTRY_VERIFY_WITH_TIMEOUT(!d.operationBusy(), 10000);
        d.addFrequencySeparation(8);
        const auto layers  = d.layers();
        const auto history = d.history();
        auto      *pool    = QThreadPool::globalInstance();
        pool->waitForDone();
        const int maximum = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start([&] {
            entered.release();
            release.acquire();
        });
        entered.acquire();
        qint64 elapsed = 0;
        {
            const auto    cleanup = qScopeGuard([&] {
                d.cancelFrequencyRetouch();
                release.release();
                pool->waitForDone();
                pool->setMaxThreadCount(maximum);
            });
            QElapsedTimer timer;
            timer.start();
            QVERIFY(d.prepareFrequencyRetouch());
            elapsed = timer.nsecsElapsed();
            QVERIFY(d.frequencyRetouchBusy());
            QCOMPARE(d.layers(), layers);
            QCOMPARE(d.history(), history);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!d.frequencyRetouchBusy(), 10000);
        QCOMPARE(d.layers(), layers);
        QCOMPARE(d.history(), history);
        qInfo() << "24 MP / 16-bit frequency retouch submission ns:" << elapsed;
    }

    void layerOpacityDragRendersBeforeReleaseAndCommitsOnce()
    {
        Document d;
        QVERIFY(d.newDocument(24, 24));
        d.addLayer();
        d.setColor(Qt::black);
        d.fillWithColor(true);
        const auto original = d.composite();
        const int history = d.historyIndex();
        d.beginLayerPreview();
        d.previewLayerOpacity(d.activeLayer(), .25);
        QTRY_VERIFY(qAbs(d.displayComposite().pixelColor(12, 12).red() - 191) <= 1);
        QCOMPARE(d.historyIndex(), history);
        d.previewLayerOpacity(d.activeLayer(), .75);
        QTRY_VERIFY(qAbs(d.displayComposite().pixelColor(12, 12).red() - 64) <= 1);
        QCOMPARE(d.historyIndex(), history);
        d.finishLayerPreview("Opacité du calque");
        QCOMPARE(d.historyIndex(), history + 1);
        d.undo();
        QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), original.pixelColor(12, 12));
        d.beginLayerPreview();
        d.previewLayerOpacity(d.activeLayer(), .5);
        QTRY_VERIFY(qAbs(d.displayComposite().pixelColor(12, 12).red() - 128) <= 1);
        d.cancelLayerPreview();
        QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), original.pixelColor(12, 12));
        QCOMPARE(d.historyIndex(), history);
    }

    void frequencyRadiusDragShowsLowBandTemporarily()
    {
        for (const int active : {1, 2}) {
            Document d;
            QVERIFY(d.newDocument(24, 24));
            d.setColor(Qt::black);
            d.setBrushSize(3);
            d.beginStroke(12, 12);
            d.endStroke();
            d.addFrequencySeparation(4);
            d.setActiveLayer(active);
            const auto original = d.composite().pixelColor(12, 12);
            const auto history = d.historyIndex();
            const auto visibility = d.layers();
            const auto low = d.layerImage(1).pixelColor(12, 12);
            QVERIFY(low != original);

            d.beginFrequencyRadiusPreview();
            QVERIFY(!d.gpuLayerStack().valid);
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), low);
            QCOMPARE(d.layers(), visibility);
            QCOMPARE(d.historyIndex(), history);
            d.finishLayerPreview();
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), original);
            QCOMPARE(d.historyIndex(), history);

            d.beginFrequencyRadiusPreview();
            d.previewLayerParameter("radius", 9);
            const auto newLow = d.layerImage(1).pixelColor(12, 12);
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), newLow);
            d.finishLayerPreview("Rayon des fréquences");
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), original);
            QCOMPARE(d.historyIndex(), history + 1);
            d.undo();

            d.beginFrequencyRadiusPreview();
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), low);
            d.cancelLayerPreview();
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), original);
            QCOMPARE(d.layers(), visibility);

            d.setLayerVisible(2, false);
            const auto hidden = d.layers();
            d.beginFrequencyRadiusPreview();
            d.finishLayerPreview();
            QTRY_COMPARE(d.displayComposite().pixelColor(12, 12), low);
            QCOMPARE(d.layers(), hidden);
        }
    }

    void frequencySeparationHasRealtimePreview()
    {
        Document d;
        QVERIFY(d.newDocument(24, 24));
        d.setColor(Qt::black);
        d.setBrushSize(3);
        d.beginStroke(12, 12);
        d.endStroke();
        const QImage original = d.composite();
        d.addFrequencySeparation(4);
        QCOMPARE(d.layers().size(), 3);
        QVERIFY(qAbs(d.composite().pixelColor(12, 12).red() - original.pixelColor(12, 12).red()) <=
                1);
        const QImage initialLow      = d.layerImage(1);
        const int    before          = d.historyIndex();
        const int    thumbnailBefore = d.thumbnailRevision();
        d.beginLayerPreview();
        d.previewLayerParameter("radius", 9);
        QCOMPARE(d.thumbnailRevision(), thumbnailBefore);
        QVERIFY(d.layerImage(1) != initialLow);
        QCOMPARE(d.historyIndex(), before);
        d.finishLayerPreview("Rayon des fréquences");
        QVERIFY(d.thumbnailRevision() > thumbnailBefore);
        QCOMPARE(d.historyIndex(), before + 1);
        d.undo();
        QVERIFY(qAbs(d.composite().pixelColor(12, 12).red() - original.pixelColor(12, 12).red()) <=
                1);
    }
    void featheredMasksRegionalDigest()
    {
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (int feather : {1, 7, 40, 100})
                for (int density : {27, 100}) {
                    Document d;
                    QVERIFY(d.newDocument(517, 523, false, bits));
                    d.addLayer();
                    d.setColor(QColor::fromRgba64(43210, 12345, 56789, 34567));
                    d.fillWithColor(true);
                    d.setLayerOpacity(1, .63);
                    d.setLayerBlend(1, 8);
                    d.addLayerMask();
                    d.setBrushSize(81);
                    d.setBrushHardness(.7);
                    d.setColor(Qt::black);
                    for (QPoint point : {QPoint(0, 0), QPoint(255, 255), QPoint(516, 522)}) {
                        d.beginStroke(point.x(), point.y());
                        d.endStroke();
                    }
                    d.previewLayerParameter("_maskDensity", density);
                    d.previewLayerParameter("_maskFeather", feather);
                    d.finishLayerPreview();
                    const QImage reference = d.composite();
                    d.setBrushSize(13);
                    d.beginStroke(320, 311);
                    d.endStroke();
                    const QImage partial = d.composite();
                    d.setLayerVisible(1, false);
                    d.setLayerVisible(1, true);
                    QCOMPARE(d.composite(), partial);
                    for (const QImage &image : {reference, partial})
                        for (int y = 0; y < image.height(); ++y)
                            hash.addData(QByteArrayView(
                                reinterpret_cast<const char *>(image.constScanLine(y)),
                                image.width() * image.depth() / 8));
                    for (const QRect region :
                         {QRect(0, 0, 19, 23), QRect(247, 245, 31, 29), QRect(503, 505, 14, 18)}) {
                        d.setLayerVisible(1, false);
                        d.setLayerVisible(1, true);
                        QCOMPARE(d.compositeRegion(region), partial.copy(region));
                    }
                }
        QCOMPARE(hash.result().toHex(),
                 QByteArray("06919da73b9e9e92e8328a5f41ef123953e032e7290fe75e88a73b6d37f15c44"));
    }
    void largeFeatheredMaskRegionProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_FEATHER_REGION_PROBE"))
            QSKIP("Set PHOTOCRAP_FEATHER_REGION_PROBE=1 to measure 24 MP feathered-mask sampling.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, false, 16));
        d.addLayerMask();
        d.setBrushSize(35);
        d.setColor(Qt::black);
        d.beginStroke(100, 100);
        d.endStroke();
        d.previewLayerParameter("_maskFeather", 12.);
        d.finishLayerPreview();
        QElapsedTimer timer;
        timer.start();
        const QImage sample  = d.compositeRegion({80, 80, 101, 101});
        const auto   elapsed = timer.nsecsElapsed();
        QVERIFY(!sample.isNull());
        const auto digest = QCryptographicHash::hash(
            QByteArrayView(reinterpret_cast<const char *>(sample.constBits()),
                           sample.sizeInBytes()),
            QCryptographicHash::Sha256);
        QCOMPARE(digest.toHex(),
                 QByteArray("71da737a76aaf3e21ed9b09234dc56dfab99f380cdb2dab345996b1531729417"));
        qInfo() << "24 MP / 16-bit feathered-mask sample (ns):" << elapsed;
    }

    void compositeRegionMatchesFullRender_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("mode");
        QTest::addColumn<QString>("effect");
        for (int bits : {8, 16}) {
            for (int mode = 0; mode < 27; ++mode)
                QTest::newRow(qPrintable(QString("blend-%1-%2").arg(mode).arg(bits)))
                    << bits << mode << QString{};
            for (const QString &effect :
                 {QStringLiteral("gaussianBlur"), QStringLiteral("boxBlur"),
                  QStringLiteral("motionBlur"), QStringLiteral("unsharpMask"),
                  QStringLiteral("highPass"), QStringLiteral("light"), QStringLiteral("noise"),
                  QStringLiteral("mosaic"), QStringLiteral("maskFeather"),
                  QStringLiteral("frequency")})
                QTest::newRow(qPrintable(effect + QString::number(bits))) << bits << 0 << effect;
        }
    }
    void compositeRegionMatchesFullRender()
    {
        QFETCH(int, bits);
        QFETCH(int, mode);
        QFETCH(QString, effect);
        Document d;
        QVERIFY(d.newDocument(517, 389, true, bits));
        d.setBrushSize(110);
        d.setBrushHardness(.4);
        d.setColor(QColor::fromRgba64(43210, 12345, 56789, 45678));
        d.beginStroke(255, 256);
        d.continueStroke(6, 6);
        d.endStroke();
        d.addLayer();
        d.setColor(QColor::fromRgba64(12345, 54321, 23456, 34567));
        d.beginStroke(260, 250);
        d.continueStroke(505, 380);
        d.endStroke();
        d.setLayerOpacity(1, .63);
        d.setLayerBlend(1, mode);
        d.addLayerMask(true);
        d.setBrushSize(50);
        d.setColor(Qt::black);
        d.beginStroke(256, 256);
        d.endStroke();
        d.previewLayerParameter("_maskDensity", 61.);
        d.finishLayerPreview();
        d.setEditingMask(false);
        if (effect == "maskFeather") {
            d.previewLayerParameter("_maskFeather", 8.);
            d.finishLayerPreview();
        } else if (effect == "frequency") {
            d.addFrequencySeparation(4);
        } else if (!effect.isEmpty()) {
            d.addAdjustmentLayer(effect);
            d.previewLayerParameter("radius", 4.);
            d.finishLayerPreview();
            // Exercise accumulation of filtering halos, not only isolated filters.
            d.addAdjustmentLayer("boxBlur");
            d.previewLayerParameter("radius", 2.);
            d.finishLayerPreview();
        }
        const QImage &cache = d.composite();
        const auto    key   = cache.cacheKey();
        d.setActiveLayer(0);
        d.setColor(Qt::yellow);
        d.setBrushSize(17);
        d.beginStroke(254, 254);
        d.endStroke();
        const auto         history = d.history();
        const QList<QRect> regions{{0, 0, 17, 21},
                                   {242, 245, 41, 35},
                                   {500, 375, 50, 50},
                                   {-6, -9, 10, 12},
                                   {50, 300, 3, 1}};
        QList<QImage>      samples;
        for (const QRect &region : regions)
            samples.append(d.compositeRegion(region));
        QVERIFY(d.compositeRegion({-20, -20, 2, 2}).isNull());
        const bool fallback = effect == "noise" || (effect == "frequency" && bits == 8);
        if (!fallback)
            QCOMPARE(cache.cacheKey(), key); // Sampling must not replace the display cache.
        const QImage reference = d.composite();
        if (mode == 1 || effect == "noise" || effect == "mosaic") {
            QTemporaryDir directory;
            QVERIFY(directory.isValid());
            const auto project = QUrl::fromLocalFile(directory.filePath("regional.pcr"));
            QVERIFY(d.saveProject(project));
            Document reopened;
            QVERIFY(reopened.openFile(project));
            QCOMPARE(reference, reopened.composite());
        }
        for (int i = 0; i < regions.size(); ++i) {
            QCOMPARE(samples[i], reference.copy(regions[i].intersected(reference.rect())));
            QCOMPARE(d.compositeRegion(regions[i]), samples[i]); // Warm cache has the same pixels.
        }
        QCOMPARE(d.history(), history);
    }

    void mosaicRegionsKeepTheDocumentSamplingPhase()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (const int bits : {8, 16})
            for (const QSize size : {QSize(517, 389), QSize(1, 911), QSize(913, 1)}) {
                QImage image(size, bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
                for (int y = 0; y < size.height(); ++y)
                    for (int x = 0; x < size.width(); ++x)
                        image.setPixelColor(x, y,
                                            QColor::fromRgba64(ushort(x * 353 + y * 61),
                                                               ushort(x * 111 + y * 233),
                                                               ushort(x * 55 + y * 311), 65535));
                const auto file = QUrl::fromLocalFile(directory.filePath("mosaic-grid.png"));
                QVERIFY(image.save(file.toLocalFile()));
                Document doc;
                QVERIFY(doc.openFile(file));
                QCOMPARE(doc.channelBits(), bits);
                const QImage base = doc.layerImage(0);
                doc.addAdjustmentLayer("mosaic");
                for (int cell : {2, 17, 200}) {
                    doc.previewLayerParameter("cellSize", cell);
                    doc.finishLayerPreview();
                    const QSize reduced((size.width() + cell - 1) / cell,
                                        (size.height() + cell - 1) / cell);
                    const auto  expected =
                        base.scaled(reduced, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                            .scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation);
                    const QPoint centers[] = {{0, 0},
                                              {size.width() / 2, size.height() / 2},
                                              {size.width() - 1, size.height() - 1}};
                    for (const auto &center : centers) {
                        const auto region = QRect(center - QPoint(7, 9), QSize(17, 19))
                                                .intersected(expected.rect());
                        QCOMPARE(doc.compositeRegion(region), expected.copy(region));
                    }
                }
            }
    }

    void compositeRegionPreservesGroupsAndClipping()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(517, 389, true, bits));
            d.setBrushSize(90);
            d.setBrushHardness(.3);
            d.setColor(Qt::red);
            d.beginStroke(256, 256);
            d.endStroke();
            d.addLayer();
            d.setColor(Qt::green);
            d.fillWithColor(true);
            d.setClippingMask(true);
            d.setLayerOpacity(1, .4);
            d.addLayer();
            d.setColor(Qt::blue);
            d.fillWithColor(true);
            d.setClippingMask(true);
            d.selectLayer(0);
            d.selectLayer(1, true);
            d.selectLayer(2, true);
            d.groupSelectedLayers();
            const int group = d.activeLayer();
            for (bool visible : {false, true}) {
                d.setLayerVisible(group, visible);
                const QImage sample = d.compositeRegion({240, 243, 43, 31});
                QCOMPARE(sample, d.composite().copy(240, 243, 43, 31));
                QCOMPARE(sample.pixelColor(16, 13).alpha() > 0, visible);
            }
        }
    }
    void largeCompositeRegionProbe()
    {
        if (!qEnvironmentVariableIsSet("PHOTOCRAP_COMPOSITE_REGION_PROBE"))
            QSKIP("Set PHOTOCRAP_COMPOSITE_REGION_PROBE=1 to measure cold 24 MP sampling.");
        Document d;
        QVERIFY(d.newDocument(6000, 4000, true, 16));
        d.setBrushSize(90);
        d.setColor(Qt::red);
        d.beginStroke(256, 256);
        d.endStroke();
        d.addAdjustmentLayer("invert");
        QElapsedTimer timer;
        timer.start();
        const QImage sample       = d.compositeRegion({230, 230, 101, 101});
        const auto   regionalTime = timer.nsecsElapsed();
        timer.restart();
        const QImage full     = d.composite();
        const auto   fullTime = timer.nsecsElapsed();
        QCOMPARE(sample, full.copy(230, 230, 101, 101));
        qInfo() << "Cold 24 MP / 16-bit composite, 101x101 vs full (ns):" << regionalTime
                << fullTime;
    }

    void compositeUpdateBounds_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<QString>("effect");
        for (int bits : {8, 16})
            for (const QString &effect : {QStringLiteral("plain"), QStringLiteral("gaussianBlur"),
                                          QStringLiteral("maskFeather"), QStringLiteral("dissolve"),
                                          QStringLiteral("noise"), QStringLiteral("mosaic")})
                QTest::newRow(qPrintable(effect + QString::number(bits))) << bits << effect;
    }
    void compositeUpdateBounds()
    {
        QFETCH(int, bits);
        QFETCH(QString, effect);
        Document d;
        QVERIFY(d.newDocument(256, 192, false, bits));
        if (effect == "dissolve") {
            d.setLayerBlend(0, 1);
            d.setLayerOpacity(0, .37);
        } else if (effect == "maskFeather") {
            d.addLayerMask(true);
            d.previewLayerParameter("_maskFeather", 12.);
            d.finishLayerPreview();
            d.setEditingMask(true);
        } else if (effect != "plain") {
            d.addAdjustmentLayer(effect);
            d.setActiveLayer(0);
        }
        const QImage before = d.composite();
        d.setColor(Qt::black);
        d.setBrushSize(8);
        d.setBrushHardness(1.);
        d.beginStroke(128, 96);
        d.endStroke();
        const QImage regional = d.composite();
        const QRect  bounds   = d.compositeUpdateRegion(before.cacheKey(), regional.cacheKey());
        QVERIFY(bounds.contains(QPoint(128, 96)));
        QVERIFY(bounds.width() < regional.width());
        QVERIFY(bounds.height() < regional.height());
        if (effect == "maskFeather")
            QVERIFY(bounds.width() >= 24);
        for (int y = 0; y < regional.height(); ++y)
            for (int x = 0; x < regional.width(); ++x)
                if (!bounds.contains(x, y))
                    QCOMPARE(regional.pixelColor(x, y), before.pixelColor(x, y));
        // Force a full rebuild: regional output and its filtering halo must agree.
        d.setLayerVisible(0, false);
        d.setLayerVisible(0, true);
        const QImage rebuilt = d.composite();
        QCOMPARE(regional, rebuilt);
        QVERIFY(d.compositeUpdateRegion(before.cacheKey(), rebuilt.cacheKey()).isEmpty());
        QCOMPARE(d.compositeUpdateRegion(regional.cacheKey(), rebuilt.cacheKey()), rebuilt.rect());
        d.setBrushSize(4);
        d.beginStroke(30, 30);
        d.endStroke();
        const auto next = d.composite().cacheKey();
        QVERIFY(d.compositeUpdateRegion(regional.cacheKey(), next).isEmpty());
        QVERIFY(!d.compositeUpdateRegion(rebuilt.cacheKey(), next).isEmpty());
    }
    void coldFrequencyRegionsMatchFullBands()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (const int bits : {8, 16})
            for (const bool opaque : {false, true}) {
                QImage source(537, 413, bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
                for (int y = 0; y < source.height(); ++y)
                    for (int x = 0; x < source.width(); ++x)
                        source.setPixelColor(
                            x, y,
                            QColor::fromRgba64(ushort(x * 353 + y * 61), ushort(x * 111 + y * 233),
                                               ushort(x * 55 + y * 311),
                                               opaque ? 65535 : ushort(x * 341 + y * 121)));
                const auto file = QUrl::fromLocalFile(directory.filePath("frequency-source.png"));
                QVERIFY(source.save(file.toLocalFile()));
                for (const int band : {1, 2})
                    for (const int radius : {1, 7, 100}) {
                        Document doc;
                        QVERIFY(doc.openFile(file));
                        doc.addFrequencySeparation(radius);
                        doc.setLayerVisible(0, false);
                        doc.setLayerVisible(3 - band, false);
                        // Normal blending lets us compare the isolated band itself.
                        doc.setLayerBlend(band, 0);
                        const QList<QRect> areas{
                            {0, 0, 19, 12}, {242, 248, 57, 37}, {521, 396, 16, 17}, {507, 0, 1, 1}};
                        QList<QImage> samples;
                        for (const QRect &area : areas)
                            samples.append(doc.compositeRegion(area));
                        const auto cacheBytes =
                            doc.memoryUsage()["frequencyCacheBytes"].toLongLong();
                        if (bits == 8 && !opaque && band == 2)
                            QVERIFY(cacheBytes > 0);
                        else
                            QCOMPARE(cacheBytes, qint64(0));
                        const QImage full = doc.composite();
                        QVERIFY(doc.memoryUsage()["frequencyCacheBytes"].toLongLong() > 0);
                        for (qsizetype i = 0; i < areas.size(); ++i) {
                            const QImage expected = full.copy(areas[i]);
                            QVERIFY2(samples[i] == expected,
                                     qPrintable(QString("%1-bit band %2, radius %3, area %4")
                                                    .arg(bits)
                                                    .arg(band)
                                                    .arg(radius)
                                                    .arg(i)));
                        }
                    }
            }
    }
    void highFrequencyMaskUsesRegionalCompositeWithoutChangingResult()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Document d;
        QVERIFY(d.newDocument(128, 128));
        d.setColor(Qt::black);
        d.setBrushSize(12);
        d.beginStroke(64, 64);
        d.endStroke();
        d.addFrequencySeparation(6);
        d.addLayerMask(true);
        d.setTool("brush");
        d.setBrushSize(18);
        (void)d.composite();
        d.beginStroke(48, 64);
        d.continueStroke(80, 64);
        (void)d.composite();
        d.endStroke();
        const QImage regional = d.composite();
        const auto   url      = QUrl::fromLocalFile(dir.filePath("regional.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        const QImage rebuilt   = loaded.composite();
        int          different = 0, maxDelta = 0;
        QRect        differenceBounds;
        for (int y = 0; y < regional.height(); ++y)
            for (int x = 0; x < regional.width(); ++x) {
                const QColor a = regional.pixelColor(x, y), b = rebuilt.pixelColor(x, y);
                const int    delta = qMax(qAbs(a.red() - b.red()), qMax(qAbs(a.green() - b.green()),
                                                                        qAbs(a.blue() - b.blue())));
                if (delta) {
                    ++different;
                    maxDelta         = qMax(maxDelta, delta);
                    differenceBounds = differenceBounds.united(QRect(x, y, 1, 1));
                }
            }
        QVERIFY2(maxDelta <= 1, qPrintable(QString("%1 pixels differ, max %2, bounds %3,%4 %5x%6")
                                               .arg(different)
                                               .arg(maxDelta)
                                               .arg(differenceBounds.x())
                                               .arg(differenceBounds.y())
                                               .arg(differenceBounds.width())
                                               .arg(differenceBounds.height())));
    }
    void blurAdjustmentUsesRegionalCompositeWithoutChangingResult()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Document d;
        QVERIFY(d.newDocument(256, 192, true));
        d.setColor(Qt::black);
        d.setBrushSize(24);
        d.beginStroke(64, 96);
        d.endStroke();
        d.addAdjustmentLayer("gaussianBlur");
        (void)d.composite();
        d.setActiveLayer(0);
        d.setColor(Qt::red);
        d.setBrushSize(18);
        d.beginStroke(176, 96);
        d.endStroke();
        const QImage regional = d.composite();

        const auto url = QUrl::fromLocalFile(dir.filePath("regional-blur.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        QCOMPARE(loaded.composite(), regional);
    }
    void selectionDefinesAdjustmentMaskLikePhotoshop()
    {
        Document d;
        QVERIFY(d.newDocument(20, 20));
        d.setTool("select");
        d.beginStroke(5, 5);
        d.continueStroke(14, 14);
        d.endStroke();
        d.addAdjustmentLayer("invert");
        QCOMPARE(d.maskImage(1).pixelColor(8, 8).red(), 255);
        QCOMPARE(d.maskImage(1).pixelColor(1, 1).red(), 0);
        QCOMPARE(d.composite().pixelColor(8, 8), QColor(Qt::black));
        QCOMPARE(d.composite().pixelColor(1, 1), QColor(Qt::white));
    }
    void allPhotoshopBlendModesAreSelectable()
    {
        Document d;
        QVERIFY(d.newDocument(4, 4));
        d.addLayer();
        for (int mode = 0; mode <= 26; ++mode) {
            d.setLayerBlend(1, mode);
            const auto layers = d.layers();
            QCOMPARE(layers.first().toMap().value("blend").toInt(), mode);
            QVERIFY(!d.composite().isNull());
        }
    }
    void advancedLayersSurviveProjectRoundTrip()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Document d;
        QVERIFY(d.newDocument(20, 16));
        d.addLayerMask(true);
        d.setEditingMask(false);
        d.addAdjustmentLayer("posterize");
        d.beginLayerPreview();
        d.previewLayerParameter("levels", 6);
        d.finishLayerPreview();
        d.addFrequencySeparation(5);
        d.setLayerBlend(d.activeLayer(), 8);
        const QImage expected = d.composite();
        const auto   url      = QUrl::fromLocalFile(dir.filePath("advanced.pcr"));
        QVERIFY(d.saveProject(url));
        Document loaded;
        QVERIFY(loaded.openFile(url));
        QCOMPARE(loaded.layers(), d.layers());
        QCOMPARE(loaded.composite(), expected);
        QVERIFY(!loaded.maskImage(0).isNull());
    }
    void sparseWholeLayerMoveMatchesNativePainter()
    {
        for (int bits : {8, 16})
            for (bool copy : {false, true})
                for (const QPoint offset : {QPoint(17, 19), QPoint(273, 309), QPoint(-270, -290),
                                            QPoint(256, 256), QPoint(2000, 2000)}) {
                    Document d;
                    QVERIFY(d.newDocument(1031, 1037, true, bits));
                    d.setShapeNewLayer(false);
                    d.setTool("star");
                    d.setShapeStrokeColor(QColor(20, 170, 70, 130));
                    d.setShapeFillColor(QColor::fromRgba64(25000, 13000, 40000, 37000));
                    d.setShapeStrokeWidth(4);
                    d.beginStroke(240, 240);
                    d.continueStroke(290, 295);
                    d.endStroke();
                    d.setTool("brush");
                    d.setBrushSize(10);
                    d.setColor(QColor::fromRgba64(50000, 10000, 20000, 17));
                    d.beginStroke(500, 600);
                    d.endStroke();
                    const QImage before = d.layerImage(0);
                    PixelPlane   reference(before);
                    QVERIFY(PhotoCrap::Tools::canMoveLayerTiled(reference, before.size()));
                    QImage   expected = ImageUtils::blank(before.size(), before.format());
                    QPainter painter(&expected);
                    painter.drawImage(offset, before);
                    painter.end();
                    const int history = d.historyIndex();
                    d.setTool("move");
                    d.beginStroke(100, 100, copy);
                    d.continueStroke(410, 410);
                    d.continueStroke(100 + offset.x(), 100 + offset.y());
                    QSignalSpy layers(&d, &Document::layersChanged);
                    QSignalSpy thumbnails(&d, &Document::thumbnailsChanged);
                    d.endStroke();
                    QCOMPARE(d.layers().size(), copy ? 2 : 1);
                    QCOMPARE(d.layerImage(d.activeLayer()), expected);
                    QCOMPARE(d.historyIndex(), history + 1);
                    QCOMPARE(thumbnails.size(), 1);
                    QCOMPARE(layers.size(), copy ? 1 : 0);
                    if (copy)
                        QCOMPARE(d.layerImage(0), before);
                    d.undo();
                    QCOMPARE(d.layers().size(), 1);
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(d.activeLayer()), expected);
                }
        for (const auto format :
             {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA64_Premultiplied}) {
            QImage opaque(1, 1, format);
            opaque.fill(Qt::white);
            QVERIFY(PhotoCrap::Tools::canMoveLayerTiled(PixelPlane(opaque), {6000, 4000}));
            opaque.fill(QColor::fromRgba64(10000, 20000, 30000, 1));
            if (format == QImage::Format_RGBA64_Premultiplied)
                QVERIFY(PhotoCrap::Tools::canMoveLayerTiled(PixelPlane(opaque), {6000, 4000}));
        }
    }
    void sparseLayerMovePreservesMappedNativeEdgePixels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ScratchImageCache cache({directory.path(), 8 * 1024 * 1024, 0});
        QImage            edge(513, 513, QImage::Format_RGBA64_Premultiplied);
        edge.fill(Qt::transparent);
        edge.setColorSpace(QColorSpace::DisplayP3);
        edge.setPixelColor(512, 512, QColor::fromRgba64(50000, 20000, 40000, 17));
        PixelPlane source(edge);
        QVERIFY(source.offload(cache));
        cache.clear();
        QVERIFY(PhotoCrap::Tools::canMoveLayerTiled(source, edge.size()));
        for (const auto offset : {QPoint(-1, -1), QPoint(-256, -256), QPoint(2, 2),
                                  QPoint(std::numeric_limits<int>::max(), 0)}) {
            const auto result = PhotoCrap::Tools::moveLayerTiled(source, edge.size(), offset);
            QVERIFY(result.valid);
            QImage expected = ImageUtils::blank(edge.size(), edge.format());
            expected.setColorSpace(edge.colorSpace());
            if (offset.x() < edge.width()) {
                QPainter painter(&expected);
                painter.drawImage(offset, edge);
            }
            QCOMPARE(result.image.region(edge.rect()), expected);
            QCOMPARE(result.image.colorSpace(), edge.colorSpace());
            QCOMPARE(QImage(source), edge);
        }
        edge.setDevicePixelRatio(2);
        QVERIFY(!PhotoCrap::Tools::canMoveLayerTiled(PixelPlane(edge), edge.size()));
        QImage dense(1031, 1037, QImage::Format_ARGB32_Premultiplied);
        dense.fill(Qt::red);
        dense.setPixelColor(0, 0, Qt::transparent);
        QVERIFY(PhotoCrap::Tools::canMoveLayerTiled(PixelPlane(dense), dense.size()));
    }
    void denseWholeLayerMovesMatchNativePainter()
    {
        QTemporaryDir directory;
        for (int bits : {8, 16})
            for (bool opaque : {false, true}) {
                QImage source(517, 523,
                              bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                         : QImage::Format_ARGB32_Premultiplied);
                for (int y = 0; y < source.height(); ++y)
                    for (int x = 0; x < source.width(); ++x)
                        source.setPixelColor(
                            x, y,
                            QColor::fromRgba64(ushort(x * 197 + y * 11), ushort(y * 257 + x * 17),
                                               ushort(x * 73 + y * 97),
                                               opaque ? 65535
                                                      : ushort(10000 + (x * 17 + y * 23) % 55536)));
                const auto path = directory.filePath("dense.png");
                QVERIFY(source.save(path));
                for (bool copy : {false, true})
                    for (const QPoint offset :
                         {QPoint(13, 17), QPoint(-273, -271), QPoint(256, 256), QPoint(900, 900)}) {
                        Document d;
                        QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
                        const auto before   = d.layerImage(0);
                        auto       expected = ImageUtils::blank(before.size(), before.format());
                        QPainter   painter(&expected);
                        painter.drawImage(offset, before);
                        painter.end();
                        const auto history = d.historyIndex();
                        d.setTool("move");
                        d.beginStroke(20, 20, copy);
                        d.continueStroke(20 + offset.x(), 20 + offset.y());
                        d.endStroke();
                        QCOMPARE(d.layerImage(d.activeLayer()), expected);
                        QCOMPARE(d.layers().size(), copy ? 2 : 1);
                        QCOMPARE(d.historyIndex(), history + 1);
                        d.undo();
                        QCOMPARE(d.layerImage(0), before);
                        d.redo();
                        QCOMPARE(d.layerImage(d.activeLayer()), expected);
                    }
            }
        QImage edge(513, 513, QImage::Format_RGBA64_Premultiplied);
        edge.setColorSpace(QColorSpace::SRgb);
        edge.fill(Qt::white);
        edge.setPixelColor(512, 512, QColor::fromRgba64(50000, 20000, 40000, 17));
        const auto moved =
            PhotoCrap::Tools::moveLayerTiled(PixelPlane(edge), edge.size(), {-1, -1});
        QVERIFY(moved.valid);
        QImage   expected = ImageUtils::blank(edge.size(), edge.format());
        QPainter painter(&expected);
        painter.drawImage(-1, -1, edge);
        painter.end();
        QCOMPARE(moved.image.region(edge.rect()), expected);
    }

    void uniformWholeLayerMoveKeepsOnlyBorderTiles()
    {
        for (int bits : {8, 16}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, false, bits));
            const auto history = d.historyIndex();
            d.setTool("move");
            d.beginStroke(100, 100);
            d.continueStroke(103, 105);
            const auto plane = d.gpuLayerStack().layers.first().image;
            QCOMPARE(plane.region({0, 0, 1, 1}).pixelColor(0, 0).alpha(), 0);
            QCOMPARE(plane.region({200, 200, 1, 1}).pixelColor(0, 0), QColor(Qt::white));
            QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() <=
                    48LL * 256 * 256 * (bits == 16 ? 8 : 4));
            d.continueStroke(100, 100);
            d.endStroke();
            QCOMPARE(d.historyIndex(), history);
            QCOMPARE(d.memoryUsage()["tileHeapBytes"].toLongLong(), qint64(0));
        }
    }

    void sparseWholeLayerMoveStaysCompactAtTwentyFourMegapixels()
    {
        for (int bits : {8, 16})
            for (bool copy : {false, true}) {
                Document d;
                QVERIFY(d.newDocument(6000, 4000, true, bits));
                d.setColor(Qt::red);
                d.setBrushHardness(1);
                d.setBrushSize(10);
                d.beginStroke(110, 110);
                d.endStroke();
                const auto   before    = d.memoryUsage()["layerBytes"].toLongLong();
                const auto   history   = d.historyIndex();
                const qint64 tileBytes = 256LL * 256 * bits / 2;
                d.setTool("move");
                d.beginStroke(110, 110, copy);
                d.continueStroke(5110, 3110);
                d.continueStroke(3110, 1110);
                QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= before + tileBytes);
                QVERIFY(d.memoryUsage()["tileHeapBytes"].toLongLong() <= 6 * tileBytes);
                d.cancelStroke();
                QCOMPARE(d.layers().size(), 1);
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), before);
                QCOMPARE(d.historyIndex(), history);
                d.beginStroke(110, 110, copy);
                d.continueStroke(5110, 3110);
                d.endStroke();
                const auto moved = d.memoryUsage()["layerBytes"].toLongLong();
                QVERIFY(moved <= before + tileBytes);
                d.undo();
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), before);
                d.redo();
                QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), moved);
            }
    }
    void movingSelectionMatchesFullImagePainter()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCryptographicHash pixels(QCryptographicHash::Sha256);
        for (int bits : {8, 16})
            for (int selection : {0, 1, 2})
                for (bool copy : {false, true}) {
                    QImage source(527, 539,
                                  bits == 16 ? QImage::Format_RGBA64 : QImage::Format_ARGB32);
                    for (int y = 0; y < source.height(); ++y)
                        for (int x = 0; x < source.width(); ++x)
                            source.setPixelColor(
                                x, y,
                                QColor::fromRgba64(ushort(x * 113), ushort(y * 107),
                                                   ushort((x + y) * 83),
                                                   ushort(30000 + (x * y) % 35000)));
                    const auto path = directory.filePath("move.png");
                    QVERIFY(source.save(path));
                    Document d;
                    d.setSelectionAntialias(false); // Preserve the binary-selection reference.
                    QVERIFY(d.openFile(QUrl::fromLocalFile(path)));
                    d.setTool(selection == 0 ? "select" : "ellipticalSelect");
                    d.beginStroke(235, 233);
                    d.continueStroke(293, 295);
                    d.endStroke();
                    if (selection == 2)
                        d.modifySelection("feather", 4);
                    const QImage before = d.layerImage(0);
                    const QRect  bounds = d.selection();
                    const QPoint offset(36, -18);
                    QImage       expected = before.copy();
                    QImage       selected = ImageUtils::blank(bounds.size(), before.format());
                    QPainter     selectedPainter(&selected);
                    selectedPainter.setClipRegion(
                        d.selectionRegion().translated(-bounds.topLeft()));
                    selectedPainter.drawImage(-bounds.topLeft(), before);
                    selectedPainter.end();
                    SelectionCoverage::attenuate(selected, d.selectionMask(), bounds.topLeft());
                    QPainter painter(&expected);
                    if (!copy) {
                        painter.setClipRegion(d.selectionRegion());
                        if (selection != 2) {
                            painter.setCompositionMode(QPainter::CompositionMode_Clear);
                            painter.fillRect(expected.rect(), Qt::transparent);
                        } else {
                            QImage removal(bounds.size(), before.format());
                            removal.fill(Qt::white);
                            SelectionCoverage::attenuate(removal, d.selectionMask(),
                                                         bounds.topLeft());
                            painter.setCompositionMode(QPainter::CompositionMode_DestinationOut);
                            painter.drawImage(bounds.topLeft(), removal);
                        }
                        painter.setClipping(false);
                    }
                    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                    painter.drawImage(bounds.topLeft() + offset, selected);
                    painter.end();
                    d.setTool("move");
                    const int history = d.historyIndex();
                    d.beginStroke(250, 250, copy);
                    d.continueStroke(262, 266);
                    d.continueStroke(286, 232);
                    d.endStroke();
                    QCOMPARE(d.layerImage(0), expected);
                    QCOMPARE(d.historyIndex(), history + 1);
                    QCOMPARE(d.layers().size(), 1);
                    pixels.addData(
                        QByteArrayView(reinterpret_cast<const char *>(expected.constBits()),
                                       expected.sizeInBytes()));
                    d.undo();
                    QCOMPARE(d.layerImage(0), before);
                    d.redo();
                    QCOMPARE(d.layerImage(0), expected);
                }
        qInfo() << "Move selected pixels, twelve combinations" << pixels.result().toHex();
    }
    void smallSelectedMoveDoesNotAllocateTheDistanceBetweenItsRegions()
    {
        for (bool copy : {false, true}) {
            Document d;
            QVERIFY(d.newDocument(6000, 4000, true, 16));
            d.setColor(Qt::blue);
            d.setBrushSize(10);
            d.setBrushHardness(1);
            d.beginStroke(110, 110);
            d.endStroke();
            d.setTool("select");
            d.beginStroke(100, 100);
            d.continueStroke(132, 128);
            d.endStroke();
            const int  history = d.historyIndex();
            const auto bytes   = d.memoryUsage()["layerBytes"].toLongLong();
            d.setTool("move");
            d.beginStroke(110, 110, copy);
            d.continueStroke(5110, 3110);
            QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= bytes + 256LL * 256 * 8);
            d.continueStroke(3110, 1110);
            QVERIFY(d.memoryUsage()["layerBytes"].toLongLong() <= bytes + 256LL * 256 * 8);
            d.cancelStroke();
            QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), bytes);
            QCOMPARE(d.historyIndex(), history);
            QCOMPARE(d.selection(), QRect(100, 100, 33, 29));
            d.beginStroke(110, 110, copy);
            d.continueStroke(5110, 3110);
            QSignalSpy thumbnails(&d, &Document::thumbnailsChanged);
            d.endStroke();
            QCOMPARE(thumbnails.size(), 1);
            QCOMPARE(d.selection(), QRect(5100, 3100, 33, 29));
            QCOMPARE(d.historyIndex(), history + 1);
            const auto movedBytes = d.memoryUsage()["layerBytes"].toLongLong();
            d.undo();
            QCOMPARE(d.selection(), QRect(100, 100, 33, 29));
            QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), bytes);
            d.redo();
            QCOMPARE(d.selection(), QRect(5100, 3100, 33, 29));
            QCOMPARE(d.memoryUsage()["layerBytes"].toLongLong(), movedBytes);
        }
    }
    void selectedMoveClearsEarlierPreviewsAndPreservesClippedSelectionHistory()
    {
        for (bool copy : {false, true}) {
            Document d;
            QVERIFY(d.newDocument(523, 531, true, 16));
            d.setShapeNewLayer(false);
            d.setTool("rectangle");
            d.setShapeStrokeEnabled(false);
            d.setShapeFillColor(Qt::red);
            d.beginStroke(100, 100);
            d.continueStroke(132, 128);
            d.endStroke();
            d.setTool("select");
            d.beginStroke(100, 100);
            d.continueStroke(132, 128);
            d.endStroke();
            d.setTool("move");
            d.beginStroke(110, 110, copy);
            d.continueStroke(410, 410);
            QVERIFY(d.composite().pixelColor(410, 410).alpha() > 0);
            d.continueStroke(310, 310);
            QCOMPARE(d.composite(), d.layerImage(0));
            QCOMPARE(d.composite().pixelColor(410, 410).alpha(), 0);
            QVERIFY(d.composite().pixelColor(310, 310).alpha() > 0);
            d.cancelStroke();
            const QImage before  = d.composite();
            const int    history = d.historyIndex();
            d.beginStroke(110, 110, copy);
            d.continueStroke(2000, 2000);
            d.endStroke();
            QVERIFY(!d.hasSelection());
            QCOMPARE(d.historyIndex(), history + 1);
            QCOMPARE(d.composite().pixelColor(110, 110).alpha(), copy ? 255 : 0);
            d.undo();
            QCOMPARE(d.composite(), before);
            QCOMPARE(d.selection(), QRect(100, 100, 33, 29));
        }
    }
    void moveSelectionAndCancel()
    {
        Document d;
        d.newDocument(32, 32, true);
        d.setColor(Qt::red);
        d.setBrushSize(4);
        d.beginStroke(6, 6);
        d.endStroke();
        d.setTool("select");
        d.beginStroke(2, 2);
        d.continueStroke(10, 10);
        d.endStroke();
        d.setTool("move");
        d.beginStroke(6, 6);
        d.continueStroke(16, 16);
        d.endStroke();
        QCOMPARE(d.composite().pixelColor(6, 6).alpha(), 0);
        QCOMPARE(d.composite().pixelColor(16, 16), QColor(Qt::red));
        QCOMPARE(d.selection().topLeft(), QPoint(12, 12));
        d.deselect();
        const QImage before = d.composite();
        d.setTool("brush");
        d.beginStroke(25, 25);
        d.cancelStroke();
        QCOMPARE(d.composite(), before);
    }
    void failedSaveDoesNotMarkClean()
    {
        Document d;
        d.newDocument(8, 8);
        d.addLayer();
        QVERIFY(d.modified());
        QVERIFY(!d.saveProject(QUrl::fromLocalFile("/missing-directory-photocrap/project.pcr")));
        QVERIFY(d.modified());
    }
};
QTEST_MAIN(DocumentTest)
#include "DocumentTest.moc"
