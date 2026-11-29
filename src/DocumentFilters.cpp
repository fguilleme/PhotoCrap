#include "Document.h"
#include "filters/PhotoDenoise.h"
#include "ImagePixels.h"
#include "ImageSampling.h"
#include "filters/BlackWhiteFilter.h"
#include "filters/BlendMath.h"
#include "filters/BrightnessContrastFilter.h"
#include "filters/ChannelMixerFilter.h"
#include "filters/ColorBalanceFilter.h"
#include "filters/ColorFilter.h"
#include "filters/ColorLookupFilter.h"
#include "filters/CurvesFilter.h"
#include "filters/ExposureFilter.h"
#include "filters/GradientMapFilter.h"
#include "filters/HueSaturationFilter.h"
#include "filters/InvertFilter.h"
#include "filters/LevelsFilter.h"
#include "filters/LightFilter.h"
#include "filters/NoiseMath.h"
#include "filters/PhotoFilterFilter.h"
#include "filters/PosterizeFilter.h"
#include "filters/SelectiveColorFilter.h"
#include "filters/ThresholdFilter.h"
#include "filters/VibranceFilter.h"
#include "storage/ScratchImageCache.h"

#include <QCache>
#include <QColorSpace>
#include <QJSValue>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QThreadPool>
#include <QtConcurrent>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#ifdef PHOTOCRAP_USE_ACCELERATE
#include <Accelerate/Accelerate.h>
#endif

QImage Document::applyMask(const QImage &_source, const QImage &_mask, qreal _density,
                           qreal _feather)
{
    if (_source.isNull() || _mask.isNull() || _density <= 0)
        return _source;
    if (ImageUtils::compact(_mask) && _mask.constScanLine(0)[0] == 255)
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P               = ImageUtils::PixelAccess<Pixel>;
        QImage result         = _source.convertToFormat(P::premultiplied);
        _density              = qBound(0., _density, 1.);
        _feather              = qBound(0., _feather, 100.);
        const QImage coverage = (_feather >= .5 ? blurImage(_mask, P::round(_feather)) : _mask)
                                    .convertToFormat(QImage::Format_Grayscale8);
        const bool   uniform  = ImageUtils::compact(coverage);
        std::array<int, 256>    alphaFactors{};
        std::array<double, 256> nativeAlphaFactors{};
        const int               first = uniform ? coverage.constScanLine(0)[0] : 0;
        const int               last  = uniform ? first + 1 : 256;
        for (int value = first; value < last; ++value) {
            if constexpr (!P::wide)
                alphaFactors[value] = qRound(255 - (255 - value) * _density);
            else
                nativeAlphaFactors[value] = 255 - (255 - value) * _density;
        }
        const int h = uniform ? result.height() : qMin(result.height(), coverage.height()),
                  w = uniform ? result.width() : qMin(result.width(), coverage.width());
        if (w <= 0 || h <= 0)
            return result;
        const int jobs =
            qint64(w) * h < 65536
                ? 1
                : qMin(h, qMax(1, QThreadPool::globalInstance()->maxThreadCount() * 2));
        QVector<int> blocks(jobs);
        std::iota(blocks.begin(), blocks.end(), 0);
        uchar          *destination = result.bits();
        const qsizetype stride      = result.bytesPerLine();
        const auto      renderRows  = [&](int _block) {
            for (int y = h * _block / jobs; y < h * (_block + 1) / jobs; ++y) {
                auto        *pixels = reinterpret_cast<Pixel *>(destination + y * stride);
                const uchar *m      = coverage.constScanLine(uniform ? 0 : y);
                for (int x = 0; x < w; ++x) {
                    if constexpr (!P::wide)
                        pixels[x] =
                            ImageUtils::multiplyAlpha8(pixels[x], alphaFactors[m[uniform ? 0 : x]]);
                    else if (_density == 1)
                        pixels[x] = ImageUtils::multiplyAlpha16(pixels[x], m[uniform ? 0 : x]);
                    else {
                        // Keep the original floating operation order for fractional
                        // density: quantizing a factor would change native bits.
                        const double a = nativeAlphaFactors[m[uniform ? 0 : x]];
                        pixels[x] =
                            P::rgba(P::red(pixels[x]) * a / 255, P::green(pixels[x]) * a / 255,
                                    P::blue(pixels[x]) * a / 255, P::alpha(pixels[x]) * a / 255);
                    }
                }
            }
        };
        if (jobs == 1)
            renderRows(0);
        else
            ImageUtils::blockingMap(blocks, renderRows);
        return result;
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
QImage Document::blendImages(const QImage &_base, const QImage &_source, int _mode, qreal _opacity,
                             const QPoint &_origin, bool _preserveBaseAlpha, int colorGain)
{
    if (_source.isNull())
        return _base;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P  = ImageUtils::PixelAccess<Pixel>;
        _opacity = qBound(0., _opacity, 1.);
        _mode    = qBound(0, _mode, 26);
        if (_mode == 0) {
            QImage   background = _base.convertToFormat(P::premultiplied);
            QPainter painter(&background);
            painter.setOpacity(_opacity);
            if (_preserveBaseAlpha)
                painter.setCompositionMode(QPainter::CompositionMode_SourceAtop);
            painter.drawImage(0, 0, _source);
            painter.end();
            background.setColorSpace(QColorSpace::SRgb);
            return background;
        }
        // Qt's vectorized 16-bit unpremultiplication and its scalar tail can
        // round differently. Blend the same native pixels for every ROI width.
        constexpr auto inputFormat = P::wide ? P::premultiplied : P::format;
        QImage         background  = _base.convertToFormat(inputFormat);
        const QImage   foreground  = _source.convertToFormat(inputFormat);
        auto          *pixels      = background.bits();
        const auto     stride      = background.bytesPerLine();
        const auto     straight    = [](Pixel pixel) {
            if constexpr (P::wide)
                return pixel.unpremultiplied();
            else
                return pixel;
        };
        QVector<int> rows(background.height());
        std::iota(rows.begin(), rows.end(), 0);
        ImageUtils::blockingMap(rows, [&](int _y) {
            auto       *destination = reinterpret_cast<Pixel *>(pixels + _y * stride);
            const auto *source      = reinterpret_cast<const Pixel *>(foreground.constScanLine(_y));
            for (int x = 0; x < background.width(); ++x) {
                const Pixel  bc = straight(destination[x]), sc = straight(source[x]);
                const double br = P::red(bc) / 255., bg = P::green(bc) / 255.,
                             bb = P::blue(bc) / 255.;
                const double sr = P::red(sc) / 255., sg = P::green(sc) / 255.,
                             sb = P::blue(sc) / 255.;
                const double ab = P::alpha(bc) / 255.;
                double       as = P::alpha(sc) / 255. * _opacity;
                if (_mode == 1) {
                    const quint32 hash = quint32(x + _origin.x()) * 73856093u ^
                                         quint32(_y + _origin.y()) * 19349663u;
                    as                 = (hash & 0xffffu) < quint32(as * 65535.) ? 1. : 0.;
                }
                if (as <= 0 || (_preserveBaseAlpha && ab <= 0))
                    continue;
                double mixedRed = sr, mixedGreen = sg, mixedBlue = sb;
                if (_mode == 6 || _mode == 11) {
                    const double baseTotal   = P::red(bc) + P::green(bc) + P::blue(bc);
                    const double sourceTotal = P::red(sc) + P::green(sc) + P::blue(sc);
                    const bool   useSource =
                        _mode == 6 ? sourceTotal < baseTotal : sourceTotal > baseTotal;
                    if (!useSource) {
                        mixedRed   = br;
                        mixedGreen = bg;
                        mixedBlue  = bb;
                    }
                } else if (_mode >= 23) {
                    float        bh, bs, bl, ba, sh, ss, sl, sa;
                    QColor       blended   = P::color(sc);
                    const QColor baseColor = P::color(bc);
                    baseColor.getHslF(&bh, &bs, &bl, &ba);
                    blended.getHslF(&sh, &ss, &sl, &sa);
                    if (bh < 0)
                        bh = 0;
                    if (sh < 0)
                        sh = 0;
                    if (_mode == 23)
                        blended.setHslF(sh, bs, bl);
                    else if (_mode == 24)
                        blended.setHslF(bh, ss, bl);
                    else if (_mode == 25)
                        blended.setHslF(sh, ss, bl);
                    else
                        blended.setHslF(bh, bs, sl);
                    mixedRed   = blended.redF();
                    mixedGreen = blended.greenF();
                    mixedBlue  = blended.blueF();
                    if (colorGain > 100) {
                        // Reach the sampled tint progressively across the extended slider range.
                        const double gain = std::lerp(1., std::min(2., 1. / as), (colorGain - 100) / 100.);
                        mixedRed   = std::lerp(br, mixedRed, gain);
                        mixedGreen = std::lerp(bg, mixedGreen, gain);
                        mixedBlue  = std::lerp(bb, mixedBlue, gain);
                    }
                } else if (_mode >= 2) {
                    mixedRed   = PhotoCrap::Filters::blendChannel(br, sr, _mode);
                    mixedGreen = PhotoCrap::Filters::blendChannel(bg, sg, _mode);
                    mixedBlue  = PhotoCrap::Filters::blendChannel(bb, sb, _mode);
                }
                const double ao      = _preserveBaseAlpha ? ab : as + ab * (1 - as);
                auto         compose = [&](double _b, double _s, double _mix) {
                    if (_preserveBaseAlpha)
                        return std::lerp(_b, _mix, as);
                    return ao <= 0
                               ? 0.
                               : ((1 - as) * ab * _b + (1 - ab) * as * _s + ab * as * _mix) / ao;
                };
                destination[x] =
                    P::rgba(P::round(qBound(0., compose(br, sr, mixedRed), 1.) * 255.),
                            P::round(qBound(0., compose(bg, sg, mixedGreen), 1.) * 255.),
                            P::round(qBound(0., compose(bb, sb, mixedBlue), 1.) * 255.),
                            P::round(qBound(0., ao, 1.) * 255.));
                if constexpr (P::wide)
                    destination[x] = destination[x].premultiplied();
            }
        });
        background.setColorSpace(QColorSpace::SRgb);
        if constexpr (P::wide)
            return background;
        else
            return background.convertToFormat(P::premultiplied);
    };
    return ImageUtils::is16Bit(_source) || ImageUtils::is16Bit(_base)
               ? render.template operator()<QRgba64>()
               : render.template operator()<QRgb>();
}
QImage Document::blurImage(const QImage &_source, int _radius)
{
    return ImageUtils::boxBlur(_source, _radius);
}

