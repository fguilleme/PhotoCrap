#include "PortraitRetouch.h"
#include <QCoreApplication>
#include <QFile>
#include <algorithm>
#include <cmath>

#ifdef PHOTOCRAP_LOCAL_SURFACE
#include <onnxruntime_cxx_api.h>
#endif

namespace PhotoCrap::Portrait
{
QList<Face> detectFaces(const QImage &image, QString &error)
{
    QList<Face> faces;
#ifdef PHOTOCRAP_LOCAL_SURFACE
    // OpenCV Zoo, face_detection_yunet_2023mar.onnx (license alongside the embedded weights).
    QFile file(QStringLiteral(":/portrait/yunet.onnx"));
    if (!file.open(QIODevice::ReadOnly)) {
        error = QCoreApplication::translate("Document", "Détecteur de visages indisponible.");
        return {};
    }
    const QByteArray model = file.readAll();
    try {
        static Ort::Env     env(ORT_LOGGING_LEVEL_WARNING, "portrait");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(2);
        Ort::Session  session(env, model.constData(), size_t(model.size()), options);
        constexpr int side = 640, plane = side * side;
        const auto small = image.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        if (small.isNull())
            throw std::bad_alloc();
        std::vector<float> bgr(3 * plane);
        for (int y = 0; y < small.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(small.constScanLine(y));
            for (int x = 0; x < small.width(); ++x) {
                const int i        = y * side + x;
                bgr[i]             = qBlue(row[x]);
                bgr[plane + i]     = qGreen(row[x]);
                bgr[2 * plane + i] = qRed(row[x]);
            }
        }
        auto          memory  = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int64_t shape[] = {1, 3, side, side};
        auto input = Ort::Value::CreateTensor<float>(memory, bgr.data(), bgr.size(), shape, 4);
        const char *inputs[]  = {"input"};
        const char *outputs[] = {"cls_8",  "cls_16",  "cls_32",  "obj_8", "obj_16", "obj_32",
                                 "bbox_8", "bbox_16", "bbox_32", "kps_8", "kps_16", "kps_32"};
        const auto  result = session.Run(Ort::RunOptions{nullptr}, inputs, &input, 1, outputs, 12);
        struct Candidate {
            Face  face;
            float score;
        };
        QList<Candidate> candidates;
        for (int level = 0; level < 3; ++level) {
            const int    stride = 8 << level, grid = side / stride;
            const auto  *cls = result[level].GetTensorData<float>();
            const auto  *obj = result[level + 3].GetTensorData<float>();
            const auto  *box = result[level + 6].GetTensorData<float>();
            const auto  *key = result[level + 9].GetTensorData<float>();
            const double sx  = stride * double(image.width()) / small.width();
            const double sy  = stride * double(image.height()) / small.height();
            for (int i = 0; i < grid * grid; ++i) {
                const float score = std::sqrt(cls[i] * obj[i]);
                if (!(score >= 0.80f))
                    continue;
                const int    col = i % grid, row = i / grid;
                const double w = sx * std::exp(box[4 * i + 2]), h = sy * std::exp(box[4 * i + 3]);
                Face         face;
                face.bounds = QRectF(sx * (col + box[4 * i]) - w / 2,
                                     sy * (row + box[4 * i + 1]) - h / 2, w, h);
                for (int k = 0; k < 5; ++k)
                    face.points[k] = {sx * (col + key[10 * i + 2 * k]),
                                      sy * (row + key[10 * i + 2 * k + 1])};
                if (image.rect().contains(face.points[2].toPoint()))
                    candidates.append({face, score});
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const auto &a, const auto &b) { return a.score > b.score; });
        for (const auto &candidate : candidates) {
            const auto box       = candidate.face.bounds;
            const bool duplicate = std::any_of(faces.begin(), faces.end(), [&](const Face &other) {
                const auto   overlap = box.intersected(other.bounds);
                const double area    = overlap.width() * overlap.height();
                return area > 0.3 * (box.width() * box.height() +
                                     other.bounds.width() * other.bounds.height() - area);
            });
            if (!duplicate)
                faces.append(candidate.face);
        }
    } catch (const Ort::Exception &e) {
        error = QString::fromUtf8(e.what());
    }
#else
    Q_UNUSED(image)
    error = QCoreApplication::translate("Document", "Détecteur de visages indisponible.");
#endif
    return faces;
}
} // namespace PhotoCrap::Portrait
