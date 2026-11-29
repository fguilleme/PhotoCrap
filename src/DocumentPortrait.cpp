#include "Document.h"
#include "filters/portrait/PortraitRetouch.h"
#include <limits>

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
            const std::array<QString, Portrait::Count> names = {tr("Atténuation des rougeurs"),
                                                                tr("Atténuation des cernes"),
                                                                tr("Correction des imperfections"),
                                                                tr("Atténuation des brillances"),
                                                                tr("Marques du front et des joues"),
                                                                tr("Marques du menton et de la mâchoire")};
            PreparedPlaneBudget                        budget;
            // Apply the tint to the repaired texture. An opaque repair above the tint
            // would expose the original skin color across the entire donor footprint.
            for (const auto i : {Portrait::CheekMarks, Portrait::JawMarks, Portrait::Blemishes,
                                 Portrait::UnderEyes, Portrait::Shine, Portrait::Redness}) {
                if (planes[i].pixels.isNull())
                    continue;
                Layer layer(names[i], planes[i].pixels);
                if (i == Portrait::CheekMarks || i == Portrait::JawMarks)
                    layer.blend = 10; // Linear dodge: add the missing local tone beneath spot repairs.
                if (i == Portrait::Redness)
                    layer.blend = 25; // Color: retain the luminosity of the healed skin.
                if (i == Portrait::Shine)
                    layer.blend = 21; // Subtract reflected light from the corrected skin beneath.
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
        });
}