QImage ImageUtils::boxBlur(const QImage &_source, int _radius)
{
    if (_source.isNull() || _radius <= 0)
        return _source;
    _radius     = qBound(1, _radius, 100);
    const int w = _source.width(), h = _source.height(), window = _radius * 2 + 1;
    if (ImageUtils::is16Bit(_source)) {
        const QImage input      = _source.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        QImage       horizontal = ImageUtils::blank(_source.size(), input.format());
        QImage       result     = ImageUtils::blank(_source.size(), input.format());
        auto         pass       = [&](const QImage &_src, QImage &_dst, bool _vertical) {
            const int    major = _vertical ? w : h, minor = _vertical ? h : w;
            QVector<int> lines(major);
            std::iota(lines.begin(), lines.end(), 0);
            ImageUtils::blockingMap(lines, [&](int _line) {
                qint64 red = 0, green = 0, blue = 0, alpha = 0;
                auto   sample = [&](int _pos, int _sign) {
                    const int   pos = qBound(0, _pos, minor - 1);
                    const auto *row = reinterpret_cast<const QRgba64 *>(
                        _src.constScanLine(_vertical ? pos : _line));
                    const auto pixel = row[_vertical ? _line : pos];
                    red += _sign * pixel.red();
                    green += _sign * pixel.green();
                    blue += _sign * pixel.blue();
                    alpha += _sign * pixel.alpha();
                };
                for (int k = -_radius; k <= _radius; ++k)
                    sample(k, 1);
                for (int pos = 0; pos < minor; ++pos) {
                    auto *row = reinterpret_cast<QRgba64 *>(_dst.scanLine(_vertical ? pos : _line));
                    row[_vertical ? _line : pos] = QRgba64::fromRgba64(
                        red / window, green / window, blue / window, alpha / window);
                    sample(pos - _radius, -1);
                    sample(pos + _radius + 1, 1);
                }
            });
        };
        pass(input, horizontal, false);
        // Process adjacent columns together, so each source and destination
        // row is read/written sequentially rather than one strided column at
        // a time. Each task owns its columns and a small set of running sums.
        struct Sums {
            qint64 red = 0, green = 0, blue = 0, alpha = 0;
        };
        const int    jobs = qMin(w, qMax(1, QThreadPool::globalInstance()->maxThreadCount() * 2));
        QVector<int> blocks(jobs);
        std::iota(blocks.begin(), blocks.end(), 0);
        uchar          *destination = result.bits();
        const qsizetype stride      = result.bytesPerLine();
        ImageUtils::blockingMap(blocks, [&](int _block) {
            const int     first = w * _block / jobs, last = w * (_block + 1) / jobs;
            QVector<Sums> sums(last - first);
            for (int k = -_radius; k <= _radius; ++k) {
                const auto *row = reinterpret_cast<const QRgba64 *>(
                    horizontal.constScanLine(qBound(0, k, h - 1)));
                for (int x = first; x < last; ++x) {
                    const auto c   = row[x];
                    auto      &sum = sums[x - first];
                    sum.red += c.red();
                    sum.green += c.green();
                    sum.blue += c.blue();
                    sum.alpha += c.alpha();
                }
            }
            for (int y = 0; y < h; ++y) {
                auto       *out     = reinterpret_cast<QRgba64 *>(destination + y * stride);
                const auto *removed = reinterpret_cast<const QRgba64 *>(
                    horizontal.constScanLine(qBound(0, y - _radius, h - 1)));
                const auto *added = reinterpret_cast<const QRgba64 *>(
                    horizontal.constScanLine(qBound(0, y + _radius + 1, h - 1)));
                for (int x = first; x < last; ++x) {
                    auto &sum    = sums[x - first];
                    out[x]       = QRgba64::fromRgba64(sum.red / window, sum.green / window,
                                                       sum.blue / window, sum.alpha / window);
                    const auto a = added[x], r = removed[x];
                    sum.red += qint64(a.red()) - r.red();
                    sum.green += qint64(a.green()) - r.green();
                    sum.blue += qint64(a.blue()) - r.blue();
                    sum.alpha += qint64(a.alpha()) - r.alpha();
                }
            }
        });
        return result;
    }
    const QImage input = _source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
#ifdef PHOTOCRAP_USE_ACCELERATE
    QImage        accelerated = ImageUtils::blank(_source.size());
    vImage_Buffer sourceBuffer{const_cast<uchar *>(input.constBits()), vImagePixelCount(h),
                               vImagePixelCount(w), size_t(input.bytesPerLine())};
    vImage_Buffer destinationBuffer{accelerated.bits(), vImagePixelCount(h), vImagePixelCount(w),
                                    size_t(accelerated.bytesPerLine())};
    const vImage_Error error =
        vImageBoxConvolve_ARGB8888(&sourceBuffer, &destinationBuffer, nullptr, 0, 0,
                                   uint32_t(window), uint32_t(window), nullptr, kvImageEdgeExtend);
    if (error == kvImageNoError)
        return accelerated;
#endif
    QImage horizontal = ImageUtils::blank(_source.size()),
           result     = ImageUtils::blank(_source.size());
    auto   pass       = [&](const QImage &_src, QImage &_dst, bool _vertical) {
        const int major = _vertical ? w : h, minor = _vertical ? h : w;
        const int jobs = qMin(major, qMax(1, QThreadPool::globalInstance()->maxThreadCount() * 2));
        QVector<int> blocks(jobs);
        std::iota(blocks.begin(), blocks.end(), 0);
        ImageUtils::blockingMap(blocks, [&](int _block) {
            const int first = major * _block / jobs, last = major * (_block + 1) / jobs;
            for (int a = first; a < last; ++a) {
                qint64 r = 0, g = 0, b = 0, alpha = 0;
                auto   sample = [&](int _pos, int _sign) {
                    const int  p = qBound(0, _pos, minor - 1);
                    const auto row =
                        reinterpret_cast<const QRgb *>(_src.constScanLine(_vertical ? p : a));
                    const QRgb c = row[_vertical ? a : p];
                    r += _sign * qRed(c);
                    g += _sign * qGreen(c);
                    b += _sign * qBlue(c);
                    alpha += _sign * qAlpha(c);
                };
                for (int k = -_radius; k <= _radius; ++k)
                    sample(k, 1);
                for (int n = 0; n < minor; ++n) {
                    auto row = reinterpret_cast<QRgb *>(_dst.scanLine(_vertical ? n : a));
                    row[_vertical ? a : n] = qRgba(int(r / window), int(g / window),
                                                   int(b / window), int(alpha / window));
                    sample(n - _radius, -1);
                    sample(n + _radius + 1, 1);
                }
            }
        });
    };
    pass(input, horizontal, false);
    pass(horizontal, result, true);
    return result;
}
QImage Document::gaussianBlurImage(const QImage &_source, qreal _radius)
{
    if (_source.isNull() || _radius <= 0)
        return _source;
    // Three box convolutions closely approximate a Gaussian while retaining
    // the platform accelerated O(n) implementation of each pass.
    const int boxRadius = qBound(1, qRound(_radius), 100);
    QImage    result    = _source;
    for (int pass = 0; pass < 3; ++pass)
        result = blurImage(result, boxRadius);
    return result;
}
QImage Document::motionBlurImage(const QImage &_source, qreal _distance, qreal _angle)
{
    if (_source.isNull() || _distance <= 0)
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P            = ImageUtils::PixelAccess<Pixel>;
        const QImage input = _source.convertToFormat(P::premultiplied);
        QImage       result(input.size(), P::premultiplied);
        result.setColorSpace(QColorSpace::SRgb);
        _distance            = qBound(0., _distance, 200.);
        _angle               = qDegreesToRadians(_angle);
        const int    samples = qBound(3, qRound(_distance / 4.) * 2 + 1, 33), half = samples / 2;
        const qreal  dx = std::cos(_angle) * _distance / qMax(1, samples - 1),
                     dy = std::sin(_angle) * _distance / qMax(1, samples - 1);
        QVector<int> rows(input.height());
        std::iota(rows.begin(), rows.end(), 0);
        ImageUtils::blockingMap(rows, [&](int _y) {
            auto output = reinterpret_cast<Pixel *>(result.scanLine(_y));
            for (int x = 0; x < input.width(); ++x) {
                double a = 0, r = 0, g = 0, b = 0;
                for (int sample = -half; sample <= half; ++sample) {
                    const int   sx    = qBound(0, qRound(x + sample * dx), input.width() - 1);
                    const int   sy    = qBound(0, qRound(_y + sample * dy), input.height() - 1);
                    const auto  row   = reinterpret_cast<const Pixel *>(input.constScanLine(sy));
                    const Pixel pixel = row[sx];
                    a += P::alpha(pixel);
                    r += P::red(pixel);
                    g += P::green(pixel);
                    b += P::blue(pixel);
                }
                output[x] = P::rgba(r / samples, g / samples, b / samples, a / samples);
            }
        });
        return result;
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
QImage Document::unsharpMaskImage(const QImage &_source, qreal _radius, qreal _amount,
                                  int _threshold)
{
    if (_source.isNull() || _amount <= 0)
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P            = ImageUtils::PixelAccess<Pixel>;
        const QImage input = _source.convertToFormat(P::format);
        const QImage smooth =
            gaussianBlurImage(_source, qMax(.1, _radius)).convertToFormat(P::format);
        QImage      result(input.size(), P::format);
        const qreal gain = qBound(0., _amount, 300.) / 100.;
        _threshold       = qBound(0, _threshold, 255);
        QVector<int> rows(input.height());
        std::iota(rows.begin(), rows.end(), 0);
        ImageUtils::blockingMap(rows, [&](int _y) {
            const auto src  = reinterpret_cast<const Pixel *>(input.constScanLine(_y));
            const auto blur = reinterpret_cast<const Pixel *>(smooth.constScanLine(_y));
            auto       dst  = reinterpret_cast<Pixel *>(result.scanLine(_y));
            for (int x = 0; x < input.width(); ++x) {
                auto sharpen = [&](double _value, double _soft) {
                    const double delta = _value - _soft;
                    return qBound(0.,
                                  _value + (qAbs(delta) >= _threshold ? P::round(delta * gain) : 0),
                                  255.);
                };
                dst[x] = P::rgba(sharpen(P::red(src[x]), P::red(blur[x])),
                                 sharpen(P::green(src[x]), P::green(blur[x])),
                                 sharpen(P::blue(src[x]), P::blue(blur[x])), P::alpha(src[x]));
            }
        });
        result.setColorSpace(QColorSpace::SRgb);
        return result.convertToFormat(P::premultiplied);
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
QImage Document::highPassImage(const QImage &_source, qreal _radius)
{
    if (_source.isNull())
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P            = ImageUtils::PixelAccess<Pixel>;
        const QImage input = _source.convertToFormat(P::format),
                     smooth =
                         gaussianBlurImage(_source, qMax(.1, _radius)).convertToFormat(P::format);
        QImage       result(input.size(), P::format);
        QVector<int> rows(input.height());
        std::iota(rows.begin(), rows.end(), 0);
        ImageUtils::blockingMap(rows, [&](int _y) {
            const auto src  = reinterpret_cast<const Pixel *>(input.constScanLine(_y));
            const auto blur = reinterpret_cast<const Pixel *>(smooth.constScanLine(_y));
            auto       dst  = reinterpret_cast<Pixel *>(result.scanLine(_y));
            for (int x = 0; x < input.width(); ++x)
                dst[x] = P::rgba(qBound(0., P::red(src[x]) - P::red(blur[x]) + 128, 255.),
                                 qBound(0., P::green(src[x]) - P::green(blur[x]) + 128, 255.),
                                 qBound(0., P::blue(src[x]) - P::blue(blur[x]) + 128, 255.),
                                 P::alpha(src[x]));
        });
        result.setColorSpace(QColorSpace::SRgb);
        return result.convertToFormat(P::premultiplied);
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
QImage Document::mosaicImage(const QImage &_source, int _cellSize, const QPoint &_origin,
                             const QSize &_documentSize)
{
    if (_source.isNull() || _cellSize <= 1)
        return _source;
    _cellSize = qBound(2, _cellSize, 200);
    using namespace PhotoCrap::ImageSampling;
    const auto size    = _documentSize.isEmpty() ? _source.size() : _documentSize;
    const auto reduced = mosaicReducedSize(size, _cellSize);
    if (size == _source.size())
        return _source.scaled(reduced, Qt::IgnoreAspectRatio, Qt::FastTransformation)
            .scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation);

    auto [xs, ys] = mosaicSampleAxes(size, reduced, ImageUtils::is16Bit(_source));
    if (xs.size() != size.width() || ys.size() != size.height())
        return {};
    auto result = _source.copy();
    if (result.isNull())
        return {};
    const int bytes = _source.depth() / 8;
    // Only the outer halo can address pixels outside this input region. The
    // compositor discards those edge samples after all following passes.
    for (int x = 0; x < result.width(); ++x)
        xs[x] = qBound(0, xs[x + _origin.x()] - _origin.x(), _source.width() - 1) * bytes;
    for (int y = 0; y < result.height(); ++y) {
        const int   sy  = qBound(0, ys[y + _origin.y()] - _origin.y(), _source.height() - 1);
        const auto *src = _source.constScanLine(sy);
        auto       *dst = result.scanLine(y);
        for (int x = 0; x < result.width(); ++x)
            std::memcpy(dst + x * bytes, src + xs[x], size_t(bytes));
    }
    return result;
}
QImage Document::noiseImage(const QImage &_source, qreal _amount, const QPoint &_origin)
{
    if (_source.isNull() || _amount <= 0)
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P                = ImageUtils::PixelAccess<Pixel>;
        QImage       result    = _source.convertToFormat(P::format);
        const int    amplitude = PhotoCrap::Filters::noiseAmplitude(_amount, P::wide);
        QVector<int> rows(result.height());
        std::iota(rows.begin(), rows.end(), 0);
        ImageUtils::blockingMap(rows, [&](int _y) {
            auto row = reinterpret_cast<Pixel *>(result.scanLine(_y));
            for (int x = 0; x < result.width(); ++x) {
                const Pixel pixel = row[x];
                quint32     hash = PhotoCrap::Filters::noiseSeed(x + _origin.x(), _y + _origin.y());
                auto delta = [&]() { return PhotoCrap::Filters::noiseDelta(hash, amplitude); };
                row[x] = P::rgba(qBound(0., P::red(pixel) + delta(), 255.),
                                 qBound(0., P::green(pixel) + delta(), 255.),
                                 qBound(0., P::blue(pixel) + delta(), 255.), P::alpha(pixel));
            }
        });
        result.setColorSpace(QColorSpace::SRgb);
        return result.convertToFormat(P::premultiplied);
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
QImage Document::frequencyImage(const Layer &_layer, const QRect &_region) const
{
    if (_layer.source.isNull())
        return {};
    // Only render workers use disk. Small previews and UI thumbnail requests
    // stay in RAM and never perform filesystem work on the input thread.
    const bool useScratch = !_region.isValid() && m_scratchCache &&
                            _layer.source.sizeInBytes() >= 16LL * 1024 * 1024 &&
                            QThreadPool::globalInstance()->contains(QThread::currentThread());
    const auto cachedBand = [&](const QString &_key) {
        if (const auto cached = m_frequencyCache.object(_key))
            return *cached;
        QImage image = useScratch ? m_scratchCache->find(_key) : QImage{};
        if (!image.isNull())
            m_frequencyCache.insert(_key, new QImage(image),
                                    int((image.sizeInBytes() + 1023) / 1024));
        return image;
    };
    const auto storeBand = [&](const QString &_key, const QImage &_image) {
        if (_image.isNull())
            return;
        m_frequencyCache.insert(_key, new QImage(_image),
                                int((_image.sizeInBytes() + 1023) / 1024));
        if (useScratch)
            m_scratchCache->insert(_key, _image);
    };
    const auto render = [&]<typename Pixel>() -> QImage {
        using P                = ImageUtils::PixelAccess<Pixel>;
        const int radius       = qBound(1, _layer.parameters.value("radius", 8).toInt(), 100);
        const auto splitBand = [&](const QImage &_source, const QImage &_low, const QRect &_area) {
            if (_source.isNull() || _low.size() != _source.size())
                return QImage{};
            QImage result(_area.size(), P::format);
            if (result.isNull())
                return QImage{};
            QVector<int> rows(_area.height());
            std::iota(rows.begin(), rows.end(), 0);
            ImageUtils::blockingMap(rows, [&](int _y) {
                const int  row = _area.y() + _y;
                const auto s =
                    reinterpret_cast<const Pixel *>(_source.constScanLine(row)) + _area.x();
                const auto l = reinterpret_cast<const Pixel *>(_low.constScanLine(row)) + _area.x();
                auto       out   = reinterpret_cast<Pixel *>(result.scanLine(_y));
                const auto split = [](double _sourceValue, double _lowValue) {
                    if constexpr (P::wide)
                        return (_sourceValue - _lowValue + 255.) / 2.;
                    else
                        return double((int(_sourceValue) - int(_lowValue) + 256) / 2);
                };
                for (int x = 0; x < _area.width(); ++x)
                    out[x] = P::rgba(split(P::red(s[x]), P::red(l[x])),
                                     split(P::green(s[x]), P::green(l[x])),
                                     split(P::blue(s[x]), P::blue(l[x])), P::alpha(s[x]));
            });
            result = result.convertToFormat(P::premultiplied);
            result.setColorSpace(_layer.source.colorSpace());
            return result;
        };
        qreal     previewScale = 1.;
        if (m_frequencyPreviewDraft && qMax(_layer.source.width(), _layer.source.height()) > 960)
            previewScale = 960. / qreal(qMax(_layer.source.width(), _layer.source.height()));
        const QString cacheBase =
            QString::number(_layer.source.cacheKey()) + QLatin1Char('/') + QString::number(radius) +
            (previewScale < 1
                 ? QStringLiteral("/draft/") +
                       QString::number(qMax(1, qRound(_layer.source.width() * previewScale)))
                 : QStringLiteral("/full"));
        const QString lowKey  = QStringLiteral("low/") + cacheBase;
        const QString highKey = QStringLiteral("high/") + cacheBase;
        if (_region.isValid()) {
            const bool lowBand = _layer.kind == QStringLiteral("frequencyLow");
            if (const auto cached = m_frequencyCache.object(lowBand ? lowKey : highKey))
                return cached->copy(_region);
            const QRect work   = _region.adjusted(-radius, -radius, radius, radius)
                                     .intersected(_layer.source.rect());
            const QRect local  = _region.translated(-work.topLeft());
            const auto  source = _layer.source.region(work).convertToFormat(P::format);
            const auto  low    = blurImage(source, radius).convertToFormat(P::format);
            if (low.isNull())
                return {};
            if (lowBand)
                return low.copy(local);
            return splitBand(source, low, local);
        }
        // A cached high band is complete on its own. Looking up/rebuilding its
        // low band first can evict this very result from the byte-bounded LRU.
        if (_layer.kind != QStringLiteral("frequencyLow")) {
            const QImage cachedHigh = cachedBand(highKey);
            if (!cachedHigh.isNull())
                return cachedHigh;
        }
        QImage low = cachedBand(lowKey);
        if (low.isNull()) {
            QImage source = _layer.source.convertToFormat(P::format);
            if (previewScale < 1)
                source = source.scaled(qMax(1, qRound(source.width() * previewScale)),
                                       qMax(1, qRound(source.height() * previewScale)),
                                       Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            low = blurImage(source, qMax(1, qRound(radius * previewScale)))
                      .convertToFormat(P::format);
            if (previewScale < 1)
                low = low.scaled(_layer.source.size(), Qt::IgnoreAspectRatio,
                                 Qt::SmoothTransformation);
            storeBand(lowKey, low);
        }
        if (_layer.kind == QStringLiteral("frequencyLow"))
            return low;
        const auto result =
            splitBand(_layer.source.convertToFormat(P::format), low, _layer.source.rect());
        storeBand(highKey, result);
        return result;
    };
    return ImageUtils::is16Bit(_layer.source) ? render.template operator()<QRgba64>()
                                              : render.template operator()<QRgb>();
}
namespace
{
template <typename Pixel, typename Function>
QImage adjustRows(const QImage &source, Function process)
{
    using P      = ImageUtils::PixelAccess<Pixel>;
    QImage image = source.convertToFormat(P::format);
    uchar *data  = image.bits();
    if (!data)
        return {};
    const qsizetype stride = image.bytesPerLine();
    const int       width  = image.width();
    QVector<int>    rows(image.height());
    std::iota(rows.begin(), rows.end(), 0);
    ImageUtils::blockingMap(
        rows, [&](int y) { process(reinterpret_cast<Pixel *>(data + y * stride), width, y); });
    return image.convertToFormat(P::premultiplied);
}

double luminance(double r, double g, double b)
{
    return .2126 * r + .7152 * g + .0722 * b;
}

// Use a scene-wide highlight percentile as atmospheric light. A local estimate
// would give the same subject different colours on opposite sides of a tile.
template <class Pixel>
std::array<double, 3> atmosphere(const QImage &source)
{
    using P                                   = ImageUtils::PixelAccess<Pixel>;
    const auto                          input = source.convertToFormat(P::format);
    std::array<std::array<int, 256>, 3> histogram{};
    int                                 count = 0;
    const int step = std::max(1, int(std::sqrt(double(input.width()) * input.height() / 65536.)));
    for (int y = 0; y < input.height(); y += step) {
        const auto *row = reinterpret_cast<const Pixel *>(input.constScanLine(y));
        for (int x = 0; x < input.width(); x += step) {
            const auto p = row[x];
            if (!P::alpha(p))
                continue;
            ++histogram[0][qRound(P::red(p))];
            ++histogram[1][qRound(P::green(p))];
            ++histogram[2][qRound(P::blue(p))];
            ++count;
        }
    }
    std::array<double, 3> white{};
    for (int c = 0; c < 3; ++c) {
        int n = 0;
        for (int i = 0; i < 256; ++i) {
            n += histogram[c][i];
            if (n >= count * .99) {
                white[c] = i;
                break;
            }
        }
    }
    return white;
}

template <class Pixel>
QImage photoshopClarityDehaze(const QImage &source, const QImage &neighborhood, double clarity,
                              double dehaze)
{
    using P         = ImageUtils::PixelAccess<Pixel>;
    const auto base = neighborhood.convertToFormat(P::format);
    if (base.isNull())
        return {};
    const auto white = dehaze != 0. ? atmosphere<Pixel>(source) : std::array<double, 3>{};
    // Measured change in transmission at five Dehaze settings across a neutral step chart.
    constexpr double response[5][9] = {
        {-.267, -.444, -.592, -.704, -.764, -.779, -.825, -.871, -1.},
        {0, -.166, -.251, -.358, -.417, -.432, -.476, -.516, -.57},
        {},
        {0, .054, .11, .17, .244, .274, .317, .387, .57},
        {0, .117, .241, .415, .583, .653, .794, .903, 1.43}};
    const double          setting = 2. * (1. + dehaze);
    const int             lo      = std::min(int(setting), 3);
    std::array<double, 9> gain{};
    for (int i = 0; i < 9; ++i)
        gain[i] = std::lerp(response[lo][i], response[lo + 1][i], setting - lo);
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int y) {
        const auto *mean = reinterpret_cast<const Pixel *>(base.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            const auto   p = row[x], m = mean[x];
            const double local        = luminance(P::red(m), P::green(m), P::blue(m));
            const double l            = luminance(P::red(p), P::green(p), P::blue(p));
            const double position     = local * 8. / 255.;
            const int    i            = std::min(int(position), 7);
            const double transmission = .9 * std::lerp(gain[i], gain[i + 1], position - i);
            const double detail       = l - local;
            const double shift        = clarity < 0. ? clarity * detail * l / 255. * 1.15
                                                     : clarity * detail / (1. + std::abs(detail) / 64.);
            auto         channel      = [&](double c, int k) {
                return c + (c - white[k]) * transmission + shift;
            };
            row[x] = P::rgba(channel(P::red(p), 0), channel(P::green(p), 1), channel(P::blue(p), 2),
                             P::alpha(p));
        }
    });
}

template <typename Pixel>
QImage clarityDehaze(const QImage &source, const QImage &neighborhood, double clarity,
                     double dehaze)
{
    using P = ImageUtils::PixelAccess<Pixel>;
    const QImage mean = neighborhood.convertToFormat(P::format);
    if (mean.isNull())
        return {};
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int y) {
        const auto *base = reinterpret_cast<const Pixel *>(mean.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            const auto p = row[x], b = base[x];
            const double r = P::red(p), g = P::green(p), blue = P::blue(p);
            const double local = luminance(P::red(b), P::green(b), P::blue(b));
            const double detail = luminance(r, g, blue) - local;
            // Broad luminance contrast with a soft limit around silhouettes.
            const double shift = clarity * detail / (1. + std::abs(detail) / 48.);
            // A bright neighborhood in all three channels suggests scattered light.
            // Invert a white veil for positive correction, or mix one in for negative values.
            const double airlight = std::min({P::red(b), P::green(b), P::blue(b)}) / 255.;
            const double veil = .65 * dehaze * airlight;
            const double gain = veil > 0. ? 1. / (1. - veil) : 1. + veil;
            const auto channel = [&](double c) { return 255. + (c + shift - 255.) * gain; };
            row[x] = P::rgba(channel(r), channel(g), channel(blue), P::alpha(p));
        }
    });
}

// Sample a continuous monochrome noise field in document coordinates so adjacent
// preview tiles and the exported image share the same grain.
double grainSample(double x, double y, quint32 salt)
{
    const int ix = qFloor(x), iy = qFloor(y);
    const auto smooth = [](double t) { return t * t * (3. - 2. * t); };
    const double fx = smooth(x - ix), fy = smooth(y - iy);
    const auto sample = [salt](int col, int row) {
        quint32 seed = PhotoCrap::Filters::noiseSeed(col, row) ^ salt;
        return PhotoCrap::Filters::noiseDelta(seed, 32767) / 32767.;
    };
    return std::lerp(std::lerp(sample(ix, iy), sample(ix + 1, iy), fx),
                     std::lerp(sample(ix, iy + 1), sample(ix + 1, iy + 1), fx), fy);
}

// A seeded monochrome field with a short separable kernel. Size and roughness
// determine the measured RMS contrast and one-pixel correlation independently.
template <class Pixel>
QImage photoshopGrain(const QImage &source, const QVariantMap &params, QPoint origin)
{
    using P             = ImageUtils::PixelAccess<Pixel>;
    const double amount = qBound(0., params.value("amount").toDouble(), 100.);
    if (!amount)
        return source;
    const double size   = qBound(0., (params.value("size", 2.).toDouble() - 1.) / 7., 1.);
    const double rough  = qBound(0., params.value("roughness", 50).toDouble() / 100., 1.);
    const double weight = .60 * size * std::pow(rough, 1.9);
    const double rms    = amount *
                       (.384 + .07 * std::pow(1. - rough, 2.) + .205 * std::pow(rough, 6.)) /
                       (1. + 1.4 * size * std::pow(rough, .7));
    const quint32 seed  = quint32(params.value("seed").toInt());
    const QSizeF  scale = params.value("_grainFootprint", QSizeF(1, 1)).toSizeF();
    const int     nx = qBound(1, qCeil(scale.width()), 4), ny = qBound(1, qCeil(scale.height()), 4);
    const double  gain =
        rms / (1. + 2. * weight * weight) /
        std::sqrt(std::max(1., scale.width() / nx) * std::max(1., scale.height() / ny)) / (nx * ny);
    auto white = [&](int x, int y) {
        quint32 hash = PhotoCrap::Filters::noiseSeed(x, y) ^ seed;
        hash         = (hash ^ (hash >> 16)) * 0x7feb352du;
        hash         = (hash ^ (hash >> 15)) * 0x846ca68bu;
        hash ^= hash >> 16;
        // Four uniform bytes give a centered, nearly Gaussian unit-variance sample.
        return (double((hash & 255) + ((hash >> 8) & 255) + ((hash >> 16) & 255) + (hash >> 24)) -
                510.) /
               147.8;
    };
    auto sample = [&](int x, int y) {
        auto horizontal = [&](int row) {
            return white(x, row) + weight * (white(x - 1, row) + white(x + 1, row));
        };
        return horizontal(y) + weight * (horizontal(y - 1) + horizontal(y + 1));
    };
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int y) {
        for (int x = 0; x < width; ++x) {
            double sum = 0.;
            for (int j = 0; j < ny; ++j)
                for (int i = 0; i < nx; ++i) {
                    const int px = qFloor((origin.x() + x + (i + .5) / nx) * scale.width());
                    const int py = qFloor((origin.y() + y + (j + .5) / ny) * scale.height());
                    sum += sample(px, py);
                }
            const auto p = row[x];
            row[x]       = P::rgba(P::red(p) + gain * sum, P::green(p) + gain * sum,
                                   P::blue(p) + gain * sum, P::alpha(p));
        }
    });
}

