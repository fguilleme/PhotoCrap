#include "PortraitRetouch.h"
#include "ImagePixels.h"
#include <QLineF>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace PhotoCrap::Portrait
{
namespace
{
double ramp(double a, double b, double value)
{
    return std::clamp((value - a) / (b - a), 0., 1.);
}

// Coordinates are in eye separations so the masks follow both scale and head tilt.
double oval(QPointF p, QPointF center, double rx, double ry)
{
    const double x = (p.x() - center.x()) / rx, y = (p.y() - center.y()) / ry;
    return 1. - ramp(0.64, 1., x * x + y * y);
}

// Measure the strip above the lip in the frame formed by the mouth corners
// and nose tip. This follows a tilted mouth and an off-center nose in profile.
auto upperLipClearance(QPointF left, QPointF right, QPointF nose)
{
    const QPointF mouth = (left + right) * .5;
    const QPointF halfWidth = right - mouth, toNose = nose - mouth;
    const double area = halfWidth.x() * toNose.y() - halfWidth.y() * toNose.x();
    const bool valid = std::abs(area) > 1e-5;
    const QPointF across = valid ? QPointF(toNose.y(), -toNose.x()) / area : QPointF();
    const QPointF up = valid ? QPointF(-halfWidth.y(), halfWidth.x()) / area : QPointF();
    return [=](QPointF p) {
        if (!valid)
            return 1.;
        const double side = std::abs(QPointF::dotProduct(p - mouth, across));
        const double height = QPointF::dotProduct(p - mouth, up);
        const double x = std::max(0., side - .58) / .52, y = (height - .31) / .41;
        const double fade = ramp(1., 2.56, x * x + y * y);
        return fade * fade * (3. - 2. * fade);
    };
}

// Signed eye coordinates run outwards from the pupil on either side. The
// rounded rectangle includes both canthi, the upper lid and the brow arch.
double outsideOrbit(QPointF p, int sign, double size)
{
    const double x = (sign * p.x() - .5) / size, y = p.y() / size;
    // The inner canthus needs a wide margin at eye level. Carrying that
    // margin up the whole brow masks clear skin between the two eyebrows.
    // Connected edges still protect the actual brow beyond this envelope.
    const double brow = ramp(.16, .36, -y);
    const double inner = std::lerp(-.26, -.08, brow);
    const double dx = (x - std::clamp(x, inner, .34)) / (x < inner ? std::lerp(.25, .09, brow) : .25);
    const double dy = (y - std::clamp(y, -.45, -.03)) / .23;
    return ramp(1., 1.35 * 1.35, dx * dx + dy * dy);
}

// Sample the brow as a dark band between two lighter strips of skin.
// Only a band confirmed across adjacent columns can release skin above it.
template <class LightAt>
auto browClearance(LightAt lightAt)
{
    constexpr int columns = 81;
    std::array<double, columns> upper;
    upper.fill(-1.);
    for (int i = 0; i < columns; ++i) {
        const double x = -1. + i * .025;
        if (std::abs(x) < .15)
            continue;
        double best = 15.;
        for (int j = 0; j <= 36; ++j) {
            const double y = -.63 + j * .0125;
            const double middle = lightAt(x, y);
            const double above = lightAt(x, y - .10), below = lightAt(x, y + .10);
            if (std::min({middle, above, below}) < 0.)
                continue;
            const double contrast = std::min(above, below) - middle;
            if (contrast > best) {
                best = contrast;
                upper[i] = y - .10;
                for (int step = 1; step <= 8; ++step) {
                    const double height = step * .0125;
                    if (lightAt(x, y - height) >= std::lerp(middle, above, .85)) {
                        upper[i] = y - height;
                        break;
                    }
                }
            }
        }
    }
    std::array<double, columns> confirmed;
    confirmed.fill(-1.);
    for (int i = 1; i + 1 < columns; ++i) {
        confirmed[i] = std::min({upper[i - 1], upper[i], upper[i + 1]});
    }
    // Carry a confirmed edge into the tapered end of the brow. Keep the
    // higher of the two adjacent samples to protect descending brow hairs.
    const auto measured = confirmed;
    for (int i = 3; i + 3 < columns; ++i) {
        const int inward = i < columns / 2 ? 1 : -1;
        if (measured[i] <= -1.) {
            for (int d = 1; d <= 2; ++d) {
                const double top = std::min(measured[i + inward * d], measured[i + inward * (d + 1)]);
                if (top > -1.) {
                    confirmed[i] = top - .0125 * d;
                    break;
                }
            }
        }
    }
    return [confirmed](QPointF p) {
        const double column = (p.x() + 1.) / .025;
        const int i = qFloor(column);
        if (i < 0 || i + 1 >= int(confirmed.size()))
            return 0.;
        const auto clearance = [&](int j) {
            return confirmed[j] <= -1. ? 0. : ramp(.015, .055, confirmed[j] - p.y());
        };
        return std::lerp(clearance(i), clearance(i + 1), column - i);
    };
}

struct Tone {
    double r, g, b;
    double light() const
    {
        return .2126 * r + .7152 * g + .0722 * b;
    }
    double red() const
    {
        return (r - g) / (light() + 32.);
    }
    double blue() const
    {
        return (b - g) / (light() + 32.);
    }
};

// Measure a highlight against skin on opposite sides. Pairing samples
// cancels a lighting slope; the median limits the influence of a nearby
// shadow, eyebrow or hairline on any one direction.
template <class Sample>
double reflectedLight(Tone center, double warmth, const std::array<QPoint, 4> &offsets,
                      QPoint p, const QRect &bounds, Sample sample)
{
    std::array<double, 4> excess{};
    for (size_t i = 0; i < offsets.size(); ++i) {
        const QPoint a = p + offsets[i], b = p - offsets[i];
        if (!bounds.contains(a) || !bounds.contains(b))
            continue;
        const Tone first = sample(a), second = sample(b);
        const double diffuse = .5 * (first.light() + second.light());
        if (diffuse < 6.)
            continue;
        const double localWarmth = .5 * (first.r - first.b + second.r - second.b) / diffuse;
        const double reference = std::min(warmth, localWarmth);
        if (reference > .12)
            excess[i] = std::min(center.light() - diffuse,
                                 center.light() - (center.r - center.b) / reference);
    }
    std::sort(excess.begin(), excess.end());
    return .5 * (excess[1] + excess[2]);
}

// The eye protection fades over the surrounding skin. Its gradient is
// continuous so the shape of the eye mask cannot stamp a line on the face.
double shineEyeClearance(QPointF p, int sign, double size)
{
    const double dx = (sign * p.x() - .5) / (.31 * size);
    const double dy = (p.y() + .065 * size) / (.23 * size);
    const double t = ramp(1., 1.9, std::hypot(dx, dy));
    return t * t * (3. - 2. * t);
}

double median(QList<double> values)
{
    auto mid = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), mid, values.end());
    return *mid;
}

