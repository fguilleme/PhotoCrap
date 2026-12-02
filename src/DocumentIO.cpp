#include "Document.h"
#include "DocumentStorage.h"
#include "filters/PhotoDenoise.h"
#include "ImageUtils.h"
#include "ai/AiImageTypes.h"
#include "ai/SurfaceGeometry.h"
#include "masks/VectorMask.h"
#include "model3d/Model3D.h"
#include "shapes/ShapeLayer.h"
#include "storage/BinaryProject.h"
#include "storage/ProjectPayloadDevice.h"
#include "storage/ProjectPng.h"
#include "storage/ProjectPreview.h"
#include "storage/ProjectReadIndex.h"
#include "storage/PsdReader.h"
#include "storage/ProjectWriteDevice.h"
#include "storage/StreamingImageWriter.h"
#include "storage/WebpExport.h"
#include "text/TextLayer.h"
#include "tools/GradientRaster.h"

#include <QBuffer>
#include <QCache>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QtConcurrentRun>
#include <algorithm>
#include <limits>
#include <new>

namespace
{
static_assert(PhotoCrap::Model3D::MaxFileBytes <= PhotoCrap::Storage::MaxOriginalBytes);
constexpr qint64 MaxProjectBytes = 256LL * 1024 * 1024;

QString localPath(const QUrl &_url)
{
    return _url.isLocalFile() ? _url.toLocalFile() : QString{};
}
} // namespace

bool Document::newDocument(int _w, int _h, bool _transparent, int _bits)
{
    if ((_bits != 8 && _bits != 16) || !validSize(_w, _h))
        return false;
    QImage image = ImageUtils::blank({1, 1}, _bits == 16 ? QImage::Format_RGBA64_Premultiplied
                                                         : QImage::Format_ARGB32_Premultiplied);
    if (!_transparent)
        image.fill(Qt::white);
    Layer layer{tr("Arrière-plan"), QImage{}};
    layer.image = PixelPlane::uniform({_w, _h}, image);
    if (layer.image.isNull())
        return fail(tr("Allocation des pixels impossible."));
    m_channelBits = _bits;
    m_size        = {_w, _h};
    m_layers      = {layer};
    m_active      = 0;
    m_name        = tr("Sans titre");
    m_projectUrl  = QUrl{};
    resetHistory(true);
    return true;
}
QImage Document::readImage(const QString &_path, bool denoiseRaw)
{
    if (PhotoCrap::Psd::isFile(_path)) {
        auto result = PhotoCrap::Psd::read(_path, true, [this](int n, int total) {
            return operationStep(n, total);
        });
        if (!result.error.isEmpty())
            fail(result.error);
        return result.layers.isEmpty() ? QImage{} : QImage(result.layers.first().image);
    }
    if (RawImageReader::isRawFile(_path)) {
        const auto result = RawImageReader::read(_path, m_backgroundCancel, denoiseRaw);
        if (result.image.isNull())
            fail(result.error);
        return result.image;
    }
    if (!operationStep(0, 4))
        return {};
    QImageReader reader(_path);
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    if (!size.isValid() || !validSize(size.width(), size.height())) {
        if (!size.isValid())
            fail(tr("Format non reconnu ou image illisible."));
        return {};
    }
    if (!operationStep(1, 4))
        return {};
    QImage image = reader.read();
    if (image.isNull()) {
        fail(reader.errorString());
        return {};
    }
    if (!operationStep(2, 4))
        return {};
    if (image.colorSpace().isValid())
        image.convertToColorSpace(QColorSpace::SRgb);
    else
        image.setColorSpace(QColorSpace::SRgb);
    if (!operationStep(3, 4))
        return {};
    image.convertTo(ImageUtils::workingFormat(image));
    return operationStep(4, 4) ? image : QImage{};
}
bool Document::openFile(const QUrl &url)
{
    QStringList details;
    const bool opened = openFileWithReport(url, details);
    if (opened && !details.isEmpty())
        emit psdImportReport(QFileInfo(url.toLocalFile()).fileName(), layerCount(), details);
    return opened;
}
bool Document::openFileWithReport(const QUrl &_url, QStringList &details)
{
    const QString path = localPath(_url);
    if (path.isEmpty())
        return fail(tr("Choisissez un fichier local."));
    if (QFileInfo(path).suffix().compare("pcr", Qt::CaseInsensitive) == 0)
        return loadProject(path);
    if (PhotoCrap::Psd::isFile(path)) {
        auto result = PhotoCrap::Psd::read(path, false, [this](int n, int total) {
            return operationStep(n, total);
        });
        if (!result.error.isEmpty())
            return fail(result.error);
        if (result.layers.isEmpty())
            return false;
        PreparedPlaneBudget budget;
        const auto format = result.bits == 16 ? QImage::Format_RGBA64_Premultiplied :
                                                QImage::Format_ARGB32_Premultiplied;
        for (auto &layer : result.layers)
            if (!prepareNativePlane(layer.image, format, budget) ||
                !prepareNativePlane(layer.mask, QImage::Format_Grayscale8, budget))
                return false;
        Snapshot state{};
        state.layers = std::move(result.layers);
        state.active = int(state.layers.size()) - 1;
        state.channelBits = result.bits;
        state.size = result.size;
        adoptFileSnapshot(state, path, false);
        details = std::move(result.notes);
        return true;
    }
    auto image = readImage(path, RawImageReader::denoiseByDefault());
    if (image.isNull())
        return false;
    return adoptDecodedImage(image, _url, false);
}
void Document::prepareOpenedPhoto()
{
    if (!m_projectUrl.isEmpty() || m_layers.size() != 1)
        return;
    // This is the starting state of a photo tab, before the first undoable edit.
    m_layers.first().locked = true;
    setTool(QStringLiteral("move"));
    emit layersChanged();
}