template <typename Pixel>
QImage filmGrain(const QImage &source, const QVariantMap &params, const QPoint &origin)
{
    using P             = ImageUtils::PixelAccess<Pixel>;
    const double amount = qBound(0., params.value("amount").toDouble(), 100.) * .24;
    if (amount == 0.)
        return source;
    const double size = qBound(1., params.value("size", 2.).toDouble(), 8.);
    const double roughness = qBound(0., params.value("roughness", 50).toDouble(), 100.) / 100.;
    // Keep RMS contrast stable while mixing the coarse and fine bands.
    const double strength = amount / std::sqrt(1. + roughness * roughness);
    const QSizeF footprint = params.value("_grainFootprint", QSizeF(1., 1.)).toSizeF();
    const int nx = qBound(1, qCeil(footprint.width()), 4);
    const int ny = qBound(1, qCeil(footprint.height()), 4);
    const double stepX = footprint.width() / nx, stepY = footprint.height() / ny;
    // At very low zoom a single subsample represents several independent grain cells.
    const auto attenuation = [&](double cell) {
        return std::sqrt(qMin(1., cell / stepX) * qMin(1., cell / stepY));
    };
    const quint32 seed = quint32(params.value("seed", 0).toInt());
    const double coarseGain = attenuation(size);
    const double fineGain = roughness * attenuation(qMax(1., size / 2.3));
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int y) {
        for (int x = 0; x < width; ++x) {
            double noise = 0.;
            for (int j = 0; j < ny; ++j) {
                const double gy = ((origin.y() + y) * footprint.height() + (j + .5) * stepY - .5) / size;
                for (int i = 0; i < nx; ++i) {
                    const double gx = ((origin.x() + x) * footprint.width() + (i + .5) * stepX - .5) / size;
                    noise += coarseGain * grainSample(gx, gy, seed ^ 0xb5297a4du)
                             + fineGain * grainSample(gx * 2.3, gy * 2.3, seed ^ 0x68e31da4u);
                }
            }
            const auto p = row[x];
            const double r = P::red(p), g = P::green(p), b = P::blue(p);
            const double luma = luminance(r, g, b) / 255.;
            const double shift = strength * noise / (nx * ny) * (4. * luma * (1. - luma));
            row[x] = P::rgba(r + shift, g + shift, b + shift, P::alpha(p));
        }
    });
}