// Detect connected tonal or chromatic edges on the photo itself, before the
// face/selection masks can cut a long contour into small, spot-shaped pieces.
template <class Pixel, class KeepGoing>
QImage structureDistance(const QImage &smooth, int scale, KeepGoing keepGoing)
{
    using P = ImageUtils::PixelAccess<Pixel>;
    const int w = smooth.width(), h = smooth.height(), step = std::max(1, qRound(.21 * scale));
    QImage edges(smooth.size(), QImage::Format_Grayscale8);
    QImage distance(smooth.size(), QImage::Format_Grayscale16);
    if (edges.isNull() || distance.isNull())
        throw std::bad_alloc();
    distance.fill(Qt::white);
    const auto contrast = [](Pixel a, Pixel b) {
        const double dr = P::red(a) - P::red(b), dg = P::green(a) - P::green(b),
                     db = P::blue(a) - P::blue(b);
        return std::max({std::abs(.2126 * dr + .7152 * dg + .0722 * db),
                         .65 * std::abs(dr - dg), .65 * std::abs(db - dg)});
    };
    for (int y = 0; y < h; ++y) {
        if (y % 64 == 0 && !keepGoing())
            return {};
        const auto row = reinterpret_cast<const Pixel *>(smooth.constScanLine(y));
        const auto above = reinterpret_cast<const Pixel *>(smooth.constScanLine(std::max(0, y - step)));
        const auto below = reinterpret_cast<const Pixel *>(smooth.constScanLine(std::min(h - 1, y + step)));
        const auto farAbove = reinterpret_cast<const Pixel *>(smooth.constScanLine(std::max(0, y - 3 * step)));
        const auto farBelow = reinterpret_cast<const Pixel *>(smooth.constScanLine(std::min(h - 1, y + 3 * step)));
        auto *edge = edges.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const double gx = contrast(row[std::max(0, x - step)], row[std::min(w - 1, x + step)]);
            const double gy = contrast(above[x], below[x]);
            // Across an actual boundary the color change is concentrated.
            // Across a lighting ramp it grows with the sampling distance.
            const double wideX = contrast(row[std::max(0, x - 3 * step)], row[std::min(w - 1, x + 3 * step)]);
            const double sharpX = std::max(0., (gx - .25 * wideX) / .75);
            const double sharpY = std::max(0., (gy - .25 * contrast(farAbove[x], farBelow[x])) / .75);
            const double energy = sharpX * sharpX + sharpY * sharpY;
            edge[x] = energy >= 20 * 20 ? 2 : (energy >= 11 * 11 ? 1 : 0);
        }
    }

    QList<QPoint> component;
    for (int y = 0; y < h; ++y) {
        if (y % 64 == 0 && !keepGoing())
            return {};
        for (int x = 0; x < w; ++x) {
            if (edges.constScanLine(y)[x] != 2)
                continue;
            component.clear();
            component.append({x, y});
            edges.scanLine(y)[x] = 0;
            QRect bounds(x, y, 1, 1);
            double sx = 0., sy = 0., xx = 0., xy = 0., yy = 0.;
            for (qsizetype i = 0; i < component.size(); ++i) {
                if (i > 0 && i % 65536 == 0 && !keepGoing())
                    return {};
                const QPoint p = component[i];
                bounds |= QRect(p, QSize(1, 1));
                const double dx = p.x() - x, dy = p.y() - y;
                sx += dx;
                sy += dy;
                xx += dx * dx;
                xy += dx * dy;
                yy += dy * dy;
                for (int j = std::max(0, p.y() - 1); j <= std::min(h - 1, p.y() + 1); ++j) {
                    auto *line = edges.scanLine(j);
                    for (int k = std::max(0, p.x() - 1); k <= std::min(w - 1, p.x() + 1); ++k)
                        if (line[k]) {
                            line[k] = 0;
                            component.append({k, j});
                        }
                }
            }
            // Long contours and narrow ridges are structural at any angle.
            // A compact mark at the repair scale remains eligible.
            const double n = component.size();
            xx -= sx * sx / n;
            xy -= sx * sy / n;
            yy -= sy * sy / n;
            const double extent = std::max(bounds.width(), bounds.height());
            const bool elongated = std::hypot(xx - yy, 2. * xy) > .72 * (xx + yy);
            if (extent < 2.35 * scale && !(elongated && extent >= 1.15 * scale))
                continue;
            for (const QPoint p : component)
                reinterpret_cast<quint16 *>(distance.scanLine(p.y()))[p.x()] = 0;
        }
    }
    // Chamfer distance (3 axial, 4 diagonal) gives both the repair and the
    // texture sampler a clearance proportional to their footprint.
    for (int direction : {1, -1}) {
        for (int y = direction > 0 ? 0 : h - 1; y >= 0 && y < h; y += direction) {
            if (y % 64 == 0 && !keepGoing())
                return {};
            auto *row = reinterpret_cast<quint16 *>(distance.scanLine(y));
            const auto *prev = y - direction >= 0 && y - direction < h
                ? reinterpret_cast<const quint16 *>(distance.constScanLine(y - direction)) : nullptr;
            for (int x = direction > 0 ? 0 : w - 1; x >= 0 && x < w; x += direction) {
                int d = row[x];
                const int back = x - direction;
                if (back >= 0 && back < w)
                    d = std::min(d, row[back] + 3);
                if (prev) {
                    d = std::min(d, prev[x] + 3);
                    if (x > 0) d = std::min(d, prev[x - 1] + 4);
                    if (x + 1 < w) d = std::min(d, prev[x + 1] + 4);
                }
                row[x] = quint16(d);
            }
        }
    }
    return distance;
}

struct Spot {
    QPoint center;
    double radius;
};

// Grow each strong detection into its weaker fringe before choosing a single texture donor.
QList<Spot> findSpots(QImage scores, int scale)
{
    QList<Spot>   spots;
    QList<QPoint> queue;
    for (int y = 0; y < scores.height(); ++y) {
        for (int x = 0; x < scores.width(); ++x) {
            if (scores.constScanLine(y)[x] < 72)
                continue;
            QRect bounds(x, y, 1, 1);
            queue.clear();
            queue.append({x, y});
            scores.scanLine(y)[x] = 0;
            for (qsizetype i = 0; i < queue.size(); ++i) {
                const auto p = queue[i];
                bounds |= QRect(p, QSize(1, 1));
                for (int ny = std::max(0, p.y() - 1);
                     ny <= std::min(scores.height() - 1, p.y() + 1); ++ny) {
                    auto *line = scores.scanLine(ny);
                    for (int nx = std::max(0, p.x() - 1);
                         nx <= std::min(scores.width() - 1, p.x() + 1); ++nx) {
                        if (line[nx] >= 15) {
                            line[nx] = 0;
                            queue.append({nx, ny});
                        }
                    }
                }
            }
            const int diameter = std::max(bounds.width(), bounds.height());
            if (diameter > 3 * scale || diameter > 3 * std::min(bounds.width(), bounds.height()) ||
                queue.size() < .18 * bounds.width() * bounds.height() ||
                queue.size() < .023 * scale * scale)
                continue;
            spots.append({bounds.center(), std::max(2., .58 * diameter + std::min(.22 * scale, .20 * diameter + 1.))});
        }
    }
    // Reconstruct the largest connected defects first. Their fringe can contain
    // smaller isolated detections that should only fill the remaining coverage.
    std::stable_sort(spots.begin(), spots.end(),
                     [](const Spot &a, const Spot &b) { return a.radius > b.radius; });
    return spots;
}

