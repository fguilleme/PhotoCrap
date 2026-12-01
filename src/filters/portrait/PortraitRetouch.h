#pragma once

#include <QImage>
#include <QString>
#include <array>
#include <functional>

namespace PhotoCrap::Portrait
{
struct Face {
    QRectF bounds;
    // YuNet provides the two eyes, the nose tip and the two mouth corners.
    std::array<QPointF, 5> points;
};

QList<Face> detectFaces(const QImage &image, QString &error);

enum Correction { Redness, UnderEyes, Blemishes, Shine, CheekMarks, JawMarks, Complexion, Count };
struct CorrectionLayer {
    QImage pixels;
    QImage mask; // Editable 8-bit coverage, including any document selection.
};
using Layers = std::array<CorrectionLayer, Count>;

// Empty planes indicate no qualifying pixels. Coverage is an optional 8-bit selection.
Layers correct(const QImage &source, const QList<Face> &faces, const QImage &coverage,
               const std::function<bool(int, int)> &progress);
} // namespace PhotoCrap::Portrait