std::array<double, 3> tintVector(double hue, double saturation)
{
    const QColor color = QColor::fromHsvF(std::fmod(qBound(0., hue, 360.), 360.) / 360., 1., 1.);
    const double gray  = luminance(color.redF(), color.greenF(), color.blueF());
    return {(color.redF() - gray) * saturation, (color.greenF() - gray) * saturation,
            (color.blueF() - gray) * saturation};
}

template <typename Pixel>
QImage splitToning(const QImage &source, const QVariantMap &params)
{
    using P                = ImageUtils::PixelAccess<Pixel>;
    const double shadowSat = qBound(0., params.value("shadowSaturation").toDouble(), 100.) / 100.;
    const double highlightSat =
        qBound(0., params.value("highlightSaturation").toDouble(), 100.) / 100.;
    if (shadowSat == 0. && highlightSat == 0.)
        return source;
    const auto   shadows    = tintVector(params.value("shadowHue").toDouble(), shadowSat);
    const auto   highlights = tintVector(params.value("highlightHue").toDouble(), highlightSat);
    const double balance    = qBound(-100., params.value("balance").toDouble(), 100.) * .0025;
    const auto   smoothstep = [](double t) {
        t = qBound(0., t, 1.);
        return t * t * (3. - 2. * t);
    };
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int) {
        for (int x = 0; x < width; ++x) {
            const auto                  p = row[x];
            const std::array<double, 3> rgb{P::red(p), P::green(p), P::blue(p)};
            const double                y = luminance(rgb[0], rgb[1], rgb[2]) / 255.;
            // As in Lumora, the two tonal ranges overlap around the midtones.
            const double          dark     = 1. - smoothstep((y + balance) / .6);
            const double          light    = smoothstep((y + balance - .4) / .6);
            const double          envelope = 255. * .35 * 4. * y * (1. - y);
            std::array<double, 3> tint;
            double                scale = 1.;
            for (int i = 0; i < 3; ++i) {
                tint[i] = envelope * (shadows[i] * dark + highlights[i] * light);
                if (tint[i] > 0.)
                    scale = std::min(scale, (255. - rgb[i]) / tint[i]);
                else if (tint[i] < 0.)
                    scale = std::min(scale, -rgb[i] / tint[i]);
            }
            row[x] = P::rgba(rgb[0] + scale * tint[0], rgb[1] + scale * tint[1],
                             rgb[2] + scale * tint[2], P::alpha(p));
        }
    });
}