// Raised marks can have almost the same mean color as skin: a small highlight
// and its adjacent shadow cancel. Measure that pair in a band above the local
// shading and below pore detail, in units of the surrounding skin's contrast.
template <class Pixel, class KeepGoing>
bool markRelief(const QImage &fine, const QImage &low, const QImage &skin, int fineRadius,
                QImage &scores, KeepGoing keepGoing)
{
    using P = ImageUtils::PixelAccess<Pixel>;
    const auto light = [](Pixel p) {
        return .2126 * P::red(p) + .7152 * P::green(p) + .0722 * P::blue(p);
    };
    constexpr int minSkin = 100;
    const int pitch = std::max(1, fineRadius / 2);
    const int w = (fine.width() - 1) / pitch + 1, h = (fine.height() - 1) / pitch + 1;
    const int unit = std::max(1, qRound(double(fineRadius) / pitch));
    const int reach = 5 * unit, window = 8 * unit;
    if (w <= 2 * window || h <= 2 * window)
        return true;
    QVector<float> band(qsizetype(w) * h);
    const auto at = [&](int x, int y) -> float & { return band[qsizetype(y) * w + x]; };
    for (int y = 0; y < h; ++y) {
        if (y % 32 == 0 && !keepGoing())
            return false;
        const auto *a = reinterpret_cast<const Pixel *>(fine.constScanLine(y * pitch));
        const auto *b = reinterpret_cast<const Pixel *>(low.constScanLine(y * pitch));
        for (int x = 0; x < w; ++x)
            at(x, y) = light(a[x * pitch]) - light(b[x * pitch]);
    }
    for (int y = window; y < h - window; ++y) {
        if (y % 32 == 0 && !keepGoing())
            return false;
        for (int x = window; x < w - window; ++x) {
            const double peak = at(x, y), magnitude = std::abs(peak);
            if (magnitude < 3. || skin.constScanLine(y * pitch)[x * pitch] < minSkin)
                continue;
            const int sign = peak > 0. ? 1 : -1;
            // A narrow crease stays strong along its length. Require a local
            // extremum with curvature across as well as along the feature.
            bool compact = true;
            for (QPoint d : {QPoint(1, 0), QPoint(0, 1), QPoint(1, 1), QPoint(-1, 1)}) {
                if (std::max(sign * at(x + d.x(), y + d.y()),
                             sign * at(x - d.x(), y - d.y())) > magnitude) {
                    compact = false;
                    break;
                }
                d *= 3 * unit;
                const double sides = sign * .5 * (at(x + d.x(), y + d.y()) +
                                                  at(x - d.x(), y - d.y()));
                if (magnitude - sides < .23 * magnitude) {
                    compact = false;
                    break;
                }
            }
            if (!compact)
                continue;
            double energy = 0.;
            for (int j = -window; j <= window; j += 2 * unit)
                for (int i = -window; i <= window; i += 2 * unit) {
                    const double v = at(x + i, y + j);
                    energy += v * v;
                }
            const double noise = std::sqrt(energy / 81.) + .65;
            if (magnitude < 2.4 * noise)
                continue;
            QPoint partner;
            double opposite = 0.;
            // An isolated dark spot on matte skin need not have a bright
            // partner. Require a stronger peak above its local texture floor.
            const bool isolatedDark = peak < -6. && magnitude > 3.6 * noise;
            for (int j = -reach; j <= reach; ++j)
                for (int i = -reach; i <= reach; ++i) {
                    const int d2 = i * i + j * j;
                    if (d2 < 2 * unit * unit || d2 > reach * reach)
                        continue;
                    const double v = -sign * at(x + i, y + j);
                    if (v > opposite && skin.constScanLine((y + j) * pitch)[(x + i) * pitch] >= minSkin) {
                        opposite = v;
                        partner = {i, j};
                    }
                }
            const bool paired = opposite >= 1.4 * noise && magnitude + opposite >= 4.2 * noise;
            if (!paired && !isolatedDark)
                continue;
            if (!paired)
                partner = {};

            // Mark both lobes as one footprint, including the neutral midpoint.
            // Existing contour clearance, donor checks and mask feathering apply.
            const QPoint center = QPoint(x, y) * pitch + (partner * pitch) / 2;
            const int r = !paired ? 2 * fineRadius
                : qCeil(.5 * pitch * std::hypot(partner.x(), partner.y()) + fineRadius);
            for (int j = -r; j <= r; ++j) {
                auto *row = scores.scanLine(center.y() + j);
                const auto *eligible = skin.constScanLine(center.y() + j);
                const int dx = int(std::sqrt(double(r * r - j * j)));
                for (int i = center.x() - dx; i <= center.x() + dx; ++i)
                    if (eligible[i] >= minSkin)
                        row[i] = std::max(row[i], uchar(96));
            }
        }
    }
    return true;
}

Tone add(Tone a, Tone b, double weight)
{
    return {a.r + weight * b.r, a.g + weight * b.g, a.b + weight * b.b};
}

// A response can be locally strong and still be ordinary skin texture.
// Compare the whole proposed correction with patches at the same scale
// around it before allowing it into the editable mask.
template <class Pixel>
bool standsOut(const Spot &spot, int fineRadius, const QImage &fine, const QImage &low, const QImage &skin)
{
    using P = ImageUtils::PixelAccess<Pixel>;
    if (fineRadius == 1 || spot.radius < 4.)
        return true; // The core can be a single pixel on a small face.
    const auto read = [](const QImage &im, QPoint p) {
        const auto v = reinterpret_cast<const Pixel *>(im.constScanLine(p.y()))[p.x()];
        return Tone{P::red(v), P::green(v), P::blue(v)};
    };
    const int surround = 6 * fineRadius;
    const auto field = [&](QPoint p) {
        Tone residual = add(add({}, read(fine, p), .5), read(low, p), .5);
        for (QPoint d : {QPoint(surround, 0), QPoint(0, surround), QPoint(-surround, 0), QPoint(0, -surround)})
            residual = add(residual, read(low, p + d), -.25);
        return residual;
    };
    const QRect valid = skin.rect().adjusted(surround, surround, -surround, -surround);
    const int stride = std::max(1, qRound(spot.radius / 8.));
    QList<double> coreColor, coreLight, skinColor, skinLight;
    QList<double> coreBrightness, skinBrightness, coreWarmth, skinWarmth;
    for (int j = -24; j <= 24; ++j) {
        for (int i = -24; i <= 24; ++i) {
            const int d2 = i * i + j * j;
            const bool core = d2 <= 25;
            if (!core && (d2 < 144 || d2 > 576 || i % 2 || j % 2))
                continue;
            const QPoint p = spot.center + QPoint(i * stride, j * stride);
            if (!valid.contains(p) || skin.constScanLine(p.y())[p.x()] < 64)
                continue;
            const Tone observed = read(fine, p);
            const double light = observed.light();
            (core ? coreBrightness : skinBrightness).append(light);
            (core ? coreWarmth : skinWarmth).append((observed.r - observed.b) / std::max(1., light));
            const Tone t = field(p);
            const double pink = t.r - t.g + .5 * (t.b - t.g);
            if (core) {
                coreColor.append(pink);
                coreLight.append(t.light());
            } else {
                skinColor.append(std::abs(pink));
                skinLight.append(std::abs(t.light()));
            }
        }
    }
    if (coreLight.size() < 6 || skinLight.size() < 12)
        return false;
    const auto percentile = [](QList<double> &values, double fraction) {
        auto it = values.begin() + qRound((values.size() - 1) * fraction);
        std::nth_element(values.begin(), it, values.end());
        return *it;
    };
    // Specular pores on a reflection can form a relief-like pair. A patch
    // which is both brighter and diluted toward neutral belongs to the shine layer.
    const double diffuse = percentile(skinBrightness, .5);
    const double warmth = percentile(skinWarmth, .5);
    if (percentile(coreBrightness, .5) - diffuse > std::max(4., .055 * diffuse) &&
        warmth - percentile(coreWarmth, .5) > std::max(.035, .09 * warmth))
        return false;

    const double colorFloor = percentile(skinColor, .90);
    const double lightFloor = percentile(skinLight, .90);
    // A faint red mark can be only modestly darker and pinker than the
    // surrounding skin. Count samples where both cues coincide before
    // computing percentiles, which reorder the samples independently.
    int tintedShadow = 0;
    for (qsizetype i = 0; i < coreColor.size(); ++i) {
        if (coreColor[i] > std::max(3., 2. * colorFloor + 1.) &&
            -coreLight[i] > std::max(3., 2. * lightFloor + 1.))
            ++tintedShadow;
    }
    const double pink = percentile(coreColor, .94);
    const double dark = -percentile(coreLight, .06), bright = percentile(coreLight, .94);
    const double localLight = read(low, spot.center).light();
    const bool pairedRelief = std::min(bright, dark) > 1.6 * lightFloor &&
                              bright + dark > 3.5 * lightFloor;
    return pink > std::max({4., .055 * localLight, 2.2 * colorFloor + 1.}) ||
           pairedRelief || tintedShadow >= std::max(3, qCeil(.06 * coreColor.size())) ||
           dark > std::max(7., 2.8 * lightFloor + 1.) ||
           (std::max(bright, dark) > 2.15 * lightFloor && bright + dark > 3.3 * lightFloor + .8);
}

