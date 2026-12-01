#include "Document.h"
#include "filters/portrait/PortraitRetouch.h"
#include <limits>

namespace {
struct PortraitLayerType {
    const char *id, *name, *englishName;
    int blend;
};
constexpr std::array<PortraitLayerType, PhotoCrap::Portrait::Count> types{{
    {"redness", QT_TRANSLATE_NOOP("Document", "Atténuation des rougeurs"), "Redness reduction", 25},
    {"underEyes", QT_TRANSLATE_NOOP("Document", "Atténuation des cernes"), "Under-eye shadows", 0},
    {"blemishes", QT_TRANSLATE_NOOP("Document", "Correction des imperfections"), "Blemish correction", 0},
    {"shine", QT_TRANSLATE_NOOP("Document", "Atténuation des brillances"), "Shine reduction", 21},
    {"cheekMarks", QT_TRANSLATE_NOOP("Document", "Marques du front et des joues"), "Forehead and cheek marks", 10},
    {"jawMarks", QT_TRANSLATE_NOOP("Document", "Marques du menton et de la mâchoire"), "Chin and jawline marks", 10},
    {"complexion", QT_TRANSLATE_NOOP("Document", "Finition du teint"), "Complexion finish", 16}
}};
}

void Document::recognizeLegacyPortraitLayer(Layer &layer)
{
    if (layer.kind != "pixel" || layer.mask.isNull() || layer.parameters.contains("_portraitCorrection"))
        return;
    for (const auto &type : types) {
        if (layer.blend == type.blend && (layer.name == QString::fromUtf8(type.name) || layer.name == type.englishName)) {
            layer.parameters.insert("_portraitCorrection", type.id);
            break;
        }
    }
}

QVariantList Document::portraitLayers() const
{
    QVariantList rows;
    for (int i = int(m_layers.size()) - 1; i >= 0; --i) {
        const auto &layer = m_layers[i];
        const auto type = layer.parameters.value("_portraitCorrection").toString();
        if (type.isEmpty() || layer.kind != "pixel")
            continue;
        rows.append(QVariantMap{{"layerIndex", i}, {"name", layer.name}, {"visible", layer.visible},
                                {"locked", layer.locked}, {"strength", qRound(layer.opacity * layer.portraitColorGain())},
                                {"maximum", type == "redness" && layer.blend == 25 ? 200 : 100}});
    }
    return rows;
}

void Document::previewPortraitStrength(int index, int percent)
{
    if (index < 0 || index >= m_layers.size() || pixelEditBusy() || transformActive())
        return;
    auto &layer = m_layers[index];
    const QString type = layer.parameters.value("_portraitCorrection").toString();
    if (layer.kind != "pixel" || layer.locked || type.isEmpty())
        return;
    percent = qBound(0, percent, type == "redness" && layer.blend == 25 ? 200 : 100);
    const qreal opacity = std::min(percent, 100) / 100.;
    const int gain = std::max(percent, 100);
    if (qFuzzyCompare(layer.opacity, opacity) && layer.portraitColorGain() == gain)
        return;
    beginLayerPreview();
    if (!m_previewingLayer)
        return;
    auto &target = m_layers[index];
    target.opacity = opacity;
    if (gain > 100)
        target.parameters.insert("_portraitColorGain", gain);
    else
        target.parameters.remove("_portraitColorGain");
    m_layerPreviewChanged = true;
    m_cacheDirty = m_fullCompositeDirty = true;
    if (!m_portraitPreviewFirstGeneration) {
        invalidateGpuTonePreview();
        m_portraitPreviewFirstGeneration = m_previewRequestGeneration + 1;
    }
    requestPreviewRender(true, false, false);
}

void Document::retouchPortrait()
{
    namespace Portrait = PhotoCrap::Portrait;
    if (pixelEditBusy() || rawLoading() || transformActive() || m_layers.isEmpty())
        return;

    const QString label = tr("Retoucher un portrait");
    struct Result {
        QList<Layer> layers;
        QString      message;
    };
    auto result = std::make_shared<Result>();
    deferOperation(
        label, std::numeric_limits<qint64>::max(),
        [result](Document &worker) {
            const QImage source = worker.composite();
            if (source.isNull()) {
                worker.fail(tr("Allocation des pixels impossible."));
                return;
            }
            QString    error;
            const auto faces = Portrait::detectFaces(source, error);
            if (!error.isEmpty()) {
                worker.fail(error);
                return;
            }
            if (faces.isEmpty()) {
                result->message = tr("Aucun visage détecté.");
                return;
            }
            const bool selected = worker.hasSelection();
            const auto coverage = selected ? worker.selectionMask() : QImage{};
            if (selected && coverage.isNull()) {
                worker.fail(tr("Allocation des pixels impossible."));
                return;
            }
            if (!worker.operationStep(1, 10))
                return;
            auto      planes = Portrait::correct(source, faces, coverage, [&](int row, int total) {
                return worker.operationStep(100 + int(800LL * row / total), 1000);
            });
            const int count  = int(std::count_if(
                planes.begin(), planes.end(), [](const Portrait::CorrectionLayer &layer) { return !layer.pixels.isNull(); }));
            if (!worker.operationStep(9, 10))
                return;
            if (!count) {
                result->message = tr("Aucune correction de peau détectée dans la zone traitée.");
                return;
            }
            if (!worker.validSize(worker.width(), worker.height(),
                                  int(worker.m_layers.size()) + count) ||
                !worker.validLayerStorage(worker.width(), worker.height(), count, count))
                return;
            PreparedPlaneBudget budget;
            // Apply the tint to the repaired texture. An opaque repair above the tint
            // would expose the original skin color across the entire donor footprint.
            for (const auto i : {Portrait::CheekMarks, Portrait::JawMarks, Portrait::Blemishes,
                                 Portrait::UnderEyes, Portrait::Shine, Portrait::Redness, Portrait::Complexion}) {
                if (planes[i].pixels.isNull())
                    continue;
                const auto &type = types[i];
                Layer layer(tr(type.name), planes[i].pixels);
                layer.parameters.insert("_portraitCorrection", type.id);
                layer.blend = type.blend;
                layer.mask = std::move(planes[i].mask);
                planes[i] = {};
                if (!worker.prepareNativePlane(layer.image, worker.workingFormat(), budget) ||
                    !worker.prepareNativePlane(layer.mask, QImage::Format_Grayscale8, budget))
                    return;
                result->layers.append(std::move(layer));
            }
            worker.operationStep(10, 10);
        },
        false,
        [this, result, label] {
            if (result->layers.isEmpty()) {
                emit statusMessage(result->message);
                return;
            }
            edit(label, [&] {
                m_active = int(m_layers.size());
                m_layers.append(result->layers);
                m_editingMask = false;
                selectOnly(m_active);
            });
            emit portraitLayersCreated();
        });
}