template <typename Pixel>
QImage textureContrast(const QImage &source, const QImage &fine, const QImage &coarse, double gain)
{
    using P            = ImageUtils::PixelAccess<Pixel>;
    const QImage inner = fine.convertToFormat(P::format);
    const QImage outer = coarse.convertToFormat(P::format);
    if (inner.isNull() || outer.isNull())
        return {};
    const auto light = [](Pixel p) { return luminance(P::red(p), P::green(p), P::blue(p)); };
    return adjustRows<Pixel>(source, [&](Pixel *row, int width, int y) {
        const auto *a = reinterpret_cast<const Pixel *>(inner.constScanLine(y));
        const auto *b = reinterpret_cast<const Pixel *>(outer.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            const auto   p = row[x];
            const double r = P::red(p), g = P::green(p), blue = P::blue(p);
            const double detail = light(a[x]) - light(b[x]);
            // Limit halos around strong edges. A common shift preserves channel differences.
            const double edge  = detail / 24.;
            const double shift = qBound(-std::min({r, g, blue}), gain * detail / (1. + edge * edge),
                                        255. - std::max({r, g, blue}));
            row[x]             = P::rgba(r + shift, g + shift, blue + shift, P::alpha(p));
        }
    });
}
} // namespace

QImage Document::adjustedImage(const QImage &_source, const QString &_type, const QVariantMap &_p,
                               const QPoint &_origin, const QSize &_documentSize)
{
    if (_source.isNull())
        return _source;
    const auto render = [&]<typename Pixel>() -> QImage {
        using P = ImageUtils::PixelAccess<Pixel>;
        if (_type == "solidColor") {
            QImage result(_source.size(), P::premultiplied);
            result.fill(QColor(_p.value("color", QStringLiteral("#000000")).toString()));
            result.setColorSpace(QColorSpace::SRgb);
            return result;
        }
        if (_type == "curves")
            return PhotoCrap::Filters::applyCurves(_source, _p);
        if (_type == "levels")
            return PhotoCrap::Filters::applyLevels(_source, _p);
        if (_type == "blackWhite")
            return PhotoCrap::Filters::applyBlackWhite(_source, _p);
        if (_type == "brightnessContrast")
            return PhotoCrap::Filters::applyBrightnessContrast(_source, _p);
        if (_type == "channelMixer")
            return PhotoCrap::Filters::applyChannelMixer(_source, _p);
        if (_type == "gradientMap")
            return PhotoCrap::Filters::applyGradientMap(_source, _p);
        if (_type == "color")
            return PhotoCrap::Filters::applyColor(_source, _p);
        if (_type == "hueSaturation")
            return PhotoCrap::Filters::applyHueSaturation(_source, _p);
        if (_type == "invert")
            return PhotoCrap::Filters::applyInvert(_source, _p);
        if (_type == "exposure")
            return PhotoCrap::Filters::applyExposure(_source, _p);
        if (_type == "vibrance")
            return PhotoCrap::Filters::applyVibrance(_source, _p);
        if (_type == "colorLookup")
            return PhotoCrap::Filters::applyColorLookup(_source, _p, _origin);
        if (_type == "light")
            return PhotoCrap::Filters::applyLight(_source, _p);
        if (_type == "photoFilter")
            return PhotoCrap::Filters::applyPhotoFilter(_source, _p);
        if (_type == "posterize")
            return PhotoCrap::Filters::applyPosterize(_source, _p);
        if (_type == "selectiveColor")
            return PhotoCrap::Filters::applySelectiveColor(_source, _p);
        if (_type == "threshold")
            return PhotoCrap::Filters::applyThreshold(_source, _p);
        if (_type == "colorBalance")
            return PhotoCrap::Filters::applyColorBalance(_source, _p);
        if (_type == "splitToning")
            return splitToning<Pixel>(_source, _p);
        if (_type == "denoise")
            return PhotoCrap::Denoise::adjust(_source, _p.value("amount", 60.).toDouble());
        if (_type == "grain")
            return _p.value("photoshopAdjustment").toBool()
                       ? photoshopGrain<Pixel>(_source, _p, _origin)
                       : filmGrain<Pixel>(_source, _p, _origin);
        if (_type == "clarityDehaze") {
            const double clarity = qBound(-100., _p.value("clarity").toDouble(), 100.) / 100.;
            const double dehaze  = qBound(-100., _p.value("dehaze").toDouble(), 100.) / 100.;
            if (clarity == 0. && dehaze == 0.)
                return _source;
            const auto base = blurImage(_source, _p.value("radius", 18).toInt());
            return _p.value("photoshopAdjustment").toBool()
                       ? photoshopClarityDehaze<Pixel>(_source, base, clarity, dehaze)
                       : clarityDehaze<Pixel>(_source, base, clarity, dehaze);
        }
        if (_type == "texture") {
            const double gain = qBound(-100., _p.value("amount").toDouble(), 100.) / 100.;
            if (gain == 0.)
                return _source;
            const int    radius = qBound(1, qRound(_p.value("radius", 4.).toDouble()), 100);
            const QImage fine   = blurImage(_source, radius / 4);
            return textureContrast<Pixel>(_source, fine, blurImage(fine, radius), gain);
        }
        if (_type == "gaussianBlur")
            return gaussianBlurImage(_source, _p.value("radius", 8.).toDouble());
        if (_type == "motionBlur")
            return motionBlurImage(_source, _p.value("distance", 20.).toDouble(),
                                   _p.value("angle", 0.).toDouble());
        if (_type == "boxBlur")
            return blurImage(_source, qRound(_p.value("radius", 8.).toDouble()));
        if (_type == "unsharpMask")
            return unsharpMaskImage(_source, _p.value("radius", 2.).toDouble(),
                                    _p.value("amount", 100.).toDouble(),
                                    _p.value("threshold", 0).toInt());
        if (_type == "highPass")
            return highPassImage(_source, _p.value("radius", 4.).toDouble());
        if (_type == "mosaic")
            return mosaicImage(_source, _p.value("cellSize", 12).toInt(), _origin, _documentSize);
        if (_type == "noise")
            return noiseImage(_source, _p.value("amount", 8.).toDouble(), _origin);
        return _source;
    };
    return ImageUtils::is16Bit(_source) ? render.template operator()<QRgba64>()
                                        : render.template operator()<QRgb>();
}