template <class Pixel, class Write>
void repairSpot(const Spot &spot, const QRect &area, const QImage &source, const QImage &low,
                const QImage &fineBase, const QImage &skin, const QImage &scores,
                const QImage &structures, Write write)
{
    using P         = ImageUtils::PixelAccess<Pixel>;
    const auto read = [](const QImage &im, QPoint p) {
        const auto v = reinterpret_cast<const Pixel *>(im.constScanLine(p.y()))[p.x()];
        return Tone{P::red(v), P::green(v), P::blue(v)};
    };
    const auto center = spot.center;
    // The face envelope also fades across real skin near the chin. Compare the
    // surrounding skin to the confidence at the defect, with a floor at the silhouette.
    const int centerSkin = skin.constScanLine(center.y())[center.x()];
    const int minSkin = std::clamp(qRound(.60 * centerSkin), 68, 150);
    const int fullCoverage = std::clamp(centerSkin, 100, 165);
    const auto clean = [&](QPoint p) {
        return skin.rect().contains(p) && skin.constScanLine(p.y())[p.x()] >= minSkin &&
               scores.constScanLine(p.y())[p.x()] < 15;
    };
    const auto clearanceAt = [&](QPoint p) {
        return reinterpret_cast<const quint16 *>(structures.constScanLine(p.y()))[p.x()] / 3.;
    };
    // A nearby edge can shorten the feather, but must never cut through the
    // reconstructed core. Use the same uninterrupted support at the donor.
    double reach = std::min(spot.radius * 1.7, .92 * clearanceAt(center) - 2.);
    if (reach < spot.radius * 1.1)
        return;
    struct Sample {
        QPoint pos;
        Tone   color;
    };
    QList<Sample> boundary;

    static const std::array<QPointF, 16> directions = [] {
        std::array<QPointF, 16> dirs;
        for (int i = 0; i < 16; ++i) {
            const double a = i * std::acos(-1.) / 8.;
            dirs[i]        = {std::cos(a), std::sin(a)};
        }
        return dirs;
    }();
    // A single fixed ring can land on adjacent blemishes or inside a
    // protected contour. Look a little farther along each clean ray.
    const auto sampleBoundary = [&] {
        boundary.clear();
        for (const auto &dir : directions) {
            for (const double factor : {1., 1.2, 1.45}) {
                const QPoint p = center + (dir * (reach * factor + 2)).toPoint();
                if (!skin.rect().contains(p) || skin.constScanLine(p.y())[p.x()] < minSkin)
                    break;
                if (clean(p)) {
                    boundary.append({p, read(low, p)});
                    break;
                }
            }
        }
    };
    sampleBoundary();
    // At the edge of the skin mask the outer ring can cross protected
    // features. Try a tighter feather, still entirely outside the core.
    if (boundary.size() < 10 && reach > 1.2 * spot.radius) {
        reach = 1.2 * spot.radius;
        sampleBoundary();
    }
    if (boundary.size() < 10)
        return;

    // Remove the local lighting slope before interpolating. Interpolation of
    // absolute colors flattens a sloping cheek and can leave a rim at the join.
    Tone mean{};
    QPointF centroid;
    for (const auto &b : boundary) {
        centroid += QPointF(b.pos) / boundary.size();
        mean = add(mean, b.color, 1. / boundary.size());
    }
    double xx = 0., xy = 0., yy = 0.;
    Tone xc{}, yc{};
    for (const auto &b : boundary) {
        const QPointF d = QPointF(b.pos) - centroid;
        const Tone residual = add(b.color, mean, -1.);
        xx += d.x() * d.x();
        xy += d.x() * d.y();
        yy += d.y() * d.y();
        xc = add(xc, residual, d.x());
        yc = add(yc, residual, d.y());
    }
    const double determinant = xx * yy - xy * xy;
    if (determinant <= 1e-6)
        return;
    const Tone slopeX = add(add({}, xc, yy / determinant), yc, -xy / determinant);
    const Tone slopeY = add(add({}, yc, xx / determinant), xc, -xy / determinant);
    const auto trend = [&](QPoint p) {
        const QPointF d = QPointF(p) - centroid;
        return add(add(mean, slopeX, d.x()), slopeY, d.y());
    };

    // Pores span more than the finest frequency band on a close-up portrait.
    // Estimate the surrounding relief so a repaired spot does not become a smooth disk.
    const auto relief = [&](QPoint p) { return read(fineBase, p).light() - read(low, p).light(); };
    QList<double> edgeRelief;
    for (const auto &b : boundary)
        edgeRelief.append(std::abs(relief(b.pos)));
    const double normalRelief = median(edgeRelief);
    const double reliefLimit = 3. * normalRelief;
    QPoint offset;
    double best = std::numeric_limits<double>::infinity();
    for (const double separation : {1.55, 2.1}) {
        for (const auto &dir : directions) {
            const QPoint delta = (dir * (reach * separation + 2)).toPoint();
            const QPoint donor = center + delta;
            if (!clean(donor) || .92 * clearanceAt(donor) < reach + 2.)
                continue;
            double cost = 0.;
            QList<double> donorRelief;
            for (const auto &b : boundary) {
                const QPointF radial(b.pos - center);
                const QPoint p = donor + (radial * .8).toPoint();
                if (!clean(p)) {
                    cost = std::numeric_limits<double>::infinity();
                    break;
                }
                const auto t = read(low, p);
                cost += std::abs(t.light() - b.color.light()) + 40. * std::abs(t.red() - b.color.red());
                // Match pore contrast where texture will actually be sampled.
                const QPoint inner = donor + (radial * .35).toPoint();
                if (clean(inner))
                    donorRelief.append(std::abs(relief(inner)));
            }
            if (!std::isfinite(cost) || donorRelief.size() < 10)
                continue;
            cost += boundary.size() * 3. * std::abs(median(donorRelief) - normalRelief);
            if (cost < best) {
                best   = cost;
                offset = delta;
            }
        }
    }
    // Measure pore-scale contrast in the core and its donor. A discoloration
    // with normal texture needs only a change of tone, even if it is very red.
    const auto detail = [&](QPoint p) {
        return read(source, p + area.topLeft()).light() - read(fineBase, p).light();
    };
    QList<double> coreGrain, donorGrain;
    const int core = std::max(1, qRound(spot.radius * .45));
    if (!offset.isNull()) {
        for (int dy = -core; dy <= core; ++dy) {
            for (int dx = -core; dx <= core; ++dx) {
                const QPoint p = center + QPoint(dx, dy);
                if (dx * dx + dy * dy <= core * core && skin.rect().contains(p) && clean(p + offset)) {
                    coreGrain.append(detail(p));
                    donorGrain.append(detail(p + offset));
                }
            }
        }
    }
    const auto spread = [](QList<double> values) {
        const double mid = median(values);
        for (double &value : values)
            value = std::abs(value - mid);
        return median(values);
    };
    double replaceTexture = 0.;
    if (coreGrain.size() >= 3) {
        const double grain = spread(coreGrain), normal = spread(donorGrain);
        replaceTexture = ramp(.28, .72, std::abs(grain - normal) / (normal + 1.5));
        // A tiny high-contrast defect can occupy just one pixel of the core.
        replaceTexture = std::max(replaceTexture,
                                  ramp(5., 16., std::abs(detail(center)) - 3. * normal));
    }
    // Keep the boundary colors intact until the donor search has finished.
    for (auto &b : boundary)
        b.color = add(b.color, trend(b.pos), -1.);
    const int   extent = qCeil(reach);
    const QRect patch  = QRect(center - QPoint(extent, extent), center + QPoint(extent, extent))
                            .intersected(skin.rect());
    for (int y = patch.top(); y <= patch.bottom(); ++y) {
        for (int x = patch.left(); x <= patch.right(); ++x) {
            const QPoint p(x, y), donor = p + offset;
            const double distance = std::hypot(x - center.x(), y - center.y()) / spot.radius;
            const double t = ramp(.78, reach / spot.radius, distance);
            const double fade = 1. - t * t * (3. - 2. * t);
            const double alpha = fade * ramp(0., fullCoverage, skin.constScanLine(y)[x]);
            if (alpha <= 0.)
                continue;
            // Interpolate only the low frequencies from intact skin around the spot.
            Tone   base{};
            double total = 0.;
            for (const auto &b : boundary) {
                const auto   d      = b.pos - p;
                const double d2     = double(d.x()) * d.x() + double(d.y()) * d.y() + 1.;
                const double weight = 1. / (d2 * d2);
                base                = add(base, b.color, weight);
                total += weight;
            }
            base = add(trend(p), base, 1. / total);
            // A fixed offset keeps the donor pores spatially coherent. Restore the
            // original high frequencies gradually before the low-frequency join ends.
            double texture = 0.;
            if (replaceTexture > 0. && skin.rect().contains(donor)) {
                const double donorSkin = ramp(minSkin - 24., minSkin + 8.,
                                              skin.constScanLine(donor.y())[donor.x()]);
                const double donorClean = 1. - ramp(3., 15., scores.constScanLine(donor.y())[donor.x()]);
                texture = replaceTexture * donorSkin * donorClean * (1. - ramp(.75, 1.35, distance));
            }
            for (const auto &[pos, weight] :
                 {std::pair{p, 1. - texture}, std::pair{donor, texture}}) {
                if (weight <= 0.)
                    continue;
                const double pore = std::clamp(relief(pos), -reliefLimit, reliefLimit);
                base = add(base, {pore, pore, pore}, weight);
                base = add(base, read(source, pos + area.topLeft()), weight);
                base = add(base, read(fineBase, pos), -weight);
            }
            write(Blemishes, x + area.x(), y + area.y(), base, alpha);
        }
    }
}