void Document::requestOpenFile(const QUrl &_url, bool denoiseRaw)
{
    const QUrl target = _url;
    if (isRawFile(target)) {
        openRawFile(target, false, denoiseRaw);
        return;
    }
    const QString path = localPath(target);
    if (!path.isEmpty()) {
        const bool project = QFileInfo(path).suffix().compare("pcr", Qt::CaseInsensitive) == 0;
        struct LoadedFile {
            QStringList                        details;
            Snapshot                           state{};
            std::shared_ptr<ScratchImageCache> cache;
        };
        auto loaded = std::make_shared<LoadedFile>();
        // Even a small compressed file can expand to a large native plane.
        // Keep the explicit synchronous-test override, otherwise use a worker.
        if (deferOperation(
                project ? tr("Ouvrir le projet") : tr("Ouvrir l’image"),
                std::numeric_limits<qint64>::max() - 1,
                [target, loaded](Document &_renderer) {
                    loaded->cache = _renderer.m_scratchCache;
                    if (_renderer.openFileWithReport(target, loaded->details))
                        loaded->state = _renderer.snapshot({});
                },
                false,
                [this, path, loaded, target, project] {
                    if (loaded->state.layers.isEmpty())
                        return;
                    const bool reuseCache = m_scratchCache == loaded->cache;
                    adoptFileSnapshot(loaded->state, path, project);
                    // Keep the store behind prepared mappings, unless the user
                    // changed cache settings while decoding was in flight.
                    if (reuseCache)
                        m_scratchCache = loaded->cache;
                    emit fileOpened(target);
                    if (!loaded->details.isEmpty())
                        emit psdImportReport(QFileInfo(path).fileName(), layerCount(), loaded->details);
                },
                false))
            return;
    }
    if (openFile(target))
        emit fileOpened(target);
}
bool Document::isRawFile(const QUrl &_url) const
{
    return _url.isLocalFile() && RawImageReader::isRawFile(_url.toLocalFile());
}
QString Document::rawFilePatterns() const
{
    return RawImageReader::filePatterns();
}
bool Document::openRawFile(const QUrl &_url, bool _asLayer, bool denoise)
{
    if (!isRawFile(_url))
        return fail(tr("Choisissez un fichier RAW local."));
    if (m_rawLoading)
        return fail(tr("Un RAW est déjà en cours de lecture."));
    finishTextEdit();
    endStroke();
    finishLayerPreview();
    if (_asLayer && (!validSize(width(), height(), int(m_layers.size()) + 1) ||
                     !validLayerStorage(width(), height(), 1)))
        return false;
    // Replacing a document does not need to retain its old planes on the worker.
    m_beforeRawLoad        = _asLayer ? snapshot(tr("Importer un calque")) : Snapshot{};
    m_rawUrl               = _url;
    m_rawAsLayer           = _asLayer;
    m_rawSession           = m_documentSession;
    m_rawState             = m_stateId;
    m_rawCancel            = std::make_shared<std::atomic_bool>(false);
    const auto before      = m_beforeRawLoad;
    const auto cache       = m_scratchCache;
    const int  planeRamMiB = m_planeRamMiB;
    const auto tool        = m_tool;
    const auto color       = m_color;
    const auto secondary   = m_secondary;
    const auto cancel      = m_rawCancel;
    const QUrl target      = _url;
    m_rawLoading           = true;
    emit rawLoadingChanged();
    m_rawWatcher.setFuture(QtConcurrent::run(
        [target, cancel, before, cache, planeRamMiB, tool, color, secondary, _asLayer, denoise] {
            PreparedRawResult output;
            output.cache = cache;
            try {
                auto decoded     = RawImageReader::read(target.toLocalFile(), cancel, denoise);
                output.error     = decoded.error;
                output.cancelled = decoded.cancelled || cancel->load();
                if (!output.cancelled && !decoded.image.isNull()) {
                    Document renderer;
                    renderer.m_backgroundWorker = true;
                    renderer.m_backgroundCancel = cancel;
                    renderer.m_tool             = tool;
                    renderer.m_color            = color;
                    renderer.m_secondary        = secondary;
                    if (_asLayer)
                        renderer.restore(before);
                    renderer.m_historyBrushSource = {};
                    renderer.m_undo.clear();
                    renderer.m_redo.clear();
                    renderer.m_scratchCache = cache;
                    renderer.m_planeRamMiB  = planeRamMiB;
                    QObject::connect(&renderer, &Document::errorOccurred, &renderer,
                                     [&output](const QString &message) { output.error = message; });
                    if (renderer.adoptDecodedImage(decoded.image, target, _asLayer) &&
                        !cancel->load()) {
                        decoded.image = {};
                        output.state  = renderer.snapshot({});
                    }
                }
            } catch (const std::bad_alloc &) {
                output.error = tr("Mémoire insuffisante pour terminer l’opération.");
            } catch (...) {
                output.error = tr("Le calcul de l’opération a échoué.");
            }
            output.cancelled = output.cancelled || cancel->load();
            return output;
        }));
    return true;
}
void Document::cancelRawLoad()
{
    if (m_rawCancel)
        m_rawCancel->store(true);
    m_beforeRawLoad = {};
}
void Document::finishRawLoad()
{
    PreparedRawResult result;
    try {
        result = m_rawWatcher.future().takeResult();
    } catch (...) {
        result.error = tr("Mémoire insuffisante pour terminer l’opération.");
    }
    const bool cancelled = result.cancelled || !m_rawCancel || m_rawCancel->load() ||
                           m_rawSession != m_documentSession || m_rawState != m_stateId;
    const QUrl url       = m_rawUrl;
    const bool asLayer   = m_rawAsLayer;
    const auto before    = std::move(m_beforeRawLoad);
    m_beforeRawLoad      = {};
    bool opened          = false;
    if (!cancelled) {
        if (!result.error.isEmpty())
            fail(result.error);
        else if (!result.state.layers.isEmpty()) {
            const bool reuseCache = m_scratchCache == result.cache;
            if (asLayer) {
                {
                    QSignalBlocker blocker(this);
                    restore(result.state);
                }
                commit(before, tr("Importer un calque"));
                emit documentChanged();
                emit canvasSizeChanged();
                emit selectionChanged();
                emit slicesChanged();
                emit penPathsChanged();
            } else
                adoptFileSnapshot(result.state, url.toLocalFile(), false);
            if (reuseCache)
                m_scratchCache = result.cache;
            opened = true;
        }
    }
    m_rawLoading = false;
    m_rawCancel.reset();
    emit rawLoadingChanged();
    emit settingsChanged();
    if (opened && !asLayer)
        emit rawFileOpened(url);
}
bool Document::adoptDecodedImage(const QImage &_image, const QUrl &_url, bool _asLayer)
{
    if (!operationStep(0, 1) || _image.isNull() || !validSize(_image.width(), _image.height()))
        return false;
    if (_asLayer) {
        if (!validSize(width(), height(), int(m_layers.size()) + 1) ||
            !validLayerStorage(width(), height(), 1))
            return false;
        const int bits = qMax(m_channelBits, ImageUtils::is16Bit(_image) ? 16 : 8);
        if (!validLayerStorage(width(), height(), 1, 0, bits))
            return false;
        const auto format =
            bits == 16 ? QImage::Format_RGBA64_Premultiplied : QImage::Format_ARGB32_Premultiplied;
        PixelPlane target;
        if (_image.size() == m_size && _image.devicePixelRatio() == 1.)
            target = _image.convertToFormat(format);
        else {
            target = ImageUtils::blank({1, 1}, format);
            const QPoint origin((width() - _image.width()) / 2, (height() - _image.height()) / 2);
            const QSizeF logicalSize = QSizeF(_image.size()) / _image.devicePixelRatio();
            const QRect  bounds      = QRectF(QPointF(origin), logicalSize)
                                           .toAlignedRect()
                                           .adjusted(-1, -1, 1, 1)
                                           .intersected(QRect(QPoint{}, m_size));
            if (!bounds.isEmpty()) {
                QImage patch = ImageUtils::blank(bounds.size(), format);
                if (patch.isNull())
                    return fail(tr("Allocation des pixels impossible."));
                QPainter painter(&patch);
                painter.drawImage(origin - bounds.topLeft(), _image);
                painter.end();
                if (!target.writeRegion(bounds.topLeft(), patch, m_size))
                    return fail(tr("Allocation des pixels impossible."));
            }
        }
        if (target.isNull() || !operationStep(0, 1))
            return false;
        auto                layers = m_layers;
        PreparedPlaneBudget budget;
        for (auto &layer : layers)
            if (!prepareNativePlane(layer.image, format, budget) ||
                !prepareNativePlane(layer.source, format, budget))
                return false;
        if (!prepareNativePlane(target, format, budget))
            return false;
        edit(tr("Importer un calque"), [&] {
            m_channelBits = bits;
            m_layers      = std::move(layers);
            Layer layer;
            layer.name  = QFileInfo(_url.toLocalFile()).completeBaseName();
            layer.image = std::move(target);
            m_layers.insert(++m_active, std::move(layer));
            selectOnly(m_active);
        });
        return true;
    }
    const QString       path = _url.toLocalFile();
    PixelPlane          pixels(_image);
    PreparedPlaneBudget budget;
    if (!prepareNativePlane(pixels, ImageUtils::workingFormat(_image), budget))
        return false;
    Layer layer;
    layer.name    = QFileInfo(path).completeBaseName();
    layer.image   = std::move(pixels);
    m_channelBits = ImageUtils::is16Bit(_image) ? 16 : 8;
    m_size        = _image.size();
    m_layers      = {std::move(layer)};
    m_active      = 0;
    m_name        = QFileInfo(path).completeBaseName();
    m_projectUrl  = QUrl{};
    resetHistory(false);
    return true;
}
void Document::requestImportLayer(const QUrl &_url, bool denoiseRaw)
{
    const QUrl target = _url;
    if (isRawFile(target)) {
        openRawFile(target, true, denoiseRaw);
        return;
    }
    if (localPath(target).isEmpty()) {
        fail(tr("Choisissez un fichier local."));
        return;
    }
    if (!validSize(width(), height(), int(m_layers.size()) + 1) ||
        !validLayerStorage(width(), height(), 1))
        return;
    if (!deferEdit(tr("Importer un calque"), std::numeric_limits<qint64>::max() - 1,
                   [target](Document &_renderer) { _renderer.importLayer(target); }))
        importLayer(target);
}
bool Document::importLayer(const QUrl &_url, bool denoiseRaw)
{
    if (!validSize(width(), height(), int(m_layers.size()) + 1) ||
        !validLayerStorage(width(), height(), 1))
        return false;
    auto image = readImage(localPath(_url), denoiseRaw);
    if (image.isNull())
        return false;
    return adoptDecodedImage(image, _url, true);
}
void Document::acceptProjectSave(const QString &_path)
{
    m_savedId    = m_contentId;
    m_projectUrl = QUrl::fromLocalFile(_path);
    m_name       = QFileInfo(_path).completeBaseName();
    emit documentChanged();
    emit historyChanged();
    emit statusMessage(tr("Projet enregistré"));
}
void Document::requestSaveProject(const QUrl &_url)
{
    QString path = localPath(_url);
    if (path.isEmpty()) {
        fail(tr("Chemin de sauvegarde invalide."));
        return;
    }
    if (!path.endsWith(".pcr", Qt::CaseInsensitive))
        path += ".pcr";
    const QUrl target = QUrl::fromLocalFile(path);
    if (!deferOperation(
            tr("Enregistrer le projet"), editCost(true),
            [target](Document &_renderer) { _renderer.saveProject(target); }, false,
            [this, path] {
                acceptProjectSave(path);
                const QUrl saved = m_projectUrl;
                emit       projectSaved(saved);
            })) {
        if (saveProject(target)) {
            const QUrl saved = m_projectUrl;
            emit       projectSaved(saved);
        }
    }
}
bool Document::saveProject(const QUrl &_url)
{
    finishTextEdit();
    endStroke();
    if (pixelEditBusy())
        return fail(
            tr("Attendez la fin du traitement ou annulez-le avant de sauvegarder ou exporter."));
    QString path = localPath(_url);
    if (path.isEmpty())
        return fail(tr("Chemin de sauvegarde invalide."));
    if (!path.endsWith(".pcr", Qt::CaseInsensitive))
        path += ".pcr";
    const int total     = qMax(2, int(m_layers.size()) * 3 + 1);
    int       completed = 0;
    if (!operationStep(0, total))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return fail(file.errorString());
    const auto preview      = PhotoCrap::Preview::encode(projectPreview(), m_size, m_channelBits);
    const auto previewBytes = QByteArray::fromBase64(preview.value("image").toString().toLatin1());
    PhotoCrap::Storage::BinaryProjectWriter archive(
        file, previewBytes, [&] { return operationStep(completed, total); });
    const auto compactAi = [&](const Layer &_layer) {
        return _layer.kind == "pixel" && _layer.aiSource &&
               _layer.aiSource->matches(_layer.image, m_size, m_channelBits);
    };
    const bool originalAiImages = std::any_of(m_layers.cbegin(), m_layers.cend(), compactAi);
    // Empty named paths need the new reader; keep ordinary documents readable
    // by v9 applications, whose path decoder requires at least one anchor.
    const bool  emptyPaths = std::any_of(m_penPaths.cbegin(), m_penPaths.cend(),
                                         [](const PenPath &path) { return path.points.isEmpty(); });
    const bool  shapes     = std::any_of(m_layers.cbegin(), m_layers.cend(),
                                         [](const Layer &layer) { return layer.kind == "shape"; });
    const bool gradients = std::any_of(m_layers.cbegin(), m_layers.cend(),
                                      [](const Layer &layer) { return layer.adjustmentType == "gradientFill"; });
    const bool  vectors =
        std::any_of(m_layers.cbegin(), m_layers.cend(), PhotoCrap::Masks::hasVector);
    const bool  models = std::any_of(m_layers.cbegin(), m_layers.cend(),
                                    [](const Layer &layer) { return bool(layer.model3D); });
    const bool  surfacePaint =
        std::any_of(m_layers.cbegin(), m_layers.cend(),
                    [](const Layer &layer) { return !layer.surfaceNormals.isNull(); });
    const bool paintedModels =
        std::any_of(m_layers.cbegin(), m_layers.cend(),
                    [](const Layer &layer) { return !layer.modelPaint.isEmpty(); });
    const bool relighting = std::any_of(m_layers.cbegin(), m_layers.cend(), [](const Layer &layer) {
        return layer.adjustmentType == "relight";
    });
    const bool groupFeatures =
        std::any_of(m_layers.cbegin(), m_layers.cend(), [](const Layer &layer) {
            return layer.kind == "group" &&
                   (!layer.parentGroupId.isEmpty() || !layer.mask.isNull() || layer.opacity != 1.);
        });
    QJsonObject root{{"format", "PhotoCrap"},
                     {"version", groupFeatures      ? 19
                                 : relighting       ? 18
                                 : paintedModels    ? 17
                                 : surfacePaint     ? 16
                                 : models           ? 15
                                 : vectors          ? 14
                                 : originalAiImages ? 13
                                 : gradients        ? 12
                                 : shapes           ? 11
                                 : emptyPaths       ? 10
                                                    : 9},
                     {"width", width()},
                     {"height", height()},
                     {"activeLayer", m_active}};
    root["channelBits"] = m_channelBits;
    QVector<PenPath> savedPaths;
    int              savedActivePath = -1;
    for (int i = 0; i < m_penPaths.size(); ++i) {
        if (!m_penPaths[i].shapeLayerId.isEmpty() || !m_penPaths[i].maskLayerId.isEmpty())
            continue;
        if (i == m_activePenPath)
            savedActivePath = int(savedPaths.size());
        savedPaths.append(m_penPaths[i]);
    }
    root["penPaths"]      = PenGeometry::encode(savedPaths);
    root["activePenPath"] = savedActivePath;
    QJsonArray slices;
    for (const auto &rect : m_slices)
        slices.append(QJsonObject{
            {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()}});
    root["slices"] = slices;
    QJsonArray savedLayers;
    for (const auto &layer : m_layers) {
        if (!operationStep(completed, total))
            return false;
        QJsonObject metadata{{"name", layer.name},
                             {"visible", layer.visible},
                             {"locked", layer.locked},
                             {"opacity", layer.opacity},
                             {"blend", layer.blend},
                             {"kind", layer.kind},
                             {"adjustmentType", layer.adjustmentType},
                             {"parameters", QJsonObject::fromVariantMap(layer.parameters)},
                             {"compactPixels", !layer.image.isNull() && layer.image.isUniform()},
                             {"compactMask", !layer.mask.isNull() && layer.mask.isUniform()},
                             {"maskEnabled", layer.maskEnabled},
                             {"clippingMask", layer.clippingMask},
                             {"groupId", layer.groupId},
                             {"parentGroupId", layer.parentGroupId},
                             {"groupCollapsed", layer.groupCollapsed}};
        const bool  useOriginal = compactAi(layer);
        if (useOriginal) {
            metadata["compactPixels"] = false;
            const auto bounds    = layer.aiSource->bounds;
            metadata["aiRaster"] = QJsonObject{{"version", 1},
                                               {"x", bounds.x()},
                                               {"y", bounds.y()},
                                               {"width", bounds.width()},
                                               {"height", bounds.height()}};
        }
        const int pixels =
            useOriginal ? archive.original(layer.aiSource->encoded) : archive.plane(layer.image);
        ++completed;
        const int mask = archive.plane(layer.mask);
        ++completed;
        const int source = archive.plane(layer.source);
        ++completed;
        if ((!layer.image.isNull() && pixels < 0) || (!layer.mask.isNull() && mask < 0) ||
            (!layer.source.isNull() && source < 0))
            return fail(tr("Impossible d’encoder les données du calque."));
        if (layer.model3D) {
            const int model = archive.original(PhotoCrap::Model3D::encoded(*layer.model3D));
            if (model < 0)
                return fail(tr("Impossible d’encoder le modèle 3D."));
            metadata["model3d"] = model;
            if (!layer.modelPaint.isEmpty()) {
                const int paint =
                    archive.original(PhotoCrap::Model3D::encodePaint(layer.modelPaint));
                if (paint < 0)
                    return fail(tr("Impossible d’enregistrer la peinture 3D."));
                metadata["modelPaint"] = paint;
            }
        }
        if (!layer.surfaceNormals.isNull()) {
            QByteArray bytes;
            QBuffer    buffer(&bytes);
            if (!buffer.open(QIODevice::WriteOnly) || !layer.surfaceNormals.save(&buffer, "PNG"))
                return fail(tr("Impossible d’enregistrer les normales de surface."));
            const int payload = archive.original(bytes);
            if (payload < 0)
                return fail(tr("Impossible d’enregistrer les normales de surface."));
            const auto &map            = layer.surfaceNormalTransform;
            metadata["surfaceNormals"] = QJsonObject{
                {"png", payload},
                {"width", layer.surfaceNormalCanvas.width()},
                {"height", layer.surfaceNormalCanvas.height()},
                {"transform", QJsonArray{map.m11(), map.m12(), map.m13(), map.m21(), map.m22(),
                                         map.m23(), map.m31(), map.m32(), map.m33()}}};
        }
        metadata["png"]    = pixels;
        metadata["mask"]   = mask;
        metadata["source"] = source;
        savedLayers.append(metadata);
    }
    root["layers"] = savedLayers;
    if (!archive.finish(root))
        return fail(tr("Impossible d’écrire le projet binaire."));
    if (!operationStep(completed, total) || !beginOperationPublication())
        return false;
    operationStep(total, total);
    if (!file.commit())
        return fail(file.errorString());
    acceptProjectSave(path);
    return true;
}
bool Document::loadProject(const QString &_path)
{
    if (!operationStep(0, 2))
        return false;
    QFile file(_path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(file.errorString());
    const bool binary = file.peek(8) == QByteArray(PhotoCrap::Storage::BinaryHeader::Magic, 8);
    if (file.size() > (binary ? 8LL * 1024 * 1024 * 1024 : MaxProjectBytes))
        return fail(tr("Projet trop volumineux."));
    ProjectReadIndex index;
    if (!index.read(file, [this] { return operationStep(0, 1); }))
        return fail(tr("Projet PhotoCrap invalide ou version non prise en charge."));
    if (!operationStep(0, 2))
        return false;
    const auto root    = index.metadata;
    const int  version = root["version"].toInt();
    if (root["format"] != "PhotoCrap" || version < 1 || version > 19)
        return fail(tr("Projet PhotoCrap invalide ou version non prise en charge."));
    const int   w = root["width"].toInt(), h = root["height"].toInt();
    const auto &array = index.layers;
    const int   bits  = version >= 6 ? root["channelBits"].toInt() : 8;
    if (bits != 8 && bits != 16)
        return fail(tr("Profondeur de projet invalide."));
    const auto format =
        bits == 16 ? QImage::Format_RGBA64_Premultiplied : QImage::Format_ARGB32_Premultiplied;
    if (!validSize(w, h, int(array.size())))
        return false;
    int colors = 0, masks = 0;
    qint64 tiledColors = 0;
    QVector<ProjectReadIndex::LayerEntry> entries;
    entries.reserve(array.size());
    // Reserve the complete logical storage before decoding any pixel. The
    // preflight parses one envelope at a time and immediately releases it.
    for (int layerIndex = 0; layerIndex < array.size(); ++layerIndex) {
        bool valid = false;
        auto entry = index.layer(layerIndex, valid);
        if (!valid)
            return fail(tr("Projet PhotoCrap invalide ou version non prise en charge."));
        const auto color = entry.payload("png");
        if (color.size && !(version >= 7 && entry.metadata["compactPixels"].toBool())) {
            if (color.binary)
                tiledColors += index.archive.colorReservation(color.plane, QSize(w, h), bits);
            else
                ++colors;
        }
        colors += entry.payload("source").size > 0;
        masks += entry.payload("mask").size > 0 &&
                 !(version >= 7 && entry.metadata["compactMask"].toBool());
        entries.append(std::move(entry));
    }
    if (!validStorageBytes(tiledColors + DocumentStorage::estimateBytes(w, h, colors, masks, bits)))
        return false;
    QVector<Layer>                                                           layers;
    QHash<QPair<int, int>, std::shared_ptr<const PhotoCrap::Model3D::Asset>> models;
    QHash<int, QImage>                                                       normalMaps;
    qint64 normalBytes = tiledColors + DocumentStorage::estimateBytes(w, h, colors, masks, bits);
    qsizetype                                                                modelBytes = 0;
    QVariantMap                                                              sceneLight;
    PreparedPlaneBudget                                                      budget;
    // Duplicated layers and frequency bands can serialize identical PNGs.
    // Include the native target format: the same PNG used as colour and as a
    // grayscale mask must not share their differently converted pixels.
    QHash<QByteArray, PixelPlane> planes;
    int                           completed = 1;
    const int                     total     = 3 * int(array.size()) + 2;
    for (auto &stored : entries) {
        if (!operationStep(completed, total))
            return false;
        const auto  entry  = std::move(stored);
        const auto &object = entry.metadata;
        QString decodeError;
        auto        decode = [&](ProjectReadIndex::Payload _payload, QImage::Format _format,
                                 bool _compact = false) -> PixelPlane {
            if (!operationStep(++completed, total) || !_payload.size || !decodeError.isEmpty())
                return {};
            if (_payload.binary) {
                const QSize expected = _compact ? QSize(1, 1) : QSize(w, h);
                auto        plane    = index.archive.plane(_payload.plane, expected, _format);
                if (plane.isNull() || !plane.freeze() ||
                    !prepareNativePlane(plane, _format, budget))
                    decodeError = tr("Plan binaire corrompu ou allocation impossible.");
                return plane;
            }
            ProjectPayloadDevice buffer(file, _payload,
                                        [&] { return operationStep(completed, total); });
            QCryptographicHash   hash(QCryptographicHash::Sha256);
            if (!buffer.isOpen() || !hash.addData(&buffer) || buffer.failed())
                return {};
            const QSize      size = _compact ? QSize(1, 1) : QSize(w, h);
            const QByteArray key =
                QByteArray::number(int(_format)) + (_compact ? 'c' : 'd') + ':' + hash.result();
            if (auto found = planes.constFind(key); found != planes.cend())
                return operationStep(completed, total) ? found.value() : PixelPlane{};
            if (!buffer.rewind())
                return {};
            using PhotoCrap::Storage::ProjectPngRead;
            PixelPlane plane;
            const auto streamed = qint64(size.width()) * size.height() >= 4LL * 1024 * 1024
                                      ? PhotoCrap::Storage::readProjectPng(
                                            buffer, size, _format, plane,
                                            [&] { return operationStep(completed, total); })
                                      : ProjectPngRead::Unsupported;
            if (streamed == ProjectPngRead::Failed)
                return {};
            if (streamed == ProjectPngRead::Unsupported) {
                if (!buffer.rewind())
                    return {};
                QImageReader reader(&buffer, "PNG");
                if (reader.size() != size)
                    return {};
                QImage decoded = reader.read().convertToFormat(_format);
                if (decoded.isNull())
                    return {};
                if (_format != QImage::Format_Grayscale8)
                    decoded.setColorSpace(QColorSpace::SRgb);
                plane = PixelPlane(decoded);
            }
            if (!operationStep(completed, total))
                return {};
            // Seal each plane before decoding the next. Do not retain an
            // entire stack of PNG buffers beside the imported tile versions.
            if (!plane.freeze() || !prepareNativePlane(plane, _format, budget)) {
                decodeError = tr("Allocation des pixels impossible.");
                return {};
            }
            planes.insert(key, plane);
            return plane;
        };
        const QString kind =
            version == 1 ? QStringLiteral("pixel") : object["kind"].toString("pixel");
        if (kind != "pixel" && kind != "adjustment" && kind != "group" && kind != "frequency" &&
            kind != "frequencyLow" && kind != "frequencyHigh" &&
            !(version >= 9 && kind == "text") && !(version >= 11 && kind == "shape") &&
            !(version >= 15 && index.binary && kind == "model3d"))
            return fail(tr("Type de calque inconnu."));
        PixelPlane                                        image;
        std::shared_ptr<const PhotoCrap::Ai::ImageSource> aiSource;
        if (object.contains("aiRaster")) {
            const auto raster = object.value("aiRaster").toObject();
            const int  x = raster["x"].toInt(-1), y = raster["y"].toInt(-1),
                      extentX = raster["width"].toInt(-1), extentY = raster["height"].toInt(-1);
            const auto payload = entry.payload("png");
            if (version < 13 || kind != "pixel" || raster["version"].toInt(-1) != 1 ||
                object["compactPixels"].toBool() || x < 0 || y < 0 || x >= w || y >= h ||
                extentX <= 0 || extentY <= 0 || extentX > w - x || extentY > h - y ||
                payload.size <= 0 || payload.size > (100LL * 1024 * 1024 + 2) / 3 * 4)
                return fail(tr("Source de calque IA invalide."));
            if (!operationStep(++completed, total))
                return false;
            QByteArray bytes;
            if (payload.binary)
                bytes = index.archive.original(payload.plane);
            else {
                ProjectPayloadDevice buffer(file, payload,
                                            [&] { return operationStep(completed, total); });
                bytes = buffer.read(100LL * 1024 * 1024 + 1);
                if (buffer.failed() || !buffer.atEnd())
                    return fail(tr("Source de calque IA invalide."));
            }
            if (bytes.isEmpty() || bytes.size() > 100LL * 1024 * 1024)
                return fail(tr("Source de calque IA invalide."));
            PhotoCrap::Ai::Input input;
            input.canvas = {w, h};
            input.bounds = QRect(x, y, extentX, extentY);
            const auto cancel =
                m_backgroundCancel ? m_backgroundCancel : std::make_shared<std::atomic_bool>(false);
            const auto prepared = PhotoCrap::Ai::prepareResult(input, bytes, bits, cancel);
            if (!prepared.error.isEmpty() || prepared.image.isNull() ||
                !operationStep(completed, total))
                return fail(prepared.error.isEmpty() ? tr("Source de calque IA invalide.")
                                                     : prepared.error);
            image    = prepared.image;
            aiSource = prepared.original;
            if (!prepareNativePlane(image, format, budget))
                return fail(tr("Allocation des pixels impossible."));
        } else {
            image = decode(entry.payload("png"), format,
                           version >= 7 && object["compactPixels"].toBool());
        }
        auto mask   = decode(entry.payload("mask"), QImage::Format_Grayscale8,
                             version >= 7 && object["compactMask"].toBool());
        auto source = decode(entry.payload("source"), format);
        if (!decodeError.isEmpty())
            return fail(decodeError);
        if (((kind == "pixel" || kind == "text" || kind == "shape" || kind == "model3d") &&
             image.isNull()) ||
            (kind.startsWith("frequency") && source.isNull()) ||
            (entry.payload("mask").size > 0 && mask.isNull()))
            return fail(tr("Calque corrompu ou dimensions incohérentes."));
        if (!image.isNull())
            image.setColorSpace(QColorSpace::SRgb);
        if (!source.isNull())
            source.setColorSpace(QColorSpace::SRgb);
        const double     opacity    = object["opacity"].toDouble(-1);
        int              blend      = object["blend"].toInt(-1);
        static const int legacyV1[] = {0, 3, 8, 12, 2, 7, 19};
        static const int legacyV2[] = {0, 3, 8, 12, 2, 7, 19, 13, 14, 9, 4, 20, 10};
        if (version == 1 && blend >= 0 && blend < 7)
            blend = legacyV1[blend];
        else if (version == 2 && blend >= 0 && blend < 13)
            blend = legacyV2[blend];
        if (opacity < 0 || opacity > 1 || blend < 0 || blend > 26)
            return fail(tr("Propriétés de calque invalides."));
        Layer layer{object["name"].toString().left(256), QImage{}, object["visible"].toBool(true),
                    object["locked"].toBool(),           opacity,  blend};
        layer.image          = image;
        layer.aiSource       = std::move(aiSource);
        layer.kind           = kind;
        layer.adjustmentType = object["adjustmentType"].toString();
        layer.parameters     = object["parameters"].toObject().toVariantMap();
        if ((PhotoCrap::Masks::hasVector(layer) && version < 14) ||
            !PhotoCrap::Masks::validVector(layer))
            return fail(tr("Masque vectoriel invalide."));
        if (kind == "text" && !PhotoCrap::Text::normalize(layer.parameters))
            return fail(tr("Calque de texte invalide."));
        if (kind == "shape" && !PhotoCrap::Shape::normalize(layer.parameters))
            return fail(tr("Calque de forme invalide."));
        if (kind == "model3d") {
            const auto id          = object.value("model3d").toInt(-1);
            const auto targetValue = object.value("parameters").toObject().value("triangleTarget");
            const int  target      = targetValue.isUndefined() ? 0 : targetValue.toInt(-1);
            if (id < 0 || !index.archive.isOriginal(id) ||
                !PhotoCrap::Model3D::validTriangleTarget(target) ||
                !PhotoCrap::Model3D::normalize(layer.parameters))
                return fail(tr("Calque 3D invalide."));
            const auto lighting = layer.parameters.value("light3d").toMap();
            if (!sceneLight.isEmpty() && sceneLight != lighting)
                return fail(tr("Éclairage des calques 3D incohérent."));
            sceneLight = lighting;
            const QPair<int, int> modelKey{id, target};
            if (!models.contains(modelKey)) {
                const auto keepGoing = [this, completed, total] {
                    return operationStep(completed, total);
                };
                auto model = PhotoCrap::Model3D::load(index.archive.original(id), keepGoing,
                                                      nullptr, target);
                if (!model)
                    return fail(tr("Modèle 3D de projet invalide."));
                modelBytes += PhotoCrap::Model3D::storageBytes(*model);
                if (modelBytes > PhotoCrap::Model3D::MaxSceneBytes)
                    return fail(tr("La limite de mémoire des modèles 3D est atteinte."));
                models.insert(modelKey, std::move(model));
            }
            layer.model3D = models.value(modelKey);
        } else if (object.contains("model3d")) {
            return fail(tr("Calque 3D invalide."));
        }
        if (object.contains("modelPaint")) {
            const auto id = object.value("modelPaint").toInt(-1);
            if (version < 17 || !layer.model3D || id < 0 ||
                !index.archive.isOriginal(id, PhotoCrap::Model3D::MaxPaintBytes) ||
                !PhotoCrap::Model3D::decodePaint(index.archive.original(id), layer.modelPaint))
                return fail(tr("Peinture 3D du projet invalide."));
        }
        if (layer.adjustmentType == "gradientFill") {
            PhotoCrap::Tools::GradientRaster gradient;
            if (version < 12 || kind != "adjustment" ||
                !PhotoCrap::Tools::GradientRaster::decode(
                    layer.parameters.value("gradient").toMap(), QSize(w, h), gradient))
                return fail(tr("Calque de dégradé invalide."));
        }
        layer.mask           = mask;
        recognizeLegacyPortraitLayer(layer);
        layer.maskEnabled    = object["maskEnabled"].toBool(true);
        layer.clippingMask   = object["clippingMask"].toBool(false);
        layer.parentGroupId = object["parentGroupId"].toString().left(64);
        layer.groupId        = object["groupId"].toString().left(64);
        layer.groupCollapsed = object["groupCollapsed"].toBool(false);
        layer.source         = source;
        const bool relight = kind == "adjustment" && layer.adjustmentType == "relight";
        if (relight && (version < 18 || !object.contains("surfaceNormals")))
            return fail(tr("Carte de normales de surface invalide."));
        if (object.contains("surfaceNormals")) {
            const auto  surface = object.value("surfaceNormals").toObject();
            const int   id      = surface.value("png").toInt(-1);
            const QSize surfaceCanvas(surface["width"].toInt(), surface["height"].toInt());
            const auto  transform = surface.value("transform").toArray();
            if (version < 16 || (kind != "pixel" && kind != "text" && !relight) || !index.binary ||
                !index.archive.isOriginal(id, 4 * 1024 * 1024) ||
                !PhotoCrap::Ai::validSize(surfaceCanvas) || transform.size() != 9 ||
                std::any_of(
                    transform.cbegin(), transform.cend(),
                    [](const QJsonValue &value) {
                        return !value.isDouble() || !std::isfinite(value.toDouble()) ||
                               std::abs(value.toDouble()) > 1e9;
                    }))
                return fail(tr("Carte de normales de surface invalide."));
            layer.surfaceNormalTransform = QTransform(
                transform[0].toDouble(), transform[1].toDouble(), transform[2].toDouble(),
                transform[3].toDouble(), transform[4].toDouble(), transform[5].toDouble(),
                transform[6].toDouble(), transform[7].toDouble(), transform[8].toDouble());
            if (!layer.surfaceNormalTransform.isInvertible())
                return fail(tr("Carte de normales de surface invalide."));
            layer.surfaceNormalCanvas = surfaceCanvas;
            const int cacheId = relight ? ~id : id;
            if (!normalMaps.contains(cacheId)) {
                QBuffer buffer;
                buffer.setData(index.archive.original(id));
                buffer.open(QIODevice::ReadOnly);
                QImageReader reader(&buffer, "png");
                const QSize  size = reader.size();
                if (size.isEmpty() ||
                    qMax(size.width(), size.height()) > PhotoCrap::Ai::MaxSurfaceNormalEdge)
                    return fail(tr("Carte de normales de surface invalide."));
                const auto normals = reader.read().convertToFormat(relight ? QImage::Format_RGBA8888 : QImage::Format_RGB888);
                if (normals.isNull())
                    return fail(tr("Carte de normales de surface invalide."));
                normalMaps.insert(cacheId, normals);
            }
            layer.surfaceNormals = normalMaps.value(cacheId);
            normalBytes += layer.surfaceNormals.sizeInBytes();
            if (!validStorageBytes(normalBytes))
                return false;
        }
        layers.append(layer);
        if (version == 2 && kind == "frequency") {
            layers.last().kind       = "pixel";
            layers.last().image      = source;
            layers.last().source     = {};
            layers.last().parameters = {};
        }
    }
    if (version >= 19) {
        QHash<QString, int> headers;
        for (int i = 0; i < layers.size(); ++i) {
            if (layers[i].kind != "group")
                continue;
            const auto &id = layers[i].groupId;
            if (id.isEmpty() || headers.contains(id))
                return fail(tr("Hiérarchie de groupes invalide."));
            headers.insert(id, i);
        }
        for (const auto &layer : layers) {
            QSet<QString> path;
            for (auto parent = layer.parentGroup(); !parent.isEmpty();) {
                if (path.contains(parent) || !headers.contains(parent))
                    return fail(tr("Hiérarchie de groupes invalide."));
                path.insert(parent);
                parent = layers[headers.value(parent)].parentGroupId;
            }
        }
    }
    QVector<QRect> slices;
    const auto     sliceArray = root["slices"].toArray();
    if (sliceArray.size() > 256)
        return fail(tr("Le projet contient trop de tranches."));
    for (const auto &value : sliceArray) {
        const auto object = value.toObject();
        const int  x = object["x"].toInt(-1), y = object["y"].toInt(-1);
        const int  sw = object["width"].toInt(), sh = object["height"].toInt();
        if (x < 0 || y < 0 || sw < 1 || sh < 1 || x > w || y > h || sw > w - x || sh > h - y)
            return fail(tr("Tranche de projet invalide."));
        slices.append(QRect(x, y, sw, sh));
    }
    QVector<PenPath> penPaths;
    if (version >= 8 && (!root["penPaths"].isArray() ||
                         !PenGeometry::decode(root["penPaths"].toArray(), penPaths, version >= 10)))
        return fail(tr("Tracés du projet invalides."));
    const int activePenPath = version >= 8 ? root["activePenPath"].toInt(-1) : -1;
    if (activePenPath < -1 || activePenPath >= penPaths.size())
        return fail(tr("Tracé actif invalide."));
    if (!operationStep(total, total))
        return false;
    // A project from another computer may use a model this installation has
    // never fetched. Resolve it on the open worker before publishing the stack.
    QString modelError;
    if (hasVisibleDenoise(layers) && !PhotoCrap::Denoise::prepareRgbModel(m_backgroundCancel, modelError))
        return fail(modelError);
    Snapshot loaded{};
    loaded.channelBits   = bits;
    loaded.layers        = std::move(layers);
    loaded.size          = {w, h};
    loaded.active        = qBound(0, root["activeLayer"].toInt(), int(loaded.layers.size()) - 1);
    loaded.penPaths      = std::move(penPaths);
    loaded.activePenPath = activePenPath;
    loaded.slices        = std::move(slices);
    adoptFileSnapshot(loaded, _path, true);
    return true;
}
void Document::adoptFileSnapshot(const Snapshot &_loaded, const QString &_path, bool _project)
{
    // Only replace the current document after validating every layer and path.
    m_channelBits = _loaded.channelBits;
    m_layers      = _loaded.layers;
    m_size        = _loaded.size;
    m_active      = _loaded.active;
    m_projectUrl  = _project ? QUrl::fromLocalFile(_path) : QUrl{};
    m_name        = QFileInfo(_path).completeBaseName();
    resetHistory(_project);
    m_penPaths      = _loaded.penPaths;
    m_activePenPath = _loaded.activePenPath;
    syncPenShapePath(_loaded.activePenPath < 0);
    emit penPathsChanged();
    m_slices      = _loaded.slices;
    m_activeSlice = m_slices.isEmpty() ? -1 : 0;
    emit slicesChanged();
    if (_project && selectedTextEditable())
        activateLayerTool();
}
void Document::requestExportImage(const QUrl &_url)
{
    if (!deferOperation(
            tr("Exporter l’image"), qMax(editCost(false), editCost(true)),
            [_url](Document &_renderer) { _renderer.exportImage(_url); }, false,
            [this] { emit statusMessage(tr("Image exportée")); }))
        exportImage(_url);
}
bool Document::exportImage(const QUrl &_url)
{
    finishTextEdit();
    endStroke();
    if (pixelEditBusy())
        return fail(
            tr("Attendez la fin du traitement ou annulez-le avant de sauvegarder ou exporter."));
    QString path = localPath(_url);
    if (path.isEmpty())
        return fail(tr("Chemin d’export invalide."));
    QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty()) {
        path += ".png";
        suffix = "png";
    }
    if (suffix != "png" && suffix != "jpg" && suffix != "jpeg" && suffix != "bmp" &&
        suffix != "webp")
        return fail(
            tr("Export disponible en PNG, JPEG, BMP ou WebP (si le module Qt est installé)."));
    if (!operationStep(0, 4))
        return false;
    QString modelError;
    if (hasVisibleDenoise() && !PhotoCrap::Denoise::prepareRgbModel(m_backgroundCancel, modelError))
        return fail(modelError);
    const bool jpeg = suffix == "jpg" || suffix == "jpeg";
    if ((suffix == "png" || suffix == "bmp" || jpeg || suffix == "webp") &&
        qint64(width()) * height() >= 4LL * 1024 * 1024) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return fail(file.errorString());
        QString    error;
        const auto read     = [this](const QRect &_region) { return compositeRegion(_region); };
        const auto progress = [this](int _done, int _total) {
            return operationStep(100 + 650 * _done / _total, 1000);
        };
        const bool written =
            jpeg ? PhotoCrap::Storage::writeJpegBands(file, m_size, read, progress, error)
            : suffix == "webp"
                ? PhotoCrap::Storage::writeWebpBands(file, m_size, read, progress, error)
                : PhotoCrap::Storage::writeImageBands(file, m_size, m_channelBits, suffix == "png",
                                                      read, progress, error);
        if (!written) {
            if (!operationStep(0, 1))
                return false;
            return fail(error);
        }
        if (!operationStep(3, 4) || !beginOperationPublication())
            return false;
        operationStep(4, 4);
        if (!file.commit())
            return fail(file.errorString());
        emit statusMessage(tr("Image exportée"));
        return true;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return fail(file.errorString());
    QImage result;
    if (m_backgroundWorker) {
        composite();
        result       = std::move(m_composite);
        m_cacheDirty = m_fullCompositeDirty = true;
    } else
        result = composite();
    if (!operationStep(1, 4))
        return false;
    if (suffix == "jpg" || suffix == "jpeg" || suffix == "bmp") {
        if (result.format() == QImage::Format_ARGB32_Premultiplied && result.isDetached()) {
            // The worker owns its accumulator. Compose white behind its pixels
            // in place instead of allocating a second full RGB image.
            QPainter painter(&result);
            painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
            painter.fillRect(result.rect(), Qt::white);
            painter.end();
            if (!result.reinterpretAsFormat(QImage::Format_RGB32))
                result = result.convertToFormat(QImage::Format_RGB32);
        } else {
            QImage white(result.size(), QImage::Format_RGB32);
            white.fill(Qt::white);
            QPainter painter(&white);
            painter.drawImage(0, 0, result);
            painter.end();
            result = std::move(white);
        }
    }
    result.setColorSpace(QColorSpace::SRgb);
    if (!operationStep(2, 4))
        return false;
    QImageWriter writer(&file, suffix.toLatin1());
    writer.setQuality(95);
    if (!writer.write(result))
        return fail(writer.errorString());
    if (!operationStep(3, 4) || !beginOperationPublication())
        return false;
    operationStep(4, 4);
    if (!file.commit())
        return fail(file.errorString());
    emit statusMessage(tr("Image exportée"));
    return true;
}