// Opposite samples predict the tone at the midpoint even under a lighting
// gradient. A second radius can reach clear skin outside a cluster of marks.
template <class Sample>
Tone missingSkinTone(QPoint p, const QImage &skin, int radius, Tone center, Sample sample, bool broadPigment = false)
{
    std::array<Tone, 8> predictions;
    int count = 0;
    for (const int reach : {radius, 2 * radius}) {
        const int diag = qRound(.7071 * reach);
        for (const QPoint d : {QPoint(reach, 0), QPoint(0, reach), QPoint(diag, diag), QPoint(diag, -diag)}) {
            const QPoint a = p - d, b = p + d;
            if (!skin.rect().contains(a) || !skin.rect().contains(b) ||
                skin.constScanLine(a.y())[a.x()] < 50 || skin.constScanLine(b.y())[b.x()] < 50)
                continue;
            const Tone first = sample(a), second = sample(b);
            if (std::abs(first.light() - second.light()) > 38.)
                continue;
            predictions[count++] = add(add({}, first, .5), second, .5);
        }
    }
    if (count < (broadPigment ? 4 : 2))
        return {};
    std::sort(predictions.begin(), predictions.begin() + count,
              [](Tone a, Tone b) { return a.light() < b.light(); });
    // For a broad mark, require agreement across several directions. A dark
    // gradient with the same skin color belongs to the lighting.
    const Tone target = predictions[broadPigment ? (count - 1) / 3 : (count - 1) * 2 / 3];
    const Tone delta = add(target, center, -1.);
    const double l = delta.light();
    const double colorWeight = broadPigment ? ramp(.012, .075, target.blue() - center.blue()) : 1.;
    const double confidence = ramp(1.3, 6., l) * colorWeight;
    const auto lift = [&](double v) { return confidence * std::clamp(.84 * v + .16 * l - .6, 0., 38.); };
    return {lift(delta.r), lift(delta.g), lift(delta.b)};
}

template <class Pixel>
Layers render(const QImage &source, const QList<Face> &faces, const QImage &coverage,
              const std::function<bool(int, int)> &progress)
{
    using P            = ImageUtils::PixelAccess<Pixel>;
    const QImage input = source.convertToFormat(P::format);
    if (input.isNull())
        throw std::bad_alloc();
    Layers     layers;
    const auto at = [&](int x, int y) {
        return reinterpret_cast<const Pixel *>(input.constScanLine(y))[x];
    };
    const auto tone  = [](Pixel p) { return Tone{P::red(p), P::green(p), P::blue(p)}; };
    auto       write = [&](Correction id, int x, int y, Tone rgb, double opacity) {
        const double selection = coverage.isNull() ? 1. : coverage.constScanLine(y)[x] / 255.;
        if (opacity * selection < 1. / 255.)
            return;
        auto &layer = layers[id];
        if (layer.pixels.isNull()) {
            layer.pixels = QImage(input.size(), P::format);
            layer.mask = QImage(input.size(), QImage::Format_Grayscale8);
            if (layer.pixels.isNull() || layer.mask.isNull())
                throw std::bad_alloc();
            layer.pixels.fill(Qt::transparent);
            layer.pixels.setColorSpace(source.colorSpace());
            layer.mask.fill(0);
        }
        auto &pixel = reinterpret_cast<Pixel *>(layer.pixels.scanLine(y))[x];
        auto &mask = layer.mask.scanLine(y)[x];
        if (id == Blemishes && mask > 0) {
            const double prior = std::min(1., mask / (255. * selection));
            const double extra = (1. - prior) * opacity;
            if (extra * selection < 1. / 255.)
                return;
            opacity = prior + extra;
            rgb     = add(add({}, tone(pixel), prior / opacity), rgb, extra / opacity);
        }
        pixel = P::rgba(rgb.r, rgb.g, rgb.b, 255.);
        mask = qRound(255. * opacity * selection);
    };
    int faceIndex = 0;
    for (const auto &face : faces) {
        const QPointF eyes = (face.points[0] + face.points[1]) / 2.;
        const double  span = QLineF(face.points[0], face.points[1]).length();
        if (span < 8.)
            continue;
        const QPointF u     = (face.points[1] - face.points[0]) / span, v(-u.y(), u.x());
        auto          local = [&](QPointF p) {
            return QPointF(QPointF::dotProduct(p - eyes, u), QPointF::dotProduct(p - eyes, v)) /
                   span;
        };
        // On a three-quarter view the visible cheek extends well beyond the outer eye.
        // Anchor the skin envelope to the detected face, and the exclusions to the landmarks.
        const QPointF faceCenter  = local(face.bounds.center());
        const double  faceRadiusX = .48 * face.bounds.width() / span;
        const double  faceRadiusY = .50 * face.bounds.height() / span;
        const auto    nose        = local(face.points[2]);
        // The projected eye separation shrinks on a turned head. Give the
        // nearer eye more room on the side opposite the projected nose tip.
        const double leftSize = 1. + std::clamp(nose.x(), 0., .50);
        const double rightSize = 1. + std::clamp(-nose.x(), 0., .50);
        const auto orbitClearance = [&](QPointF p) {
            return outsideOrbit(p, -1, leftSize) * outsideOrbit(p, 1, rightSize);
        };
        const auto    mouth       = local((face.points[3] + face.points[4]) / 2.);
        const auto outsideUpperLip = upperLipClearance(local(face.points[3]), local(face.points[4]), nose);
        const double  mouthRadius =
            QLineF(face.points[3], face.points[4]).length() / (2. * span) + .15;
        // Sample both cheeks and forehead. Normalized chroma is measured per person,
        // while separate left/right luminances avoid treating side lighting as a defect.
        QList<double>                reds, blues;
        std::array<QList<double>, 2> cheekLight, skinWarmth;
        QList<double> skinHues, skinChroma;
        for (const QPointF patch : {QPointF(-.62, .65), QPointF(.62, .65), QPointF(0., -.48)}) {
            for (int j = -3; j <= 3; ++j) {
                for (int i = -3; i <= 3; ++i) {
                    const QPoint p =
                        (eyes + span * ((patch.x() + i * .04) * u + (patch.y() + j * .04) * v))
                            .toPoint();
                    if (!input.rect().contains(p) || orbitClearance(local(p)) < 1.)
                        continue;
                    const Pixel sample = at(p.x(), p.y());
                    if (P::alpha(sample) < 255.)
                        continue;
                    const Tone t = tone(sample);
                    // Exclude neutral background, deep shadow and clipped highlights from
                    // the color reference while retaining them for the geometry thresholds.
                    if (t.light() > 18. && t.r < 251. && t.red() > .045 && t.blue() < -.018) {
                        skinHues.append((t.r - t.g) / (t.r - t.b));
                        skinChroma.append(t.red() - t.blue());
                        if (patch.y() > 0.)
                            skinWarmth[patch.x() > 0].append((t.r - t.b) / t.light());
                    }
                    reds.append(t.red());
                    blues.append(t.blue());
                    if (patch.y() > 0)
                        cheekLight[patch.x() > 0].append(t.light());
                }
            }
        }
        if (reds.size() < 12)
            continue;
        const double          baseRed = median(reds), baseBlue = median(blues);
        const bool hasSkinTone = skinHues.size() >= 12;
        // A flush can occupy an entire cheek, including all its immediate neighbours.
        // Use the less red quarter of the sampled skin hues as the healthy reference.
        double skinHue = 0.;
        if (hasSkinTone) {
            auto quartile = skinHues.begin() + skinHues.size() / 4;
            std::nth_element(skinHues.begin(), quartile, skinHues.end());
            skinHue = *quartile;
        }
        const double typicalChroma = hasSkinTone ? median(skinChroma) : 0.;
        std::array<double, 2> cheek{};
        for (int i = 0; i < 2; ++i)
            if (!cheekLight[i].empty())
                cheek[i] = median(cheekLight[i]);

        std::array<double, 2> matteWarmth{};
        for (int side = 0; side < 2; ++side) {
            auto &samples = skinWarmth[side];
            if (samples.size() >= 8) {
                auto it = samples.begin() + (samples.size() * 2 / 3);
                std::nth_element(samples.begin(), it, samples.end());
                matteWarmth[side] = *it;
            }
        }
        const int   radius = std::max(2, qRound(.075 * span));
        const QRect area   = face.bounds.toAlignedRect().intersected(input.rect());
        if (area.isEmpty())
            continue;
        const QImage faceImage = input.copy(area);
        const int fineRadius = std::max(1, qRound(.005 * span));
        const QImage fineBase =
            ImageUtils::boxBlur(faceImage, fineRadius).convertToFormat(P::format);
        if (fineBase.isNull())
            throw std::bad_alloc();
        const QImage low = ImageUtils::boxBlur(faceImage, std::max(1, qRound(.018 * span)))
                               .convertToFormat(P::format);
        if (low.isNull())
            throw std::bad_alloc();
        const QImage structures = structureDistance<Pixel>(low, radius, [&] {
            return progress(faceIndex * 100, int(faces.size()) * 100);
        });
        if (structures.isNull())
            return {};
        const auto smoothTone = [&](int x, int y) {
            return tone(reinterpret_cast<const Pixel *>(fineBase.constScanLine(y - area.y()))[x - area.x()]);
        };
        const auto lowTone = [&](QPoint p) {
            return tone(reinterpret_cast<const Pixel *>(low.constScanLine(p.y() - area.y()))[p.x() - area.x()]);
        };
        const int axial = std::max(1, qRound(.18 * span));
        const int diagonal = std::max(1, qRound(axial / std::sqrt(2.)));
        const std::array<QPoint, 4> shineOffsets = {
            QPoint(axial, 0), QPoint(0, axial), QPoint(diagonal, diagonal), QPoint(diagonal, -diagonal)};
        const auto aboveBrow = browClearance([&](double x, double y) {
            const QPoint q = (eyes + span * (x * u + y * v)).toPoint();
            return area.contains(q) ? smoothTone(q.x(), q.y()).light() : -1.;
        });
        QImage scores(area.size(), QImage::Format_Grayscale8),
            skinMask(area.size(), QImage::Format_Grayscale8);
        if (scores.isNull() || skinMask.isNull())
            throw std::bad_alloc();
        scores.fill(0);
        skinMask.fill(0);
        const int step = fineRadius;
        const QSize gridSize((area.width() - 1) / step + 1, (area.height() - 1) / step + 1);
        QImage shineGrid(gridSize, QImage::Format_RGB32);
        QImage shineLimit(area.size(), QImage::Format_Grayscale8);
        QImage finishLimit(area.size(), QImage::Format_Grayscale8);
        QImage rednessLimit(area.size(), QImage::Format_Grayscale8);
        QImage toneSkin(area.size(), QImage::Format_Grayscale8);
        if (shineGrid.isNull() || shineLimit.isNull() || toneSkin.isNull() || finishLimit.isNull() || rednessLimit.isNull())
            throw std::bad_alloc();
        shineGrid.fill(Qt::black);
        shineLimit.fill(0);
        finishLimit.fill(0);
        rednessLimit.fill(0);
        toneSkin.fill(0);
        for (int y = area.top(); y <= area.bottom(); ++y) {
            if (!progress(faceIndex * 100 + 35 * (y - area.top()) / area.height(),
                          int(faces.size()) * 100))
                return {};
            for (int x = area.left(); x <= area.right(); ++x) {
                if (P::alpha(at(x, y)) < 255.)
                    continue;
                const QPointF p    = local({double(x), double(y)});
                const double sideWeight = 1. - ramp(.40, .78, std::abs(p.y() - faceCenter.y()) / faceRadiusY);
                const double envelope = oval(p, faceCenter, faceRadiusX * (1. + .15 * sideWeight), faceRadiusY);
                const double faceSkin = envelope * (1. - oval(p, mouth, mouthRadius, .235));
                if (faceSkin <= 0.)
                    continue;
                const Tone t = tone(at(x, y));
                const double skinColor = faceSkin * (1. - ramp(.16, .38, std::abs(t.blue() - baseBlue))) *
                                         (1. - ramp(.30, .62, baseRed - t.red())) * ramp(6., 26., t.light());
                if (skinColor <= 0.)
                    continue;

                const double eyesClear = shineEyeClearance(p, -1, leftSize) * shineEyeClearance(p, 1, rightSize);
                const double limit = skinColor * eyesClear;
                const QPoint offset = QPoint(x, y) - area.topLeft();
                shineLimit.scanLine(offset.y())[offset.x()] = qRound(255. * limit);
                if (hasSkinTone && limit > 0. && offset.x() % step == 0 && offset.y() % step == 0) {
                    const double mix = ramp(-.45, .45, p.x());
                    const double warmth = std::lerp(matteWarmth[0], matteWarmth[1], mix);
                    const double matte = std::lerp(cheek[0], cheek[1], mix);
                    if (warmth > .12 && matte > 0.) {
                        const Tone broad = lowTone({x, y});
                        const Tone sheen = add(add({}, broad, .75), smoothTone(x, y), .25);
                        const double excess = std::min(reflectedLight(sheen, warmth, shineOffsets, {x, y}, area, lowTone),
                                                       sheen.light() - matte);
                        const double gloss = ramp(2., 12., excess) * ramp(-4., 12., broad.light() - matte);
                        const int value = qRound(std::clamp((.40 + .28 * ramp(22., 65., excess)) * excess * gloss / 48., 0., 1.) * 255.);
                        shineGrid.setPixel(offset.x() / step, offset.y() / step, qRgb(value, value, value));
                    }
                }
                const int side = p.x() > 0;
                const double under = oval(p, {side ? .5 : -.5, .25}, .42, .20);
                const double lowerLid = ramp(.08, .22, p.y());
                finishLimit.scanLine(offset.y())[offset.x()] =
                    qRound(255. * skinColor * std::max(eyesClear, under * lowerLid) * outsideUpperLip(p));
                const Tone broad = radius < 9 ? t : lowTone({x, y});
                const double shadow = cheek[side] - broad.light();
                if (under > 0. && shadow > 3.) {
                    // Follow the diffuse under-eye tone; fine lines keep their own contrast.
                    // Estimate the cast relative to this subject's skin at the same brightness.
                    const double cast = ramp(.035, .14, broad.red() - baseRed);
                    const double lift = std::min((.31 + .21 * cast) * shadow, (.13 + .12 * cast) * cheek[side]);
                    const double dr = std::clamp((baseRed - broad.red()) * (broad.light() + 32.), -16., 16.) * .55;
                    const double db = std::clamp((baseBlue - broad.blue()) * (broad.light() + 32.), -16., 16.) * .55;
                    const double redLift = dr + lift * baseRed;
                    const double blueLift = db + lift * baseBlue;
                    const double dg = lift - .2126 * redLift - .0722 * blueLift;
                    write(UnderEyes, x, y, {t.r + redLift + dg, t.g + dg, t.b + blueLift + dg},
                          under * skinColor * ramp(.07, .16, p.y()) * ramp(3., 20., shadow));
                }
                const double chroma = skinColor * std::max(orbitClearance(p), aboveBrow(p));
                if (chroma <= 0.)
                    continue;
                const double repairSkin = chroma * (1. - oval(p, nose + QPointF(0, .07), .30, .16));

                // Leave under-eye shadows to the dedicated lift, which keeps
                // native texture. The same mask constrains destinations and donors.
                const auto *dist = reinterpret_cast<const quint16 *>(structures.constScanLine(y - area.y()));
                const double distance = dist[x - area.x()] / 3.;
                const double clearance = ramp(.30 * radius, .90 * radius, distance);
                // A color correction can reach the nose tip while the spot-repair
                // mask still excludes it. Protect dark nostrils and continuous edges.
                rednessLimit.scanLine(offset.y())[offset.x()] = qRound(255. * chroma * (1. - under) *
                    clearance * ramp(.22, .52, broad.light() / std::max(1., cheek[side])));
                // Adjusting tone can approach a contour more closely than transplanting texture.
                toneSkin.scanLine(offset.y())[offset.x()] =
                    qRound(255. * repairSkin * (1. - under) * ramp(.05 * radius, .48 * radius, distance));
                skinMask.scanLine(y - area.y())[x - area.x()] =
                    qRound(255. * repairSkin * (1. - under) * clearance);
            }
        }
        for (int y = area.top(); y <= area.bottom(); ++y) {
            if (!progress(faceIndex * 100 + 35 + 64 * (y - area.top()) / area.height(),
                          int(faces.size()) * 100))
                return {};
            for (int x = area.left(); x <= area.right(); ++x) {
                const double chroma = skinMask.constScanLine(y - area.y())[x - area.x()] / 255.;
                if (chroma <= 0.)
                    continue;
                const Tone t = tone(at(x, y));
                // A spot stands out on most sides. A crease or a long edge generally does not.
                static constexpr int ring[8][2] = {{100, 0},  {71, 71},   {0, 100},  {-71, 71},
                                                   {-100, 0}, {-71, -71}, {0, -100}, {71, -71}};
                std::array<Tone, 8> donors;
                double              support         = 0.;
                double              contrast        = 0.;
                int                 samples         = 0;
                double              darkSupport     = 0.;
                double colorSupport = 0.;
                // At portrait resolution measure the color of a patch of skin.
                // A single dark pore or raw noise sample is not a blemish.
                const Tone center = radius < 9 ? t : smoothTone(x, y);
                double              rednessContrast = 0.;
                for (int k = 0; k < 8; ++k) {
                    const QPoint delta(qRound(radius * ring[k][0] / 100.), qRound(radius * ring[k][1] / 100.));
                    QPoint q = QPoint(x, y) + delta;
                    if (!area.contains(q) || !skinMask.constScanLine(q.y() - area.y())[q.x() - area.x()])
                        q = QPoint(x, y) + delta / 2;
                    if (!area.contains(q) || skinMask.constScanLine(q.y() - area.y())[q.x() - area.x()] == 0)
                        continue;
                    const Pixel sample = at(q.x(), q.y());
                    const Tone donor = radius < 9 ? tone(sample) : smoothTone(q.x(), q.y());
                    donors[samples] = donor;
                    const double dl = donor.light() - center.light(), dr = center.red() - donor.red();
                    // Absolute red-green excess also catches pink marks
                    // whose luminance is almost identical to surrounding skin.
                    colorSupport += ramp(2., 9., (center.r - center.g) - (donor.r - donor.g));
                    darkSupport += ramp(2., 12., dl);
                    support += std::max(ramp(2., 12., dl), ramp(.015, .075, dr));
                    contrast += std::max(dl / 22., dr / .14);
                    rednessContrast += dr;
                    ++samples;
                }
                // Beside a protected contour one or two directions may be
                // unavailable. Six distinct directions still surround the mark.
                if (samples >= 6 && (support > .60 * samples || darkSupport > .6875 * samples ||
                                     colorSupport > .55 * samples)) {
                    std::sort(donors.begin(), donors.begin() + samples,
                              [](Tone a, Tone b) { return a.light() < b.light(); });
                    const double uniform =
                        1. - ramp(18., 42., donors[samples - 2].light() - donors[1].light());
                    const double redSpot = ramp(.012, .045, rednessContrast / samples);
                    const double rednessScore = redSpot * ramp(.60, .875, support / samples) *
                                                ramp(.26, .95, contrast / samples);
                    // A brown mark may have little excess red. Require a darker
                    // low-frequency core surrounded by lighter skin on most sides.
                    const double stainScore = ramp(.6875, .95, darkSupport / samples);
                    scores.scanLine(y - area.y())[x - area.x()] =
                        qRound(255. * chroma * std::max(uniform * std::max(rednessScore, stainScore),
                                                       ramp(.55, .90, colorSupport / samples)));
                }
            }
        }
        if (!markRelief<Pixel>(fineBase, low, skinMask, fineRadius, scores, [&] {
                return progress(faceIndex * 100 + 99, int(faces.size()) * 100);
            }))
            return {};
        const auto spots = findSpots(scores, radius);
        for (const auto &spot : spots) {
            if (!progress(faceIndex * 100 + 99, int(faces.size()) * 100))
                return {};
            if (standsOut<Pixel>(spot, fineRadius, fineBase, low, skinMask))
                repairSpot<Pixel>(spot, area, input, low, fineBase, skinMask, scores, structures, write);
        }
        // Measure diffuse redness on the reconstructed skin. A red spot that has
        // already been healed must not leave its original color mask on the cheek.
        QImage rednessBase = radius < 9 ? faceImage : fineBase;
        const auto &repair = layers[Blemishes];
        if (hasSkinTone && !repair.mask.isNull()) {
            QImage healed = faceImage;
            for (int y = 0; y < area.height(); ++y) {
                const auto *mask = repair.mask.constScanLine(y + area.y()) + area.x();
                const auto *patch = reinterpret_cast<const Pixel *>(repair.pixels.constScanLine(y + area.y())) + area.x();
                auto *row = reinterpret_cast<Pixel *>(healed.scanLine(y));
                for (int x = 0; x < area.width(); ++x) {
                    if (mask[x]) {
                        const double alpha = mask[x] / 255.;
                        const Tone rgb = add(add({}, tone(row[x]), 1. - alpha), tone(patch[x]), alpha);
                        row[x] = P::rgba(rgb.r, rgb.g, rgb.b, P::alpha(row[x]));
                    }
                }
            }
            rednessBase = radius < 9 ? healed : ImageUtils::boxBlur(healed, fineRadius).convertToFormat(P::format);
            if (rednessBase.isNull())
                throw std::bad_alloc();
        }
        // Only tone and coverage are interpolated. Pores stay in the underlying photograph.
        QImage grid(gridSize, QImage::Format_RGB32);
        if (grid.isNull())
            throw std::bad_alloc();
        const auto sample = [&](QPoint p) { return lowTone(area.topLeft() + p); };
        for (int j = 0; j < grid.height(); ++j) {
            if (!progress(faceIndex * 100 + 99, int(faces.size()) * 100))
                return {};
            auto *row = reinterpret_cast<QRgb *>(grid.scanLine(j));
            for (int i = 0; i < grid.width(); ++i) {
                const QPoint q(i * step, j * step);
                Tone lift{};
                if (toneSkin.constScanLine(q.y())[q.x()] > 0) {
                    lift = missingSkinTone(q, toneSkin, std::max(2, qRound(.66 * radius)),
                                           smoothTone(q.x() + area.x(), q.y() + area.y()), sample);
                    const Tone pigment = missingSkinTone(q, toneSkin, 2 * radius, sample(q), sample, true);
                    if (pigment.light() > lift.light())
                        lift = pigment;
                }
                row[i] = qRgb(qRound(lift.r * 6.), qRound(lift.g * 6.), qRound(lift.b * 6.));
            }
        }
        // Scale around sample centers (rather than stretching the last grid
        // cell to the image edge).
        const auto feather = [&](const QImage &values, int radius) {
            const QImage soft = ImageUtils::boxBlur(ImageUtils::boxBlur(values, radius), radius);
            return soft.scaled(gridSize * step, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        };
        const QImage field = feather(grid, 1), shine = feather(shineGrid, 2);
        if (field.isNull() || shine.isNull())
            throw std::bad_alloc();
        for (int y = 0; y < area.height(); ++y) {
            if (!progress(faceIndex * 100 + 99, int(faces.size()) * 100))
                return {};
            const int sy = std::min(y + step / 2, field.height() - 1);
            const auto *row = reinterpret_cast<const QRgb *>(field.constScanLine(sy));
            const auto *shineRow = reinterpret_cast<const QRgb *>(shine.constScanLine(sy));
            const auto *limit = shineLimit.constScanLine(y);
            const auto *finish = finishLimit.constScanLine(y);
            const auto *eligible = toneSkin.constScanLine(y);
            const auto *rednessCoverage = rednessLimit.constScanLine(y);
            const auto *rednessRow = reinterpret_cast<const Pixel *>(rednessBase.constScanLine(y));
            for (int x = 0; x < area.width(); ++x) {
                const int sx = std::min(x + step / 2, field.width() - 1);
                const QPoint q = area.topLeft() + QPoint(x, y);
                if (hasSkinTone && rednessCoverage[x]) {
                    const Tone base = tone(rednessRow[x]);
                    const double light = base.light();
                    const double warmth = base.r - base.b;
                    const double excess = (base.r - base.g - skinHue * warmth) / (light + 32.);
                    // Compare hues at the same warmth so shading and golden skin do not
                    // read as redness. Low-chroma highlights carry little hue information.
                    const double strength = ramp(.008, .045, excess) *
                                            ramp(.035, .11, warmth / (light + 32.));
                    if (strength > 0.) {
                        const double spanRGB = std::min(warmth, (typicalChroma + .03) * (light + 32.));
                        const double rg = skinHue * spanRGB, gb = spanRGB - rg;
                        const double green = light - .2126 * rg + .0722 * gb;
                        write(Redness, q.x(), q.y(), {green + rg, green, green - gb},
                              .9 * strength * rednessCoverage[x] / 255.);
                    }
                }
                if (limit[x] || finish[x]) {
                    const Tone pixel = tone(at(q.x(), q.y()));
                    const Tone broad = lowTone(q);
                    const double light = broad.light();
                    const double detail = pixel.light() - light;
                    const double mix = ramp(-.45, .45, local(q).x());
                    const double skinLight = std::lerp(cheek[0], cheek[1], mix);
                    const double gloss = qRed(shineRow[sx]) / 255.;
                    if (gloss > 0.) {
                        // A washed-out pore can lose red/blue separation even after
                        // its brightness is restored. Sample the diffuse skin on this side.
                        const double matteSpan = std::lerp(matteWarmth[0] * cheek[0],
                                                           matteWarmth[1] * cheek[1], mix);
                        const double lostColor = std::clamp(matteSpan - (pixel.r - pixel.b), 0., 65.);
                        const double confidence = ramp(0., .20, gloss);
                        const double tint = .65 * confidence * lostColor;
                        const double removal = gloss * (48. + std::clamp(detail * 1.6, -35., 35.));
                        // Keep the editable mask smooth while letting the color of each
                        // highlight determine how much to subtract in each channel.
                        const double mask = std::max(gloss, confidence * .5);
                        write(Shine, q.x(), q.y(), {std::max(0., removal - .45 * tint) / mask,
                              (removal + .35 * tint) / mask, (removal + .65 * tint) / mask},
                              mask * limit[x] / 255.);
                    }
                    if (hasSkinTone && finish[x]) {
                        // Roll off in shadows and highlights. Use a relative threshold to
                        // keep dark hair distinct from skin across different complexions.
                        const double midtone = (light / 255.) * (1. - light / 255.);
                        const double warmth = std::max(ramp(.025, .16, (broad.r - broad.b) / (light + 32.)),
                                                       ramp(0., .20, gloss));
                        const double amount = finish[x] / 255. * warmth *
                                              ramp(.32, .68, std::min(light, pixel.light()) / std::max(1., skinLight));
                        // Linear Light adds this difference over the other corrections.
                        // Leave sharp edges and reconstructed blemish texture intact.
                        const double healed = repair.mask.isNull() ? 0. : repair.mask.constScanLine(q.y())[q.x()] / 255.;
                        const double soften = .27 * detail * (1. - ramp(8., 26., std::abs(detail))) * (1. - healed);
                        const auto channel = [&](double gain) { return 127.5 + .5 * (gain * midtone - soften); };
                        write(Complexion, q.x(), q.y(), {channel(82.), channel(56.), channel(40.)}, amount);
                    }
                }
                const auto c = row[sx];
                const double peak = std::max({qRed(c), qGreen(c), qBlue(c)});
                if (peak == 0. || !eligible[x])
                    continue;
                const double jaw = ramp(mouth.y() - .14, mouth.y() + .04, local(q).y());
                const double strength = (peak / (6. * 38.)) * (eligible[x] / 255.);
                const Tone tint{38. * qRed(c) / peak, 38. * qGreen(c) / peak, 38. * qBlue(c) / peak};
                write(CheekMarks, q.x(), q.y(), tint, strength * (1. - jaw));
                write(JawMarks, q.x(), q.y(), tint, strength * jaw);
            }
        }
        ++faceIndex;
    }
    return layers;
}
} // namespace

Layers correct(const QImage &source, const QList<Face> &faces, const QImage &coverage,
               const std::function<bool(int, int)> &progress)
{
    if (source.depth() > 32)
        return render<QRgba64>(source, faces, coverage, progress);
    return render<QRgb>(source, faces, coverage, progress);
}
} // namespace PhotoCrap::Portrait
