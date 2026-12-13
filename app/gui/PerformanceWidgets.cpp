#include "PerformanceWidgets.hpp"
#include "ActionTileRow.hpp"

#include "GuiPresentation.hpp"
#include "GuiTheme.hpp"

#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRadialGradient>
#include <QRandomGenerator>
#include <QRegion>
#include <QResizeEvent>
#include <QShowEvent>
#include <QHideEvent>
#include <QThreadPool>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <set>

namespace {

namespace theme = jam2::gui::theme;

constexpr int kPeerVisibleCount = 10;
constexpr int kPeerChipWidth = 104;
constexpr int kBackgroundLayerWidth = 960;
constexpr int kBackgroundLayerHeight = 540;
constexpr qint64 kBackgroundCompositeIntervalMs = 125;
// Temporary visual comparison: retain the artwork, freeze its decorative motion.
constexpr bool kBackgroundMotionEnabled = false;
constexpr double kBackgroundMorphSeconds = 24.0;
constexpr double kBackgroundMaximumParallaxPixels = 56.0;
constexpr qint64 kNovaLifetimeMs = 5200;

double clampUnit(double value)
{
    return std::clamp(value, 0.0, 1.0);
}

double smoothStep(double lower, double upper, double value)
{
    if (upper <= lower) return value >= upper ? 1.0 : 0.0;
    const double normalized = clampUnit((value - lower) / (upper - lower));
    return normalized * normalized * (3.0 - 2.0 * normalized);
}

quint32 noiseHash(int x, int y, quint32 seed)
{
    quint32 value = static_cast<quint32>(x) * 0x8da6b343U;
    value ^= static_cast<quint32>(y) * 0xd8163841U;
    value ^= seed * 0xcb1ab31fU;
    value ^= value >> 13U;
    value *= 0x85ebca6bU;
    value ^= value >> 16U;
    return value;
}

double latticeNoise(double x, double y, quint32 seed)
{
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const double fx = x - static_cast<double>(x0);
    const double fy = y - static_cast<double>(y0);
    const double sx = fx * fx * (3.0 - 2.0 * fx);
    const double sy = fy * fy * (3.0 - 2.0 * fy);
    const auto sample = [seed](int px, int py) {
        return static_cast<double>(noiseHash(px, py, seed) & 0xffffU) / 65535.0;
    };
    const double top = std::lerp(sample(x0, y0), sample(x0 + 1, y0), sx);
    const double bottom = std::lerp(sample(x0, y0 + 1), sample(x0 + 1, y0 + 1), sx);
    return std::lerp(top, bottom, sy);
}

double fractalNoise(double x, double y, quint32 seed, int octaves)
{
    double value = 0.0;
    double amplitude = 0.58;
    double total = 0.0;
    for (int octave = 0; octave < octaves; ++octave) {
        value += latticeNoise(x, y, seed + static_cast<quint32>(octave) * 0x9e3779b9U) * amplitude;
        total += amplitude;
        x = x * 2.03 + 7.1;
        y = y * 2.01 - 5.7;
        amplitude *= 0.48;
    }
    return total > 0.0 ? value / total : 0.0;
}

QRgb premultipliedPixel(int red, int green, int blue, int alpha)
{
    return qPremultiply(qRgba(
        qBound(0, red, 255),
        qBound(0, green, 255),
        qBound(0, blue, 255),
        qBound(0, alpha, 255)));
}

QRectF scaledAroundCenter(const QRectF& bounds, double scale)
{
    const QSizeF size(bounds.width() * scale, bounds.height() * scale);
    return QRectF(bounds.center() - QPointF(size.width() * 0.5, size.height() * 0.5), size);
}

struct PerformanceBackgroundLayerBuild {
    QImage nebula;
    QImage nebulaMorph;
    QImage filament;
    QImage dust;
    qint64 buildNanoseconds = 0;
};

std::shared_ptr<PerformanceBackgroundLayerBuild> buildPerformanceBackgroundLayers()
{
    QElapsedTimer buildClock;
    buildClock.start();
    const QSize layerSize(kBackgroundLayerWidth, kBackgroundLayerHeight);
    auto result = std::make_shared<PerformanceBackgroundLayerBuild>();
    result->nebula = QImage(layerSize, QImage::Format_ARGB32_Premultiplied);
    result->nebulaMorph = QImage(layerSize, QImage::Format_ARGB32_Premultiplied);
    result->filament = QImage(layerSize, QImage::Format_ARGB32_Premultiplied);
    result->dust = QImage(layerSize, QImage::Format_ARGB32_Premultiplied);
    result->nebula.fill(Qt::transparent);
    result->nebulaMorph.fill(Qt::transparent);
    result->filament.fill(Qt::transparent);
    result->dust.fill(Qt::transparent);

    for (int y = 0; y < layerSize.height(); ++y) {
        QRgb* nebulaLine = reinterpret_cast<QRgb*>(result->nebula.scanLine(y));
        QRgb* morphLine = reinterpret_cast<QRgb*>(result->nebulaMorph.scanLine(y));
        QRgb* dustLine = reinterpret_cast<QRgb*>(result->dust.scanLine(y));
        const double v = (static_cast<double>(y) + 0.5) / layerSize.height();
        for (int x = 0; x < layerSize.width(); ++x) {
            const double u = (static_cast<double>(x) + 0.5) / layerSize.width();
            const auto nebulaPixel = [u, v](double phase, quint32 seed) {
                const double shiftedU = u + phase * 0.018;
                const double shiftedV = v - phase * 0.014;
                const double broad = fractalNoise(
                    shiftedU * 3.15 + phase * 0.2,
                    shiftedV * 2.75 - phase * 0.15,
                    seed,
                    4);
                const double detail = fractalNoise(
                    shiftedU * 8.2 - phase * 0.3,
                    shiftedV * 7.1 + phase * 0.25,
                    seed ^ 0x65adf219U,
                    3);
                const double density = smoothStep(
                    0.20,
                    0.60,
                    broad * 0.72 + detail * 0.28);
                const double leftCurve = 0.43 + 0.20 * u +
                    0.035 * std::sin(u * 8.0 + phase * 0.8);
                const double leftBand = std::exp(-std::pow((v - leftCurve) / 0.27, 2.0)) *
                    (1.0 - smoothStep(0.18, 0.93, u));
                const double cyanCurve = 0.62 + (v - 0.46) * 0.24 +
                    0.025 * std::sin(v * 10.0 - phase);
                const double cyanBand = std::exp(-std::pow((u - cyanCurve) / 0.18, 2.0)) *
                    smoothStep(0.02, 0.26, v) *
                    (1.0 - smoothStep(0.78, 1.0, v));
                const double coralDistance =
                    std::pow((u - 0.68) / 0.25, 2.0) +
                    std::pow((v - 0.78) / 0.24, 2.0);
                const double coralBand = std::exp(-coralDistance * 1.25);
                const double ambientDistance =
                    std::pow((u - 0.47) / 0.48, 2.0) +
                    std::pow((v - 0.50) / 0.40, 2.0);
                const double ambientBand = std::exp(-ambientDistance * 1.15);
                const double magenta = density * leftBand;
                const double cyan = density * cyanBand * 0.82;
                const double coral = density * coralBand * 0.92;
                const double ambient = density * ambientBand * 0.34;
                const double total = magenta + cyan + coral + ambient;
                if (total < 0.002) return static_cast<QRgb>(0);
                const int red = static_cast<int>((126.0 * magenta + 49.0 * cyan +
                    202.0 * coral + 103.0 * ambient) / total);
                const int green = static_cast<int>((66.0 * magenta + 143.0 * cyan +
                    76.0 * coral + 72.0 * ambient) / total);
                const int blue = static_cast<int>((168.0 * magenta + 174.0 * cyan +
                    113.0 * coral + 157.0 * ambient) / total);
                const int alpha = static_cast<int>(
                    255.0 * clampUnit(total * 1.18) * (0.76 + detail * 0.24));
                return premultipliedPixel(red, green, blue, alpha);
            };
            nebulaLine[x] = nebulaPixel(-0.55, 0x4a324e31U);
            morphLine[x] = nebulaPixel(0.55, 0x9756a3c1U);

            const double dustNoise = fractalNoise(
                u * 5.4 + 2.1,
                v * 4.7 - 1.7,
                0x4a324455U,
                3);
            const double dustCurve = 0.22 + 0.34 * v + 0.028 * std::sin(v * 11.0);
            const double leftDust = std::exp(-std::pow((u - dustCurve) / 0.17, 2.0)) *
                smoothStep(0.10, 0.92, v);
            const double lowerDust = std::exp(-(
                std::pow((u - 0.72) / 0.31, 2.0) +
                std::pow((v - 0.89) / 0.19, 2.0)));
            const double dustShape = std::max(leftDust, lowerDust * 0.48);
            const double dustAlpha = dustShape *
                smoothStep(0.38, 0.69, dustNoise + dustShape * 0.13);
            dustLine[x] = premultipliedPixel(
                3,
                4,
                10,
                static_cast<int>(225.0 * clampUnit(dustAlpha * 1.12)));
        }
    }

    const auto addFilaments = [layerSize](QImage& image, double phase, QColor color) {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath path;
        path.moveTo(layerSize.width() * (0.18 + phase * 0.012), layerSize.height() * 0.61);
        path.cubicTo(
            layerSize.width() * 0.32, layerSize.height() * (0.48 - phase * 0.01),
            layerSize.width() * 0.45, layerSize.height() * (0.69 + phase * 0.015),
            layerSize.width() * 0.66, layerSize.height() * 0.50);
        path.cubicTo(
            layerSize.width() * 0.76, layerSize.height() * 0.40,
            layerSize.width() * 0.72, layerSize.height() * 0.28,
            layerSize.width() * 0.86, layerSize.height() * 0.18);
        for (const auto [width, alpha] :
             std::array<QPair<double, int>, 3>{{{17.0, 7}, {7.0, 29}, {1.6, 76}}}) {
            color.setAlpha(alpha);
            painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawPath(path);
        }
    };
    addFilaments(result->filament, -1.0, QColor(105, 198, 202));
    addFilaments(result->filament, 1.0, QColor(223, 102, 151));
    result->buildNanoseconds = buildClock.nsecsElapsed();
    return result;
}

QColor nebulaRed()
{
    return QColor(190, 52, 91);
}

QColor nebulaPurple()
{
    return QColor(119, 83, 190);
}

QColor nebulaCyan()
{
    return QColor(61, 187, 190);
}

QColor gold()
{
    return QColor(226, 172, 83);
}

QString sectionName(const SongSection& section)
{
    const QString name = section.name.trimmed();
    return name.isEmpty() ? QStringLiteral("Section") : name;
}

QString normalizedHits(const QString& text, int division)
{
    QString result;
    result.reserve(division);
    const QString trimmed = text.trimmed();
    for (int index = 0; index < division; ++index) {
        const QChar value = index < trimmed.size() ? trimmed.at(index).toLower() : QChar('.');
        result.append(
            value == QLatin1Char('a') || value == QLatin1Char('g') ||
                value == QLatin1Char('x') || value == QLatin1Char('1')
            ? (value == QLatin1Char('1') ? QChar('x') : value)
            : QChar('.'));
    }
    return result;
}

} // namespace

MetronomeNebulaWidget::MetronomeNebulaWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumSize(300, 88);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAccessibleName(QStringLiteral("Tempo nebula"));
    animationClock_.start();
    animationTimer_.setInterval(33);
    QObject::connect(&animationTimer_, &QTimer::timeout, this, [this] { update(); });
}

void MetronomeNebulaWidget::setBpm(int bpm)
{
    bpm_ = qBound(1, bpm, 400);
    if (isVisible()) update();
}

void MetronomeNebulaWidget::setPulseState(
    int state,
    double phase,
    int beatState,
    double beatPhase,
    double stepsPerSecond,
    bool active)
{
    const int boundedState = qBound(0, state, 2);
    const double boundedPhase = qBound(0.0, phase, 1.0);
    const int boundedBeatState = qBound(0, beatState, 2);
    const double boundedBeatPhase = qBound(0.0, beatPhase, 1.0);
    const double boundedRate = qBound(0.0, stepsPerSecond, 64.0);
    if (pulseState_ == boundedState &&
        beatPulseState_ == boundedBeatState &&
        qAbs(pulsePhase_ - boundedPhase) < 0.002 &&
        qAbs(beatPulsePhase_ - boundedBeatPhase) < 0.002 &&
        qAbs(stepsPerSecond_ - boundedRate) < 0.01 && active_ == active) return;
    pulseState_ = boundedState;
    pulsePhase_ = boundedPhase;
    beatPulseState_ = boundedBeatState;
    beatPulsePhase_ = boundedBeatPhase;
    stepsPerSecond_ = boundedRate;
    active_ = active;
    if (isVisible()) update();
}

void MetronomeNebulaWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    lastPaintMs_ = animationClock_.elapsed();
    animationTimer_.start();
    update();
}

void MetronomeNebulaWidget::hideEvent(QHideEvent* event)
{
    animationTimer_.stop();
    QWidget::hideEvent(event);
}

void MetronomeNebulaWidget::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const qint64 nowMs = animationClock_.elapsed();
    const double seconds = static_cast<double>(nowMs) / 1000.0;
    const double delta = lastPaintMs_ > 0
        ? qBound(0.001, static_cast<double>(nowMs - lastPaintMs_) / 1000.0, 0.1)
        : 1.0 / 30.0;
    lastPaintMs_ = nowMs;
    const double morphSpeed = qBound(0.48, static_cast<double>(bpm_) / 150.0, 1.8);
    const double rapidSteps = qBound(0.0, (stepsPerSecond_ - 4.0) / 8.0, 1.0);
    double targetStrength = active_
        ? pulseState_ == 2 ? 1.0 : pulseState_ == 1 ? 0.66 : 0.20
        : 0.20;
    if (active_ && pulseState_ == 1) targetStrength *= 1.0 - rapidSteps * 0.45;
    if (active_ && pulseState_ == 2) targetStrength *= 1.0 - rapidSteps * 0.10;
    const double stateCoefficient = 1.0 - std::exp(-delta / 0.065);
    stateEnvelope_ += (targetStrength - stateEnvelope_) * stateCoefficient;

    // The pulse is zero at both step boundaries, so changing between muted,
    // click, and accent cannot create a brightness jump. It grows into a clear
    // swell, then releases as its travelling wave moves away from the core.
    const double rhythm = active_
        ? std::sin(pulsePhase_ * 3.14159265358979323846)
        : 0.18;
    const double targetPulse = stateEnvelope_ * qMax(0.0, rhythm);
    const double pulseCoefficient = 1.0 - std::exp(-delta / 0.042);
    pulseEnvelope_ += (targetPulse - pulseEnvelope_) * pulseCoefficient;
    const double pulse = pulseEnvelope_;
    const double stepWaveLife = active_ ? qMax(0.0, rhythm) : 0.0;
    const double beatWaveLife = active_
        ? qMax(0.0, std::sin(beatPulsePhase_ * 3.14159265358979323846)) : 0.0;
    const double stepWaveDistance = pulsePhase_ * width() * 0.54;
    const double beatWaveDistance = beatPulsePhase_ * width() * 0.54;
    const double waveWidth = qMax(26.0, width() * 0.035);
    const QColor pulseColour = pulseState_ == 2
        ? theme::gridBar
        : pulseState_ == 1 ? theme::accent : theme::nebulaPurple;
    const QColor beatPulseColour = beatPulseState_ == 2
        ? theme::gridBar
        : beatPulseState_ == 1 ? theme::accent : theme::nebulaPurple;
    const double beatStrength = beatPulseState_ == 2
        ? 1.0 : beatPulseState_ == 1 ? 0.66 : 0.16;
    const double subdivisionTail = pulseState_ == 2 ? 0.24 : pulseState_ == 1 ? 0.045 : 0.015;
    const double stepWaveScale = targetStrength *
        ((1.0 - rapidSteps) + rapidSteps * subdivisionTail);
    const double beatWaveScale = rapidSteps * beatStrength;
    const QPointF centre(width() * 0.56, height() * 0.52);

    painter.fillRect(rect(), QColor(4, 6, 12));

    painter.save();
    painter.setPen(Qt::NoPen);
    for (int star = 0; star < 34; ++star) {
        const double x = std::fmod(star * 0.61803398875 + 0.07, 1.0) * width();
        const double y = std::fmod(star * 0.41421356237 + 0.13, 1.0) * height();
        const int alpha = 18 + (star % 5) * 6;
        painter.setBrush(QColor(213, 222, 232, alpha));
        painter.drawEllipse(QPointF(x, y), star % 11 == 0 ? 1.0 : 0.55,
                            star % 11 == 0 ? 1.0 : 0.55);
    }
    painter.restore();

    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    for (int layer = 0; layer < 6; ++layer) {
        const double wave = std::sin(
            seconds * morphSpeed * (0.25 + layer * 0.031) + layer * 1.17);
        const double drift = std::cos(
            seconds * morphSpeed * (0.19 + layer * 0.027) + layer * 0.91);
        const double cloudPulse = 1.0 + pulse * (0.018 + layer * 0.002);
        const double cloudWidth = width() * (0.42 + layer * 0.07) * cloudPulse;
        const double cloudHeight = height() * (0.72 + layer * 0.08) * cloudPulse;
        const QPointF cloudCentre(
            centre.x() + wave * width() * 0.13,
            centre.y() + drift * height() * 0.17);
        const QColor colour = layer % 3 == 0
            ? nebulaCyan()
            : layer % 3 == 1 ? nebulaPurple() : theme::nebulaCoral;
        QRadialGradient gradient(QPointF(0.0, 0.0), cloudHeight * 0.52);
        gradient.setColorAt(0.0, theme::withAlpha(colour, 32 + layer * 3));
        gradient.setColorAt(0.44, theme::withAlpha(colour, 12 + layer));
        gradient.setColorAt(1.0, Qt::transparent);
        painter.save();
        painter.translate(cloudCentre);
        painter.scale(cloudWidth / cloudHeight, 1.0);
        painter.setBrush(gradient);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(0.0, 0.0), cloudHeight * 0.52, cloudHeight * 0.52);
        painter.restore();
    }

    painter.setCompositionMode(QPainter::CompositionMode_Screen);
    for (int filament = 0; filament < 4; ++filament) {
        const double direction = filament % 2 == 0 ? 1.0 : -1.0;
        const double shift = std::sin(
            seconds * morphSpeed * (0.34 + filament * 0.055) + filament * 1.31);
        const double counterShift = std::cos(
            seconds * morphSpeed * (0.25 + filament * 0.045) + filament * 0.77);
        const double baseY = centre.y() + (filament - 1.5) * height() * 0.12;
        const auto filamentY = [&](double x) {
            const double normalizedX = x / qMax(1.0, static_cast<double>(width()));
            const double flowingCurve =
                std::sin(normalizedX * 5.4 + shift * 0.75 + filament * 0.82) *
                    height() * (0.095 + filament * 0.008) +
                std::cos(normalizedX * 2.7 + counterShift + filament * 0.44) *
                    height() * 0.055;
            const double distanceFromCore = qAbs(x - centre.x());
            const double stepDistanceFromFront = distanceFromCore - stepWaveDistance;
            const double beatDistanceFromFront = distanceFromCore - beatWaveDistance;
            const double stepWave = std::exp(
                -(stepDistanceFromFront * stepDistanceFromFront) /
                (2.0 * waveWidth * waveWidth));
            const double beatWave = std::exp(
                -(beatDistanceFromFront * beatDistanceFromFront) /
                (2.0 * waveWidth * waveWidth));
            const double resonance = qMin(
                1.15,
                stepWave * stepWaveLife * stepWaveScale +
                    beatWave * beatWaveLife * beatWaveScale);
            const double taperDistance = qMax(1.0, width() * 0.34);
            const double centreTaper = 0.12 + 0.88 * std::exp(
                -(distanceFromCore * distanceFromCore) /
                (taperDistance * taperDistance));
            return baseY + flowingCurve + direction * resonance *
                height() * 0.105 * centreTaper;
        };
        QPainterPath filamentPath;
        constexpr int kFilamentSegments = 48;
        std::array<QPointF, kFilamentSegments + 1> filamentPoints;
        for (int segment = 0; segment <= kFilamentSegments; ++segment) {
            const double x = -20.0 +
                (width() + 40.0) * segment / kFilamentSegments;
            const QPointF point(x, filamentY(x));
            filamentPoints[segment] = point;
            if (segment == 0) filamentPath.moveTo(point);
            else filamentPath.lineTo(point);
        }
        const QColor lineColour = filament % 2 == 0
            ? theme::accent
            : theme::nebulaPurple.lighter(120);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(
            theme::withAlpha(lineColour, 10),
            3.2 + pulse * 0.8 * (1.0 - rapidSteps * 0.85),
            Qt::SolidLine,
            Qt::RoundCap));
        painter.drawPath(filamentPath);
        painter.setPen(QPen(
            theme::withAlpha(lineColour, 52),
            0.75,
            Qt::SolidLine,
            Qt::RoundCap));
        painter.drawPath(filamentPath);

        if (active_ && (stepWaveLife > 0.01 || beatWaveLife > 0.01)) {
            const double stepStateAlpha = pulseState_ == 2 ? 76.0 : pulseState_ == 1 ? 48.0 : 14.0;
            const double beatStateAlpha = beatPulseState_ == 2 ? 76.0 : beatPulseState_ == 1 ? 48.0 : 14.0;
            const double taperDistance = qMax(1.0, width() * 0.34);
            for (int segment = 1; segment <= kFilamentSegments; ++segment) {
                const QPointF midpoint =
                    (filamentPoints[segment - 1] + filamentPoints[segment]) * 0.5;
                const double distanceFromCore = qAbs(midpoint.x() - centre.x());
                const double stepDistanceFromFront = distanceFromCore - stepWaveDistance;
                const double beatDistanceFromFront = distanceFromCore - beatWaveDistance;
                const double stepWaveBand = std::exp(
                    -(stepDistanceFromFront * stepDistanceFromFront) /
                    (2.0 * waveWidth * waveWidth));
                const double beatWaveBand = std::exp(
                    -(beatDistanceFromFront * beatDistanceFromFront) /
                    (2.0 * waveWidth * waveWidth));
                const double centreTaper = 0.10 + 0.90 * std::exp(
                    -(distanceFromCore * distanceFromCore) /
                    (taperDistance * taperDistance));
                const int beatAlpha = static_cast<int>(
                    beatStateAlpha * beatWaveLife * beatWaveBand *
                    beatWaveScale * centreTaper);
                if (beatAlpha > 1) {
                    painter.setPen(QPen(
                        theme::withAlpha(beatPulseColour, beatAlpha),
                        0.9 + beatWaveScale * 0.55 * centreTaper,
                        Qt::SolidLine,
                        Qt::RoundCap));
                    painter.drawLine(filamentPoints[segment - 1], filamentPoints[segment]);
                }
                const int stepAlpha = static_cast<int>(
                    stepStateAlpha * stepWaveLife * stepWaveBand *
                    stepWaveScale * centreTaper);
                if (stepAlpha > 1) {
                    painter.setPen(QPen(
                        theme::withAlpha(pulseColour, stepAlpha),
                        0.9 + stepWaveScale * 0.55 * centreTaper,
                        Qt::SolidLine,
                        Qt::RoundCap));
                    painter.drawLine(filamentPoints[segment - 1], filamentPoints[segment]);
                }
            }
        }
    }

    if (active_ && (stepWaveLife > 0.01 || beatWaveLife > 0.01)) {
        painter.setBrush(Qt::NoBrush);
        const auto drawEchoes = [&](double phase, double scale, int state, QColor colour) {
            if (scale <= 0.005) return;
            for (int echo = 0; echo < 2; ++echo) {
                const double echoProgress = qMax(0.0, phase - echo * 0.13);
                if (echoProgress <= 0.0) continue;
                const double echoLife = qMax(
                    0.0, std::sin(echoProgress * 3.14159265358979323846));
                const double radiusX = 16.0 + echoProgress * width() * 0.52;
                const double radiusY = 8.0 + echoProgress * height() * 0.24;
                const double stateAlpha = state == 2 ? 58.0 : state == 1 ? 36.0 : 9.0;
                const double echoTaperDistance = qMax(1.0, width() * 0.34);
                const double echoTaper = std::exp(
                    -(radiusX * radiusX) /
                    (echoTaperDistance * echoTaperDistance));
                painter.setPen(QPen(
                    theme::withAlpha(
                        colour,
                        static_cast<int>(stateAlpha * echoLife * echoTaper * scale)),
                    0.8 + scale * 0.45,
                    Qt::SolidLine,
                    Qt::RoundCap));
                painter.drawEllipse(centre, radiusX, radiusY);
            }
        };
        drawEchoes(beatPulsePhase_, beatWaveScale, beatPulseState_, beatPulseColour);
        drawEchoes(pulsePhase_, stepWaveScale, pulseState_, pulseColour);
    }

    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    const double glowRadius = 20.0 + pulse * 14.0;
    QRadialGradient coreGlow(centre, glowRadius);
    coreGlow.setColorAt(0.0, theme::withAlpha(theme::gridBar, 38));
    coreGlow.setColorAt(0.28, theme::withAlpha(theme::gridBar, 20));
    coreGlow.setColorAt(0.58, theme::withAlpha(theme::nebulaPurple, 11));
    coreGlow.setColorAt(1.0, Qt::transparent);
    painter.setBrush(coreGlow);
    painter.setPen(Qt::NoPen);
    painter.drawEllipse(centre, glowRadius, glowRadius);

    const double coreRadius = 7.5 + pulse * 4.2;
    QRadialGradient coreMist(centre, coreRadius * 1.65);
    coreMist.setColorAt(0.0, theme::withAlpha(theme::gridBar, 42));
    coreMist.setColorAt(0.38, theme::withAlpha(theme::nebulaCoral, 24));
    coreMist.setColorAt(0.72, theme::withAlpha(theme::nebulaPurple, 15));
    coreMist.setColorAt(1.0, Qt::transparent);
    painter.setPen(Qt::NoPen);
    painter.setBrush(coreMist);
    painter.drawEllipse(centre, coreRadius * 1.65, coreRadius * 1.65);

    painter.setBrush(Qt::NoBrush);
    const std::array<QColor, 3> coreLineColours{
        theme::withAlpha(theme::gridBar, 150),
        theme::withAlpha(theme::nebulaCoral, 94),
        theme::withAlpha(theme::nebulaPurple, 112)};
    constexpr int kCoreSegments = 48;
    for (int ring = 0; ring < 3; ++ring) {
        QPainterPath coreLine;
        for (int segment = 0; segment <= kCoreSegments; ++segment) {
            const double angle = static_cast<double>(segment) / kCoreSegments *
                6.283185307179586;
            const double baseRadius = coreRadius * (0.58 + ring * 0.20);
            const double texture = std::sin(
                angle * (2.0 + ring) + seconds * (0.58 + ring * 0.16) + ring * 1.37) *
                coreRadius * (0.035 + ring * 0.012);
            const double radius = baseRadius + texture;
            const QPointF point(
                centre.x() + std::cos(angle) * radius,
                centre.y() + std::sin(angle) * radius);
            if (segment == 0) coreLine.moveTo(point);
            else coreLine.lineTo(point);
        }
        painter.setPen(QPen(
            coreLineColours[ring],
            ring == 0 ? 1.05 : 0.8,
            Qt::SolidLine,
            Qt::RoundCap,
            Qt::RoundJoin));
        painter.drawPath(coreLine);
    }

    QRadialGradient coreSeed(centre, 3.2 + pulse * 0.8);
    coreSeed.setColorAt(0.0, theme::withAlpha(theme::gridBar, 96));
    coreSeed.setColorAt(0.38, theme::withAlpha(theme::gridBar, 42));
    coreSeed.setColorAt(1.0, Qt::transparent);
    painter.setPen(Qt::NoPen);
    painter.setBrush(coreSeed);
    painter.drawEllipse(centre, 3.2 + pulse * 0.8, 3.2 + pulse * 0.8);
    painter.restore();
}

MetronomePatternWidget::MetronomePatternWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumHeight(154);
    setMouseTracking(true);
    setAccessibleName(QStringLiteral("Repeating metronome pattern"));
}

void MetronomePatternWidget::setPattern(
    int beats,
    int division,
    int tempoPulseUnits,
    const QVector<bool>& enabled,
    const QVector<bool>& accents)
{
    beats_ = qMax(1, beats);
    division_ = qMax(1, division);
    tempoPulseUnits_ = qMax(1, tempoPulseUnits);
    const int steps = beats_ * division_;
    enabled_ = enabled.mid(0, steps);
    accents_ = accents.mid(0, steps);
    enabled_.resize(steps);
    accents_.resize(steps);
    setMinimumWidth(beats_ * 128 + 24);
    updateGeometry();
    update();
}

void MetronomePatternWidget::setCurrentStep(int step, bool active)
{
    const int bounded = active && !enabled_.isEmpty()
        ? qBound(0, step, enabled_.size() - 1)
        : -1;
    if (currentStep_ == bounded && active_ == active) return;
    currentStep_ = bounded;
    active_ = active;
    update();
}

QSize MetronomePatternWidget::sizeHint() const
{
    return QSize(qMax(720, beats_ * 128 + 24), 154);
}

void MetronomePatternWidget::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRect content = rect().adjusted(12, 8, -12, -8);
    const double beatWidth = static_cast<double>(content.width()) / beats_;
    const double stepWidth = beatWidth / division_;
    const int headerHeight = 30;

    QFont beatFont = font();
    beatFont.setFamily(QStringLiteral("Bahnschrift"));
    beatFont.setPointSizeF(qMax(9.0, beatFont.pointSizeF() - 0.5));
    QFont stepFont = beatFont;
    stepFont.setPointSizeF(qMax(8.5, beatFont.pointSizeF() - 0.5));

    for (int beat = 0; beat < beats_; ++beat) {
        const QRectF beatRect(
            content.left() + beat * beatWidth,
            content.top(),
            beatWidth,
            content.height());
        painter.setPen(QPen(theme::border, 1.0));
        painter.setBrush(theme::editorBg);
        painter.drawRect(beatRect.adjusted(0.5, 0.5, -0.5, -0.5));
        if (beat % tempoPulseUnits_ == 0) {
            painter.fillRect(
                QRectF(beatRect.left(), beatRect.top(), 3.0, beatRect.height()),
                theme::nebulaPurple);
        }
        painter.setFont(beatFont);
        painter.setPen(theme::textMuted);
        painter.drawText(
            beatRect.adjusted(10, 0, -8, -beatRect.height() + headerHeight),
            Qt::AlignLeft | Qt::AlignVCenter,
            QStringLiteral("BEAT %1").arg(beat + 1));
        painter.setPen(QPen(theme::border, 1.0));
        painter.drawLine(
            QPointF(beatRect.left(), beatRect.top() + headerHeight),
            QPointF(beatRect.right(), beatRect.top() + headerHeight));

        for (int division = 0; division < division_; ++division) {
            const int step = beat * division_ + division;
            const QRectF stepRect(
                beatRect.left() + division * stepWidth,
                beatRect.top() + headerHeight,
                stepWidth,
                beatRect.height() - headerHeight);
            const bool live = active_ && step == currentStep_;
            if (live) {
                painter.fillRect(stepRect, theme::withAlpha(theme::accent, 48));
            }
            if (division > 0) {
                painter.setPen(QPen(theme::withAlpha(theme::border, 150), 1.0));
                painter.drawLine(stepRect.topLeft(), stepRect.bottomLeft());
            }

            const bool enabled = step < enabled_.size() && enabled_.at(step);
            const bool accent = enabled && step < accents_.size() && accents_.at(step);
            const QPointF centre(stepRect.center().x(), stepRect.center().y() - 3.0);
            painter.setPen(Qt::NoPen);
            if (accent) {
                painter.save();
                painter.translate(centre);
                painter.rotate(45.0);
                painter.setBrush(theme::gridBar);
                painter.drawRect(QRectF(-8.0, -8.0, 16.0, 16.0));
                painter.restore();
            } else if (enabled) {
                painter.setBrush(theme::accent);
                painter.drawEllipse(centre, 7.0, 7.0);
            } else {
                painter.setBrush(theme::editorBg);
                painter.setPen(QPen(theme::gridBeat, 1.0));
                painter.drawEllipse(centre, 5.0, 5.0);
            }
            painter.setFont(stepFont);
            painter.setPen(live ? theme::accent.lighter(130) : theme::textMuted);
            painter.drawText(
                stepRect.adjusted(2, 0, -2, -5),
                Qt::AlignHCenter | Qt::AlignBottom,
                QStringLiteral("%1.%2").arg(beat + 1).arg(division + 1));
        }
    }
}

int MetronomePatternWidget::stepAt(const QPoint& point) const
{
    const QRect content = rect().adjusted(12, 8, -12, -8);
    if (!content.contains(point) || point.y() < content.top() + 30) return -1;
    const int steps = beats_ * division_;
    if (steps <= 0 || content.width() <= 0) return -1;
    return qBound(0, (point.x() - content.left()) * steps / content.width(), steps - 1);
}

void MetronomePatternWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const int step = stepAt(event->position().toPoint());
    if (step < 0 || step >= enabled_.size() || step >= accents_.size()) return;
    const int currentState = enabled_.at(step)
        ? accents_.at(step) ? 2 : 1
        : 0;
    if (event->button() == Qt::LeftButton) {
        setStepState(step, (currentState + 1) % 3);
        event->accept();
        return;
    }

    QMenu menu(this);
    for (const auto& choice : QList<QPair<QString, int>>{
             {QStringLiteral("Muted"), 0},
             {QStringLiteral("Hit"), 1},
             {QStringLiteral("Accent"), 2}}) {
        QAction* action = menu.addAction(choice.first);
        action->setData(choice.second);
        action->setCheckable(true);
        action->setChecked(currentState == choice.second);
    }
    QAction* chosen = menu.exec(event->globalPosition().toPoint());
    if (chosen) setStepState(step, chosen->data().toInt());
    event->accept();
}

void MetronomePatternWidget::setStepState(int step, int state)
{
    if (step < 0 || step >= enabled_.size() || step >= accents_.size()) return;
    state = qBound(0, state, 2);
    const bool nextEnabled = state != 0;
    const bool nextAccent = state == 2;
    if (enabled_.at(step) == nextEnabled && accents_.at(step) == nextAccent) return;
    enabled_[step] = nextEnabled;
    accents_[step] = nextAccent;
    update();
    if (onStepChanged) onStepChanged(step, nextEnabled, nextAccent);
}

QVector<jam2::gui::GuiVirtualControl> MetronomePatternWidget::guiVirtualControls() const
{
    QVector<jam2::gui::GuiVirtualControl> controls;
    const int steps = qMin(enabled_.size(), accents_.size());
    controls.reserve(steps);
    for (int step = 0; step < steps; ++step) {
        controls.push_back(jam2::gui::makeGuiVirtualControl(
            QStringLiteral("metronome.pattern.step.%1").arg(step),
            QStringLiteral("metronome.pattern-step"),
            jam2::gui::GuiControlAvailability::StateGated,
            {QStringLiteral("cycle"), QStringLiteral("set-state")},
            QStringLiteral("metronome.pattern-step"),
            {
                {QStringLiteral("step"), step},
                {QStringLiteral("hit"), enabled_.at(step)},
                {QStringLiteral("accent"), accents_.at(step)},
                {QStringLiteral("current"), active_ && currentStep_ == step},
            }));
    }
    return controls;
}

bool MetronomePatternWidget::invokeGuiVirtualControl(
    const QString& id,
    const QString& operation,
    const QVariant& value,
    QString& error)
{
    const QString prefix = QStringLiteral("metronome.pattern.step.");
    if (!id.startsWith(prefix)) {
        error = QStringLiteral("metronome pattern target is invalid");
        return false;
    }
    bool stepOk = false;
    const int step = id.mid(prefix.size()).toInt(&stepOk);
    if (!stepOk || step < 0 || step >= enabled_.size() || step >= accents_.size()) {
        error = QStringLiteral("metronome pattern step is stale or out of range");
        return false;
    }
    const int currentState = enabled_.at(step) ? accents_.at(step) ? 2 : 1 : 0;
    if (operation == QStringLiteral("cycle")) {
        setStepState(step, (currentState + 1) % 3);
        return true;
    }
    bool stateOk = false;
    const int state = value.toInt(&stateOk);
    if (operation != QStringLiteral("set-state") || !stateOk || state < 0 || state > 2) {
        error = QStringLiteral("metronome pattern state must be 0, 1, or 2");
        return false;
    }
    setStepState(step, state);
    return true;
}

PerformanceHomeWidget::PerformanceHomeWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumSize(820, 500);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    history_.fill(0.0, 72);
    animationClock_.start();
    renderWindow_.start();
    rebuildBackground();
    // Decorative motion yields CPU time to audio callbacks and packet delivery.
    // Musical state updates and input actions still repaint immediately.
    animationTimer_.setInterval(50);
    QObject::connect(&animationTimer_, &QTimer::timeout, this, [this] {
        advanceAnimation();
    });
}

void PerformanceHomeWidget::setSongModel(const BeatGridModel* model)
{
    for (auto& cache : foregroundCaches_) cache.image = {};
    model_ = model;
    update();
}

void PerformanceHomeWidget::setChordPreviewVisible(bool visible)
{
    if (chordPreviewVisible_ == visible) return;
    chordPreviewVisible_ = visible;
    if (!visible) {
        foregroundCaches_[0].image = {};
        foregroundCaches_[1].image = {};
    }
    chordHitRect_ = {};
    chordRunwayRect_ = {};
    update();
}

void PerformanceHomeWidget::setBeatPreviewVisible(bool visible)
{
    if (beatPreviewVisible_ == visible) return;
    beatPreviewVisible_ = visible;
    if (!visible) {
        foregroundCaches_[2].image = {};
        foregroundCaches_[3].image = {};
    }
    currentBeatHitRect_ = {};
    nextBeatHitRect_ = {};
    update();
}

void PerformanceHomeWidget::setMeterMap(std::shared_ptr<const jam2::metronome::MeterMap> map)
{
    if (map == meterMap_) return;
    meterMap_ = std::move(map);
    for (auto& cache : foregroundCaches_) cache.image = {};
    update();
}

quint64 PerformanceHomeWidget::barIndex(quint64 beat) const
{
    return meterMap_ ? meterMap_->barAtBeat(static_cast<int>(beat)) : beat / qMax(1, beatsPerBar_);
}

quint64 PerformanceHomeWidget::beatInBar(quint64 beat) const
{
    return meterMap_ ? beat - meterMap_->beatAtBar(static_cast<int>(barIndex(beat))) :
        beat % qMax(1, beatsPerBar_);
}

void PerformanceHomeWidget::setTiming(
    quint64 absoluteBeat,
    int subdivision,
    int beatsPerBar,
    double beatPhase,
    bool running)
{
    const int boundedSubdivision = qMax(0, subdivision);
    const int boundedBeatsPerBar = qMax(1, beatsPerBar);
    const double boundedBeatPhase = qBound(0.0, beatPhase, 0.999999);
    const int previousActiveBeat = beatsPerBar_ > 0
        ? static_cast<int>(absoluteBeat_ % static_cast<quint64>(beatsPerBar_))
        : 0;
    const int nextActiveBeat = static_cast<int>(
        absoluteBeat % static_cast<quint64>(boundedBeatsPerBar));
    const bool beatStateChanged = previousActiveBeat != nextActiveBeat ||
        beatsPerBar_ != boundedBeatsPerBar || running_ != running;

    const bool songBeatChanged = absoluteBeat_ != absoluteBeat;
    absoluteBeat_ = absoluteBeat;
    subdivision_ = boundedSubdivision;
    beatsPerBar_ = boundedBeatsPerBar;
    beatPhase_ = boundedBeatPhase;
    running_ = running;
    if (beatStateChanged && !currentBeatHitRect_.isEmpty()) {
        update(currentBeatHitRect_.adjusted(0, 0, 0, -currentBeatHitRect_.height() + 32));
    }
    if (songBeatChanged || beatStateChanged) {
        update(chordHitRect_.adjusted(-14, -14, 14, 14));
        update(chordRunwayRect_);
        update(currentBeatHitRect_.adjusted(-1, -25, 1, 1));
        update(nextBeatHitRect_.adjusted(-1, -1, 1, 1));
    }
}

void PerformanceHomeWidget::setAudioPeaks(const jam2::EngineGuiPeakSnapshot& peaks)
{
    const auto normalized = [](int ppm) {
        const double value = qBound(0.0, static_cast<double>(ppm) / 1000000.0, 1.0);
        return value < 0.001
            ? 0.0
            : qMin(1.0, std::pow(value, 0.48) * 1.45);
    };
    const double input = normalized(peaks.input_peak_ppm);
    const double remote = normalized(peaks.remote_peak_ppm);
    const double track = normalized(peaks.prepared_track_peak_ppm);
    targetEnergy_ = qBound(
        0.0,
        1.0 - (1.0 - input) * (1.0 - remote) * (1.0 - track),
        1.0);
}

void PerformanceHomeWidget::setTunerSnapshot(const jam2::EnginePitchSnapshot& snapshot)
{
    tuner_ = snapshot;
    if (!tuner_.enabled) {
        tunerExpanded_ = false;
    }
}

void PerformanceHomeWidget::setPeers(QVector<PerformancePeerPresentation> peers)
{
    peers_ = std::move(peers);
    const int maximumOffset = qMax(0, peers_.size() - peerVisibleCapacity());
    peerScrollOffset_ = qBound(0, peerScrollOffset_, maximumOffset);
    update();
}

void PerformanceHomeWidget::updateAnimatedForeground()
{
    if (!isVisible()) return;
    if (width() <= 0 || height() <= 0) return;

    constexpr int headerHeight = 116;
    constexpr int sideLeftWidth = 150;
    constexpr int sideRightWidth = 250;
    const int previewHeight = width() >= 900
        ? qBound(160, height() / 3, 260)
        : qBound(150, height() / 3, 320);
    const int previewTop = qMax(
        headerHeight,
        height() - 24 - previewHeight);
    const int middleHeight = qMax(0, previewTop - headerHeight + 12);

    QRegion animated(QRect(0, 0, width(), headerHeight));
    animated += QRect(
        qMax(0, width() / 2 - 280),
        headerHeight - 8,
        qMin(560, width()),
        middleHeight);
    animated += QRect(0, qMax(0, previewTop - 12), width(), height() - previewTop + 12);
    animated += QRect(0, headerHeight, qMin(sideLeftWidth, width()), middleHeight);
    animated += QRect(
        qMax(0, width() - sideRightWidth),
        headerHeight,
        qMin(sideRightWidth, width()),
        middleHeight);

    if (novaStartMs_ >= 0) {
        constexpr int novaExtent = 116;
        const QPoint center(
            qRound(novaPosition_.x() * width()),
            qRound(novaPosition_.y() * height()));
        animated += QRect(
            center.x() - novaExtent,
            center.y() - novaExtent,
            novaExtent * 2,
            novaExtent * 2);
    }
    update(animated.intersected(rect()));
}

void PerformanceHomeWidget::setSelectedPeer(std::uint64_t peerId)
{
    if (selectedPeerId_ == peerId) {
        return;
    }
    selectedPeerId_ = peerId;
    update();
}

void PerformanceHomeWidget::setTrackGainDb(double gainDb)
{
    const double bounded = qBound(-60.0, gainDb, 12.0);
    if (qFuzzyCompare(trackGainDb_, bounded)) {
        return;
    }
    trackGainDb_ = bounded;
    update();
}

void PerformanceHomeWidget::setTrackWaveform(std::vector<float> peaks, bool valid)
{
    trackWaveformPeaks_ = std::move(peaks);
    trackWaveformValid_ = valid && !trackWaveformPeaks_.empty();
    update();
}

void PerformanceHomeWidget::setTrackBpmMismatch(
    bool mismatched,
    double backingBpm,
    double sessionBpm)
{
    if (trackBpmMismatch_ == mismatched && qFuzzyCompare(backingBpm_, backingBpm) &&
        qFuzzyCompare(sessionBpm_, sessionBpm)) {
        return;
    }
    trackBpmMismatch_ = mismatched;
    backingBpm_ = backingBpm;
    sessionBpm_ = sessionBpm;
    update();
}

void PerformanceHomeWidget::setTrackTransferStatus(const QString& status)
{
    if (trackTransferStatus_ == status) {
        return;
    }
    trackTransferStatus_ = status;
    update();
}

void PerformanceHomeWidget::setWavGenerationActive(bool active)
{
    if (wavGenerationActive_ == active) {
        return;
    }
    wavGenerationActive_ = active;
    update();
}

void PerformanceHomeWidget::setJamTasterTaskStatus(bool active, int percent)
{
    if (jamTasterTaskActive_ == active && jamTasterTaskProgress_ == percent) return;
    jamTasterTaskActive_ = active;
    jamTasterTaskProgress_ = qBound(0, percent, 100);
    update();
}

void PerformanceHomeWidget::setWebcamState(jam2::video::ToggleState state)
{
    if (webcamState_==state) return;
    webcamState_=state; update();
}

void PerformanceHomeWidget::setJamRecordingState(
    bool enabled,
    bool active,
    const QString& takeName)
{
    if (jamRecordingEnabled_ == enabled && jamRecordingActive_ == active &&
        jamRecordingTake_ == takeName) return;
    jamRecordingEnabled_ = enabled;
    jamRecordingActive_ = active;
    jamRecordingTake_ = takeName;
    update();
}

void PerformanceHomeWidget::setBankState(
    int liveBank,
    int pendingBank,
    quint64 beatsUntilSwitch,
    int pendingBeatsPerBar,
    bool localOnly,
    const QString& status)
{
    const int bankCount = model_ ? qMax(1, model_->sections().size()) : 4;
    const int boundedLiveBank = qBound(0, liveBank, bankCount - 1);
    const int boundedPendingBank = pendingBank >= 0 && pendingBank < bankCount
        ? pendingBank
        : -1;
    const quint64 boundedBeatsUntilSwitch = boundedPendingBank >= 0
        ? beatsUntilSwitch
        : 0;
    const int boundedPendingBeatsPerBar = qMax(1, pendingBeatsPerBar);
    if (liveBank_ == boundedLiveBank &&
        pendingBank_ == boundedPendingBank &&
        pendingBankBeatsRemaining_ == boundedBeatsUntilSwitch &&
        pendingBankBeatsPerBar_ == boundedPendingBeatsPerBar &&
        bankLocalOnly_ == localOnly &&
        bankTransitionStatus_ == status) {
        return;
    }
    liveBank_ = boundedLiveBank;
    pendingBank_ = boundedPendingBank;
    pendingBankBeatsRemaining_ = boundedBeatsUntilSwitch;
    pendingBankBeatsPerBar_ = boundedPendingBeatsPerBar;
    bankLocalOnly_ = localOnly;
    bankTransitionStatus_ = status;
    updateAnimatedForeground();
}

void PerformanceHomeWidget::setArrangementState(bool running, bool armed)
{
    if (arrangementRunning_ == running && arrangementArmed_ == armed) return;
    arrangementRunning_ = running;
    arrangementArmed_ = armed;
    updateAnimatedForeground();
}

QString PerformanceHomeWidget::rendererStatsText() const
{
    QString stats = rendererStats_;
    const auto presentation = backgroundPresentationStats();
    stats += QStringLiteral(" | native background %1x%2 @%3 %4 MiB/%5 MiB refreshes %6 reused %7 fallback %8")
        .arg(presentation.pixelSize.width()).arg(presentation.pixelSize.height())
        .arg(presentation.devicePixelRatio, 0, 'f', 2)
        .arg(static_cast<double>(presentation.bytes) / (1024.0 * 1024.0), 0, 'f', 1)
        .arg(static_cast<double>(presentation.maximumBytes) / (1024.0 * 1024.0), 0, 'f', 0)
        .arg(presentation.refreshes).arg(presentation.reusedPaints).arg(presentation.fallbackPaints);
    const auto foreground = foregroundStats();
    stats += QStringLiteral(" | static foreground %1 MiB/%2 MiB chord %3 runway %4 current %5 next %6 reused %7 fallback %8")
        .arg(static_cast<double>(foreground.bytes) / (1024.0 * 1024.0), 0, 'f', 1)
        .arg(static_cast<double>(foreground.maximumBytes) / (1024.0 * 1024.0), 0, 'f', 0)
        .arg(foreground.refreshes[0]).arg(foreground.refreshes[1])
        .arg(foreground.refreshes[2]).arg(foreground.refreshes[3])
        .arg(foreground.reusedPaints).arg(foreground.fallbackPaints);
    if (!tuner_.enabled) {
        return stats + QStringLiteral(" | tuner off");
    }
    const double averageUs = tuner_.analyzed_windows > 0
        ? static_cast<double>(tuner_.processing_time_sum_us) /
            static_cast<double>(tuner_.analyzed_windows)
        : 0.0;
    return stats + QStringLiteral(
        " | tuner tap %1 hops %2 windows %3 rejected %4 avg %5 us max %6 us ring %7/%8 overruns %9")
        .arg(tuner_.callback_tap_enabled ? QStringLiteral("on") : QStringLiteral("off"))
        .arg(static_cast<qulonglong>(tuner_.input_hops))
        .arg(static_cast<qulonglong>(tuner_.analyzed_windows))
        .arg(static_cast<qulonglong>(tuner_.rejected_windows))
        .arg(averageUs, 0, 'f', 1)
        .arg(static_cast<qulonglong>(tuner_.processing_time_max_us))
        .arg(tuner_.ring_depth_frames)
        .arg(tuner_.ring_capacity_frames)
        .arg(static_cast<qulonglong>(tuner_.ring.overruns));
}

PerformanceForegroundStats PerformanceHomeWidget::foregroundStats() const noexcept
{
    PerformanceForegroundStats stats;
    stats.visible = isVisible();
    stats.animationActive = animationTimer_.isActive();
    stats.animationIntervalMs = animationTimer_.interval();
    stats.backgroundMotionEnabled = kBackgroundMotionEnabled;
    stats.animationTicks = animationTicks_;
    stats.paintEvents = paintEvents_;
    for (std::size_t i = 0; i < foregroundCaches_.size(); ++i) {
        stats.bytes += foregroundCaches_[i].image.sizeInBytes();
        stats.refreshes[i] = foregroundCaches_[i].refreshes;
    }
    stats.reusedPaints = foregroundReusedPaints_;
    stats.fallbackPaints = foregroundFallbackPaints_;
    return stats;
}

PerformanceHomeWidget::ForegroundKey PerformanceHomeWidget::foregroundKey(
    const QRect& bounds, int bank, int meter, quint64 beat, int activeBeat) const
{
    return {model_, model_ ? model_->revision() : -1, bounds, font(), devicePixelRatioF(),
        bank, meter, beat, activeBeat};
}

void PerformanceHomeWidget::paintForeground(QPainter& painter, ForegroundPart part,
    const ForegroundKey& key, const std::function<void(QPainter&)>& draw)
{
    auto& cache = foregroundCaches_[static_cast<std::size_t>(part)];
    const QSize pixels(static_cast<int>(std::ceil(key.bounds.width() * key.ratio)),
        static_cast<int>(std::ceil(key.bounds.height() * key.ratio)));
    // Four independently bounded layers; preserve the moving background through alpha.
    constexpr qint64 maximumLayerBytes = 8 * 1024 * 1024;
    if (pixels.isEmpty() || static_cast<qint64>(pixels.width()) * pixels.height() * 4 > maximumLayerBytes) {
        cache.image = {};
        ++foregroundFallbackPaints_;
        draw(painter);
        return;
    }
    if (cache.image.isNull() || !(cache.key == key)) {
        if (cache.image.size() != pixels || cache.image.devicePixelRatio() != key.ratio) {
            cache.image = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
            cache.image.setDevicePixelRatio(key.ratio);
        }
        if (cache.image.isNull()) {
            ++foregroundFallbackPaints_;
            draw(painter);
            return;
        }
        cache.image.fill(Qt::transparent);
        QPainter layer(&cache.image);
        layer.setRenderHints(painter.renderHints());
        layer.setFont(painter.font());
        layer.translate(-key.bounds.topLeft());
        draw(layer);
        cache.key = key;
        ++cache.refreshes;
    } else {
        ++foregroundReusedPaints_;
    }
    painter.drawImage(key.bounds.topLeft(), cache.image);
}

PerformanceBackgroundPresentationStats PerformanceHomeWidget::backgroundPresentationStats() const noexcept
{
    PerformanceBackgroundPresentationStats stats;
    stats.layersReady = backgroundLayersReady_;
    stats.revealActive = backgroundLayersReadyMs_ >= 0 &&
        lastBackgroundCompositeMs_ < backgroundLayersReadyMs_ + 5000;
    stats.pixelSize = backgroundPresentationCache_.size();
    stats.devicePixelRatio = backgroundPresentationCache_.devicePixelRatio();
    stats.bytes = backgroundPresentationCache_.sizeInBytes();
    stats.refreshes = backgroundPresentationRefreshes_;
    stats.reusedPaints = backgroundPresentationReusedPaints_;
    stats.fallbackPaints = backgroundPresentationFallbackPaints_;
    return stats;
}

PerformanceHomeWidget::SongPosition PerformanceHomeWidget::songPosition(
    quint64 absoluteBeat) const
{
    const quint64 total =
        model_ != nullptr && !model_->sections().isEmpty()
        ? static_cast<quint64>(qMax(0, model_->section(
            qBound(0, liveBank_, model_->sections().size() - 1)).beats))
        : 0;
    if (total == 0) {
        return {};
    }
    SongPosition result = songPositionFromSongBeat(absoluteBeat % total);
    result.totalBeats = total;
    return result;
}

PerformanceHomeWidget::SongPosition PerformanceHomeWidget::songPositionFromSongBeat(
    quint64 songBeat) const
{
    return songPositionForBankBeat(liveBank_, songBeat);
}

PerformanceHomeWidget::SongPosition PerformanceHomeWidget::songPositionForBankBeat(
    int bankIndex,
    quint64 songBeat) const
{
    SongPosition result;
    if (model_ == nullptr || model_->sections().isEmpty()) {
        return result;
    }
    const quint64 total =
        static_cast<quint64>(qMax(0, model_->section(
            qBound(0, bankIndex, model_->sections().size() - 1)).beats));
    result.totalBeats = total;
    if (total == 0) {
        return result;
    }
    result.songBeat = songBeat % total;
    result.section = qBound(0, bankIndex, model_->sections().size() - 1);
    result.sectionBeat = static_cast<int>(result.songBeat);
    return result;
}

QString PerformanceHomeWidget::chordAt(const SongPosition& position) const
{
    if (model_ == nullptr || position.totalBeats == 0) {
        return QStringLiteral("—");
    }
    for (quint64 distance = 0; distance < position.totalBeats; ++distance) {
        const quint64 candidateBeat =
            (position.songBeat + position.totalBeats - distance) % position.totalBeats;
        const SongPosition candidate = songPositionForBankBeat(position.section, candidateBeat);
        const QString value =
            model_->section(candidate.section).chords.value(candidate.sectionBeat).trimmed();
        if (value == QStringLiteral("-")) {
            return QStringLiteral("—");
        }
        if (!value.isEmpty()) {
            return value;
        }
    }
    return QStringLiteral("—");
}

QVector<QPair<QString, QString>> PerformanceHomeWidget::upcomingChords(
    const SongPosition& position) const
{
    QVector<QPair<QString, QString>> result;
    if (model_ == nullptr || position.totalBeats == 0) {
        return result;
    }
    const quint64 liveBeatsPerBar = static_cast<quint64>(qMax(1, beatsPerBar_));
    const quint64 pendingBeats = pendingBank_ >= 0
        ? static_cast<quint64>(qMax(0, model_->section(
            qBound(0, pendingBank_, model_->sections().size() - 1)).beats))
        : 0;
    const quint64 largestBeatsPerBar = qMax(
        liveBeatsPerBar,
        static_cast<quint64>(qMax(1, pendingBankBeatsPerBar_)));
    const quint64 searchBeats =
        position.totalBeats + pendingBeats + 3 * largestBeatsPerBar;
    QString previous = chordAt(position);
    bool wasAfterSwitch = false;
    for (quint64 distance = 1;
         distance <= searchBeats && result.size() < 3;
         ++distance) {
        const bool afterSwitch = pendingBank_ >= 0 && pendingBankBeatsRemaining_ > 0 &&
            distance >= pendingBankBeatsRemaining_;
        const SongPosition candidate = afterSwitch
            ? songPositionForBankBeat(
                pendingBank_, distance - pendingBankBeatsRemaining_)
            : songPositionFromSongBeat(
                (position.songBeat + distance) % position.totalBeats);
        const int locationBeatsPerBar = qMax(
            1, afterSwitch ? pendingBankBeatsPerBar_ : beatsPerBar_);
        const QString authoredChord =
            model_->section(candidate.section).chords.value(candidate.sectionBeat).trimmed();
        QString value = previous;
        if (afterSwitch && !wasAfterSwitch) {
            value = chordAt(candidate);
        }
        if (authoredChord == QStringLiteral("-")) {
            value = QStringLiteral("—");
        } else if (!authoredChord.isEmpty()) {
            value = authoredChord;
        }
        const bool chordChanged = value != previous;
        const auto within = afterSwitch ? candidate.songBeat % static_cast<quint64>(locationBeatsPerBar) :
            beatInBar(candidate.songBeat);
        const bool startsBar = within == 0;
        const bool entersDifferentBankChord = afterSwitch && !wasAfterSwitch && chordChanged;
        if (!startsBar && !entersDifferentBankChord &&
            (authoredChord.isEmpty() || !chordChanged)) {
            previous = value;
            wasAfterSwitch = afterSwitch;
            continue;
        }
        const QString location = QStringLiteral("%1.%2")
            .arg((afterSwitch ? candidate.songBeat / static_cast<quint64>(locationBeatsPerBar) :
                barIndex(candidate.songBeat)) + 1)
            .arg(within + 1);
        result.push_back({value, location});
        previous = value;
        wasAfterSwitch = afterSwitch;
    }
    return result;
}

QPair<QString, QString> PerformanceHomeWidget::lyricLines(
    const SongPosition& position) const
{
    if (model_ == nullptr || position.totalBeats == 0) {
        return {};
    }
    QString current;
    for (quint64 beat = 0; beat <= position.songBeat; ++beat) {
        const SongPosition candidate = songPositionFromSongBeat(beat);
        const QString cue =
            model_->section(candidate.section).lyrics.value(candidate.sectionBeat).trimmed();
        if (!cue.isEmpty()) {
            current = cue;
        }
    }
    QString next;
    for (quint64 beat = position.songBeat + 1; beat < position.totalBeats; ++beat) {
        const SongPosition candidate = songPositionFromSongBeat(beat);
        const QString cue =
            model_->section(candidate.section).lyrics.value(candidate.sectionBeat).trimmed();
        if (!cue.isEmpty()) {
            next = cue;
            break;
        }
    }
    return {current, next};
}

int PerformanceHomeWidget::peerVisibleCapacity() const
{
    if (width() >= 900) {
        return 10;
    }
    return qBound(
        1,
        qMax(1, width() - 48) / kPeerChipWidth,
        kPeerVisibleCount);
}

void PerformanceHomeWidget::rebuildBackground()
{
    if (spaceCache_.isNull()) {
        authoredNebulaSource_.load(
            QStringLiteral(":/jam2/assets/performance-nebula-v1.png"));
        if (authoredNebulaSource_.isNull()) {
            authoredNebulaSource_ = QImage(
                QSize(1600, 900),
                QImage::Format_ARGB32_Premultiplied);
            authoredNebulaSource_.fill(QColor(3, 6, 12));
        }
        spaceCache_ = std::move(authoredNebulaSource_);
        backgroundFrameCache_ = QImage(
            QSize(kBackgroundLayerWidth, kBackgroundLayerHeight),
            QImage::Format_ARGB32_Premultiplied);
        backgroundFrameCache_.fill(Qt::transparent);
        backgroundCacheBytes_ =
            spaceCache_.sizeInBytes() + backgroundFrameCache_.sizeInBytes();
        lastBackgroundCompositeMs_ = -1;
    }

    if (backgroundLayersReady_ || backgroundLayerBuildPending_) return;
    backgroundLayerBuildPending_ = true;
    const QPointer<PerformanceHomeWidget> widget(this);
    QThreadPool::globalInstance()->start([widget] {
        const auto layers = buildPerformanceBackgroundLayers();
        if (!widget) return;
        QMetaObject::invokeMethod(
            widget.data(),
            [widget, layers] {
                if (!widget) return;
                widget->nebulaCache_ = std::move(layers->nebula);
                widget->nebulaMorphCache_ = std::move(layers->nebulaMorph);
                widget->filamentCache_ = std::move(layers->filament);
                widget->dustCache_ = std::move(layers->dust);
                widget->backgroundBuildNanoseconds_ = layers->buildNanoseconds;
                widget->backgroundCacheBytes_ =
                    widget->spaceCache_.sizeInBytes() +
                    widget->nebulaCache_.sizeInBytes() +
                    widget->nebulaMorphCache_.sizeInBytes() +
                    widget->filamentCache_.sizeInBytes() +
                    widget->dustCache_.sizeInBytes() +
                    widget->backgroundFrameCache_.sizeInBytes();
                widget->backgroundLayerBuildPending_ = false;
                widget->backgroundLayersReady_ = true;
                widget->backgroundLayersReadyMs_ =
                    widget->animationClock_.elapsed();
                widget->lastBackgroundCompositeMs_ = -1;
                widget->update();
            },
            Qt::QueuedConnection);
    });
}


void PerformanceHomeWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    lastAnimationMs_ = animationClock_.elapsed();
    animationTimer_.start();
}

void PerformanceHomeWidget::hideEvent(QHideEvent* event)
{
    animationTimer_.stop();
    QWidget::hideEvent(event);
}

void PerformanceHomeWidget::advanceAnimation()
{
    if (!isVisible()) {
        return;
    }
    ++animationTicks_;
    const qint64 now = animationClock_.elapsed();
    const double delta = qBound(0.001, static_cast<double>(now - lastAnimationMs_) / 1000.0, 0.1);
    lastAnimationMs_ = now;
    const double timeConstant = targetEnergy_ > envelope_ ? 0.045 : 0.78;
    const double coefficient = 1.0 - std::exp(-delta / timeConstant);
    envelope_ += (targetEnergy_ - envelope_) * coefficient;
    if (tuner_.valid) {
        displayedTunerCents_ +=
            (qBound(-50.0, tuner_.cents, 50.0) - displayedTunerCents_) * 0.28;
        tunerOrbOpacity_ += (1.0 - tunerOrbOpacity_) * 0.32;
    } else {
        tunerOrbOpacity_ *= 0.78;
    }
    if (history_.isEmpty()) {
        history_.fill(0.0, 72);
    }
    history_.removeFirst();
    history_.push_back(envelope_);
    if (novaStartMs_ >= 0 && now - novaStartMs_ > kNovaLifetimeMs) {
        novaStartMs_ = -1;
        novaEligibleMs_ = now + 15000;
    }
    if (novaStartMs_ < 0 && now >= novaEligibleMs_) {
        constexpr double kMeanNovaWaitSeconds = 45.0;
        const double eventProbability =
            1.0 - std::exp(-delta / kMeanNovaWaitSeconds);
        if (QRandomGenerator::global()->generateDouble() < eventProbability) {
            novaStartMs_ = now;
            novaPosition_ = QPointF(
                0.12 + QRandomGenerator::global()->generateDouble() * 0.76,
                0.10 + QRandomGenerator::global()->generateDouble() * 0.48);
        }
    }
    const bool backgroundChanging = kBackgroundMotionEnabled ||
        (backgroundLayersReadyMs_ >= 0 && lastBackgroundCompositeMs_ < backgroundLayersReadyMs_ + 5000);
    if (backgroundChanging && (lastBackgroundRepaintMs_ < 0 ||
        now - lastBackgroundRepaintMs_ >= kBackgroundCompositeIntervalMs)) {
        lastBackgroundRepaintMs_ = now;
        update();
    } else {
        updateAnimatedForeground();
    }
}

void PerformanceHomeWidget::paintNebulaFields(
    QPainter& painter,
    double seconds,
    double participantComplexity)
{
    const QRectF viewport(rect());
    const double motionSeconds = kBackgroundMotionEnabled ? seconds : 0.0;
    const double complexityMotion = 1.0 + participantComplexity * 0.12;
    const QPointF primaryOffset(
        std::sin(motionSeconds * 0.082) * 42.0 * complexityMotion,
        std::cos(motionSeconds * 0.064) * 26.0 * complexityMotion);
    const QPointF counterOffset(
        std::cos(motionSeconds * 0.057) * 50.0 * complexityMotion,
        std::sin(motionSeconds * 0.076) * 30.0 * complexityMotion);
    const QPointF dustOffset(
        std::sin(motionSeconds * 0.049 + 1.3) * kBackgroundMaximumParallaxPixels,
        std::cos(motionSeconds * 0.041 + 0.4) * 34.0);
    const QPointF filamentOffset(
        std::sin(motionSeconds * 0.108 + 0.7) * 32.0,
        std::cos(motionSeconds * 0.087 + 1.1) * 20.0);
    const double morph = 0.5 - 0.5 * std::cos(
        motionSeconds * (2.0 * 3.14159265358979323846 / kBackgroundMorphSeconds));
    const double breathing = 1.0 + std::sin(motionSeconds * 0.095) * 0.012;
    const qint64 nowMs = static_cast<qint64>(std::lround(seconds * 1000.0));
    const double layerReveal = backgroundLayersReadyMs_ < 0
        ? 0.0
        : smoothStep(
            0.0,
            1.0,
            static_cast<double>(nowMs - backgroundLayersReadyMs_) / 5000.0);
    const bool backgroundChanging = kBackgroundMotionEnabled ||
        (backgroundLayersReadyMs_ >= 0 && lastBackgroundCompositeMs_ < backgroundLayersReadyMs_ + 5000);
    if (lastBackgroundCompositeMs_ < 0 || (backgroundChanging &&
        nowMs - lastBackgroundCompositeMs_ >= kBackgroundCompositeIntervalMs)) {
        lastBackgroundCompositeMs_ = nowMs;
        QPainter backgroundPainter(&backgroundFrameCache_);
        backgroundPainter.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF cacheViewport(backgroundFrameCache_.rect());
        backgroundPainter.setCompositionMode(QPainter::CompositionMode_Source);
        backgroundPainter.setOpacity(1.0);
        backgroundPainter.fillRect(cacheViewport, Qt::transparent);

        const double overscanX = cacheViewport.width() * 0.065;
        const double overscanY = cacheViewport.height() * 0.065;
        const QRectF field = cacheViewport.adjusted(
            -overscanX, -overscanY, overscanX, overscanY);
        const double xScale = backgroundFrameCache_.width() /
            static_cast<double>(qMax(1, width()));
        const double yScale = backgroundFrameCache_.height() /
            static_cast<double>(qMax(1, height()));
        const auto scaledOffset = [xScale, yScale](const QPointF& offset) {
            return QPointF(offset.x() * xScale, offset.y() * yScale);
        };
        const QRectF breathingField = scaledAroundCenter(field, breathing);

        backgroundPainter.setCompositionMode(QPainter::CompositionMode_Screen);
        backgroundPainter.setOpacity(0.50 * layerReveal * (1.0 - morph));
        backgroundPainter.drawImage(
            breathingField.translated(scaledOffset(primaryOffset)),
            nebulaCache_);
        backgroundPainter.setOpacity(0.50 * layerReveal * morph);
        backgroundPainter.drawImage(
            breathingField.translated(scaledOffset(counterOffset)),
            nebulaMorphCache_);

        backgroundPainter.setOpacity(0.82 * layerReveal);
        backgroundPainter.drawImage(
            scaledAroundCenter(
                field,
                1.0 + std::sin(motionSeconds * 0.123) * 0.010)
                .translated(scaledOffset(filamentOffset)),
            filamentCache_);

        backgroundPainter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        backgroundPainter.setOpacity(0.62 * layerReveal);
        backgroundPainter.drawImage(
            field.translated(scaledOffset(dustOffset)),
            dustCache_);
    }

    // Keep the authored images and time-based background motion. On Retina
    // displays, repeatedly scaling and alpha-blending these same two
    // large images makes Qt's raster pool compete with audio delivery. Compose
    // them at device resolution only when the background or geometry changes;
    // ordinary foreground repaints then copy one opaque image without scaling.
    const double pixelRatio = devicePixelRatioF();
    const QSize pixelSize(static_cast<int>(std::ceil(width() * pixelRatio)),
        static_cast<int>(std::ceil(height() * pixelRatio)));
    const auto requestedBytes = static_cast<std::uint64_t>(pixelSize.width()) *
        static_cast<std::uint64_t>(pixelSize.height()) * 4U;
    if (requestedBytes <= static_cast<std::uint64_t>(PerformanceBackgroundPresentationStats{}.maximumBytes)) {
        const bool geometryChanged = backgroundPresentationCache_.size() != pixelSize ||
            backgroundPresentationCache_.devicePixelRatio() != pixelRatio;
        if (geometryChanged) {
            backgroundPresentationCache_ = QImage(pixelSize, QImage::Format_RGB32);
            backgroundPresentationCache_.setDevicePixelRatio(pixelRatio);
            presentedBackgroundCompositeMs_ = -2;
        }
        const bool refresh = geometryChanged || presentedBackgroundCompositeMs_ != lastBackgroundCompositeMs_;
        if (!backgroundPresentationCache_.isNull() && refresh) {
            QPainter composed(&backgroundPresentationCache_);
            if (composed.isActive()) {
                composed.setRenderHint(QPainter::SmoothPixmapTransform);
                composed.fillRect(viewport, width() >= 900 ? QColor(3, 5, 6) : QColor(4, 5, 13));
                composed.drawImage(viewport, spaceCache_, QRectF(spaceCache_.rect()));
                composed.drawImage(viewport, backgroundFrameCache_, QRectF(backgroundFrameCache_.rect()));
                presentedBackgroundCompositeMs_ = lastBackgroundCompositeMs_;
                ++backgroundPresentationRefreshes_;
            }
        }
        if (!backgroundPresentationCache_.isNull() && presentedBackgroundCompositeMs_ == lastBackgroundCompositeMs_) {
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            painter.setOpacity(1.0);
            painter.drawImage(QPointF(0, 0), backgroundPresentationCache_);
            painter.restore();
            if (!refresh) ++backgroundPresentationReusedPaints_;
            return;
        }
    } else {
        backgroundPresentationCache_ = {};
        presentedBackgroundCompositeMs_ = -2;
    }
    ++backgroundPresentationFallbackPaints_;
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setOpacity(1.0);
    painter.drawImage(viewport, spaceCache_, QRectF(spaceCache_.rect()));
    painter.drawImage(
        viewport,
        backgroundFrameCache_,
        QRectF(backgroundFrameCache_.rect()));
    painter.restore();
}

void PerformanceHomeWidget::paintChordProgress(QPainter& painter, const SongPosition& position)
{
    const QRect progressRect = chordHitRect_.adjusted(-11, -11, 11, 11);
    const double songProgress = position.totalBeats > 0
        ? (static_cast<double>(position.songBeat) + beatPhase_) /
            static_cast<double>(position.totalBeats)
        : 0.0;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(89, 107, 111, 90), 3));
    painter.drawEllipse(progressRect);
    painter.setPen(QPen(QColor(232, 164, 74), 4, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(
        progressRect,
        90 * 16,
        -static_cast<int>(songProgress * 360.0 * 16.0));
}

void PerformanceHomeWidget::paintHtmlStage()
{
    QElapsedTimer paintClock;
    paintClock.start();
    if (spaceCache_.isNull()) {
        rebuildBackground();
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor(3, 5, 6));

    const double seconds = static_cast<double>(animationClock_.elapsed()) / 1000.0;
    const double participantComplexity =
        qBound(0.0, static_cast<double>(peers_.size()) / 8.0, 1.0);
    paintNebulaFields(painter, seconds, participantComplexity);

    if (novaStartMs_ >= 0) {
        const double age = qBound(
            0.0,
            static_cast<double>(animationClock_.elapsed() - novaStartMs_) /
                static_cast<double>(kNovaLifetimeMs),
            1.0);
        const double alpha = smoothStep(0.0, 0.24, age) *
            (1.0 - smoothStep(0.58, 1.0, age));
        const QPointF center(novaPosition_.x() * width(), novaPosition_.y() * height());
        const double radius = 50.0 + 55.0 * age;
        QRadialGradient nova(center, radius);
        nova.setColorAt(0.0, QColor(255, 245, 221, static_cast<int>(125 * alpha)));
        nova.setColorAt(0.16, QColor(230, 117, 107, static_cast<int>(62 * alpha)));
        nova.setColorAt(0.52, QColor(164, 111, 218, static_cast<int>(18 * alpha)));
        nova.setColorAt(1.0, QColor(230, 117, 107, 0));
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(nova);
        painter.drawEllipse(center, radius, radius);
        painter.restore();
    }

    const int margin = 24;
    const SongPosition position = songPosition(absoluteBeat_);
    const SongSection* section =
        model_ != nullptr && position.section < model_->sections().size()
        ? &model_->section(position.section)
        : nullptr;

    paintBankStrip(painter, margin + 3, 14);

    QFont micro(QStringLiteral("Bahnschrift"));
    micro.setPointSizeF(8.5);
    micro.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
    QFont sectionFont(QStringLiteral("Georgia"));
    sectionFont.setPointSizeF(18.0);
    painter.setFont(sectionFont);
    painter.setPen(QColor(233, 230, 220));
    painter.drawText(
        QRect(margin + 3, 42, width() / 3, 42),
        Qt::AlignLeft | Qt::AlignVCenter,
        section != nullptr ? sectionName(*section) : QStringLiteral("No song section"));

    const QPair<QString, QString> lyrics = lyricLines(position);
    lyricsHitRect_ = QRect(
        margin + 4,
        82,
        qMin(390, width() / 3),
        lyrics.first.isEmpty() && lyrics.second.isEmpty() ? 0 : 76);
    if (lyricsHitRect_.height() > 0) {
        QLinearGradient panel(lyricsHitRect_.left(), 0, lyricsHitRect_.right(), 0);
        panel.setColorAt(0.0, QColor(12, 17, 18, 220));
        panel.setColorAt(0.74, QColor(12, 17, 18, 80));
        panel.setColorAt(1.0, QColor(12, 17, 18, 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(panel);
        painter.drawRect(lyricsHitRect_);
        painter.fillRect(
            QRect(lyricsHitRect_.left(), lyricsHitRect_.top(), 2, lyricsHitRect_.height()),
            QColor(176, 139, 228));
        QFont lyricFont(QStringLiteral("Georgia"));
        lyricFont.setPointSizeF(16.0);
        painter.setFont(lyricFont);
        painter.setPen(QColor(233, 230, 220));
        painter.drawText(
            lyricsHitRect_.adjusted(14, 7, -8, -36),
            Qt::AlignLeft | Qt::AlignVCenter,
            QFontMetrics(lyricFont).elidedText(
                lyrics.first, Qt::ElideRight, lyricsHitRect_.width() - 28));
        lyricFont.setPointSizeF(14.0);
        painter.setFont(lyricFont);
        painter.setPen(QColor(181, 192, 193));
        painter.drawText(
            lyricsHitRect_.adjusted(14, 36, -8, -7),
            Qt::AlignLeft | Qt::AlignVCenter,
            QFontMetrics(lyricFont).elidedText(
                lyrics.second, Qt::ElideRight, lyricsHitRect_.width() - 28));
    }

    const int previewGap = 8;
    const int previewHeight = beatPreviewVisible_
        ? qBound(160, height() / 3, 260)
        : 0;
    const int previewTop = height() - margin - previewHeight;
    const int peerWidth = 112;
    const int looperWidth = width() >= 1100 ? 220 : 184;
    const int previewLeft = margin + peerWidth + 18;
    const int previewRight = width() - margin - looperWidth - 18;
    const int previewWidth = qMax(
        180,
        (previewRight - previewLeft - previewGap) / 2);
    const auto visual = chordVisualLayout(previewTop, true);
    paintGenerationActions(painter, 17, width() - margin,
        chordPreviewVisible_ ? visual.exclusion : QRect{});

    chordHitRect_ = {};
    chordRunwayRect_ = {};
    if (chordPreviewVisible_) {
    const double orbitRadius = visual.radius;
    const QPointF orbitCenter = visual.center;

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(102, 212, 207, 30), 18));
    painter.drawEllipse(orbitCenter, orbitRadius, orbitRadius);
    painter.setPen(QPen(QColor(80, 96, 100), 1));
    painter.drawEllipse(orbitCenter, orbitRadius + 3, orbitRadius + 3);
    painter.setPen(QPen(QColor(38, 52, 56), 1));
    painter.drawEllipse(orbitCenter, orbitRadius * 0.86, orbitRadius * 0.86);
    painter.drawEllipse(orbitCenter, orbitRadius * 0.68, orbitRadius * 0.68);

    for (int tick = 0; tick < 64; ++tick) {
        const double angle = static_cast<double>(tick) / 64.0 *
            6.283185307179586 - 1.5707963267948966;
        const double length = tick % 8 == 0 ? 8.0 : 4.0;
        const QPointF outer(
            orbitCenter.x() + std::cos(angle) * (orbitRadius + 3.0),
            orbitCenter.y() + std::sin(angle) * (orbitRadius + 3.0));
        const QPointF inner(
            orbitCenter.x() + std::cos(angle) * (orbitRadius + 3.0 - length),
            orbitCenter.y() + std::sin(angle) * (orbitRadius + 3.0 - length));
        painter.setPen(QPen(
            tick % 8 == 0 ? QColor(87, 104, 108) : QColor(52, 67, 70),
            1));
        painter.drawLine(inner, outer);
    }

    QPainterPath activity;
    for (int index = 0; index < history_.size(); ++index) {
        const double angle =
            static_cast<double>(index) / history_.size() * 6.283185307179586;
        const double energy = history_.at(index);
        const double flow =
            std::sin(
                angle * (2.0 + qMin(6, peers_.size())) +
                seconds * (0.7 + participantComplexity)) *
            participantComplexity * (0.018 + energy * 0.07);
        const double radius = orbitRadius * (0.78 + energy * 0.36 + flow);
        const QPointF point(
            orbitCenter.x() + std::cos(angle) * radius,
            orbitCenter.y() + std::sin(angle) * radius);
        if (index == 0) activity.moveTo(point);
        else activity.lineTo(point);
        const QPointF spokeStart(
            orbitCenter.x() + std::cos(angle) * orbitRadius * 0.79,
            orbitCenter.y() + std::sin(angle) * orbitRadius * 0.79);
        const QColor spokeColor =
            index % 3 == 0 ? QColor(112, 234, 215, 55 + static_cast<int>(energy * 150))
            : index % 3 == 1 ? QColor(176, 139, 228, 45 + static_cast<int>(energy * 135))
            : QColor(255, 125, 134, 40 + static_cast<int>(energy * 125));
        painter.setPen(QPen(spokeColor, energy > 0.6 ? 2.0 : 1.0));
        painter.drawLine(spokeStart, point);
    }
    activity.closeSubpath();
    painter.setPen(QPen(QColor(102, 212, 207, 150), 1.5));
    painter.drawPath(activity);

    const int sourceCount = qMin(10, peers_.size() + 1);
    for (int source = 0; source < sourceCount; ++source) {
        const double angle = static_cast<double>(source) /
            qMax(1, sourceCount) * 6.283185307179586 - 1.5707963267948966;
        const QPointF node(
            orbitCenter.x() + std::cos(angle) * (orbitRadius + 3.0),
            orbitCenter.y() + std::sin(angle) * (orbitRadius + 3.0));
        const QColor nodeColor =
            source == 0 ? QColor(232, 164, 74)
            : source % 4 == 1 ? QColor(102, 212, 207)
            : source % 4 == 2 ? QColor(160, 146, 218)
            : source % 4 == 3 ? QColor(223, 107, 97)
            : QColor(112, 212, 157);
        painter.setPen(QPen(QColor(235, 237, 230, 120), 1));
        painter.setBrush(nodeColor);
        painter.drawEllipse(node, source == 0 ? 4.5 : 3.5, source == 0 ? 4.5 : 3.5);
    }

    const int lensDiameter = qBound(184, static_cast<int>(orbitRadius * 1.27), 224);
    chordHitRect_ = QRect(
        static_cast<int>(orbitCenter.x() - lensDiameter / 2.0),
        static_cast<int>(orbitCenter.y() - lensDiameter / 2.0),
        lensDiameter,
        lensDiameter);
    const QString currentChord = chordAt(position);
    paintForeground(painter, ForegroundPart::Chord,
        foregroundKey(chordHitRect_.adjusted(-1, -1, 1, 1), liveBank_, beatsPerBar_, position.songBeat),
        [&](QPainter& painter) {
    QRadialGradient lens(
        QPointF(chordHitRect_.center().x() - 5, chordHitRect_.center().y() - 9),
        chordHitRect_.width() / 2.0);
    lens.setColorAt(0.0, QColor(32, 56, 59, 245));
    lens.setColorAt(0.48, QColor(17, 29, 31, 245));
    lens.setColorAt(1.0, QColor(7, 11, 12, 245));
    painter.setBrush(lens);
    painter.setPen(QPen(QColor(91, 107, 110), 1));
    painter.drawEllipse(chordHitRect_);
    painter.setPen(QPen(QColor(47, 59, 62, 118), 8));
    painter.drawEllipse(chordHitRect_.adjusted(8, 8, -8, -8));

    QFont lensLabel(QStringLiteral("Bahnschrift"));
    lensLabel.setPointSizeF(8.0);
    lensLabel.setLetterSpacing(QFont::AbsoluteSpacing, 1.4);
    painter.setFont(lensLabel);
    painter.setPen(QColor(102, 212, 207));
    painter.drawText(
        chordHitRect_.adjusted(0, 25, 0, 0),
        Qt::AlignHCenter | Qt::AlignTop,
        QFontMetrics(lensLabel).elidedText(QStringLiteral("CURRENT CHORD"),
            Qt::ElideRight, lensDiameter - 12));

    QFont chordFont(QStringLiteral("Georgia"));
    chordFont.setWeight(QFont::Normal);
    double chordPointSize = 58.0;
    const int maximumChordWidth = chordHitRect_.width() - 38;
    while (chordPointSize > 25.0) {
        chordFont.setPointSizeF(chordPointSize);
        if (QFontMetricsF(chordFont).horizontalAdvance(currentChord) <= maximumChordWidth) {
            break;
        }
        chordPointSize -= 2.0;
    }
    chordFont.setPointSizeF(chordPointSize);
    QPainterPath chordPath;
    const QRectF chordTextRect = chordHitRect_.adjusted(18, 58, -18, -64);
    const QFontMetricsF chordMetrics(chordFont);
    const double chordX = chordTextRect.center().x() -
        chordMetrics.horizontalAdvance(currentChord) / 2.0;
    const double chordY = chordTextRect.center().y() +
        (chordMetrics.ascent() - chordMetrics.descent()) / 2.0;
    chordPath.addText(QPointF(chordX, chordY), chordFont, currentChord);
    QLinearGradient chordGradient(chordTextRect.left(), 0, chordTextRect.right(), 0);
    chordGradient.setColorAt(0.0, QColor(112, 234, 215));
    chordGradient.setColorAt(0.48, QColor(176, 139, 228));
    chordGradient.setColorAt(0.76, QColor(255, 125, 134));
    chordGradient.setColorAt(1.0, QColor(201, 47, 88));
    painter.setPen(Qt::NoPen);
    painter.setBrush(chordGradient);
    painter.drawPath(chordPath);

    const quint64 totalBars = position.totalBeats > 0
        ? barIndex(position.totalBeats - 1) + 1
        : 1;
    const quint64 currentBar = position.totalBeats > 0
        ? barIndex(position.songBeat) + 1
        : 1;
    QFont positionFont(QStringLiteral("Bahnschrift"));
    positionFont.setPointSizeF(9.0);
    positionFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
    painter.setFont(positionFont);
    painter.setPen(QColor(174, 184, 183));
    painter.drawText(
        chordHitRect_.adjusted(0, 0, 0, -39),
        Qt::AlignHCenter | Qt::AlignBottom,
        QStringLiteral("BAR %1 / %2").arg(currentBar).arg(totalBars));

    const int activeBeat = position.totalBeats > 0
        ? static_cast<int>(beatInBar(position.sectionBeat))
        : 0;
    const int dotGap = 13;
    const int dotStart =
        chordHitRect_.center().x() - ((beatsPerBar_ - 1) * dotGap) / 2;
    for (int beat = 0; beat < beatsPerBar_; ++beat) {
        const QPoint center(dotStart + beat * dotGap, chordHitRect_.bottom() - 25);
        painter.setPen(QPen(
            beat == activeBeat ? QColor(255, 214, 142) : QColor(92, 105, 108),
            1));
        painter.setBrush(
            beat == activeBeat ? QColor(255, 214, 142) : QColor(17, 23, 25));
        painter.drawEllipse(center, 3, 3);
    }

    });
    paintChordProgress(painter, position);

    constexpr int runwayHeight = 60;
    const bool sideRunway = chordHitRect_.bottom() + 17 + runwayHeight + 8 > previewTop;
    const int runwayLeft = sideRunway ? chordHitRect_.right() + 18
        : static_cast<int>(orbitCenter.x()) - qMin(500, qMax(390, width() / 2)) / 2;
    const int runwayWidth = sideRunway ? qMax(0, qMin(500, width() - margin - runwayLeft))
        : qMin(500, qMax(390, width() / 2));
    const int runwayTop = sideRunway
        ? qMax(static_cast<int>(orbitCenter.y()) - runwayHeight / 2,
            wavGenerationStatusRect_.isEmpty() ? 0 : wavGenerationStatusRect_.bottom() + 8)
        : chordHitRect_.bottom() + 17;
    chordRunwayRect_ = QRect(
        runwayLeft,
        runwayTop,
        runwayWidth,
        runwayHeight);
    paintForeground(painter, ForegroundPart::Runway,
        foregroundKey(chordRunwayRect_.adjusted(-1, -1, 1, 1), liveBank_, beatsPerBar_, position.songBeat),
        [&](QPainter& painter) {
    const QVector<QPair<QString, QString>> upcoming = upcomingChords(position);
    QVector<QPair<QString, QString>> chordCells;
    chordCells.push_back({
        currentChord,
        QStringLiteral("%1.%2")
            .arg(barIndex(position.songBeat) + 1)
            .arg(beatInBar(position.songBeat) + 1)});
    for (int index = 0; index < 3; ++index) {
        chordCells.push_back(
            index < upcoming.size()
                ? upcoming.at(index)
                : QPair<QString, QString>{QStringLiteral("—"), QString{}});
    }
    const int chordCellWidth = chordRunwayRect_.width() / 4;
    for (int index = 0; index < 4; ++index) {
        const QRect cell(
            chordRunwayRect_.left() + index * chordCellWidth,
            chordRunwayRect_.top(),
            chordCellWidth - 6,
            chordRunwayRect_.height());
        painter.setPen(QPen(
            index == 0 ? QColor(140, 102, 127) : QColor(76, 91, 95, 160),
            1));
        painter.setBrush(
            index == 0 ? QColor(22, 18, 23, 224) : QColor(8, 12, 13, 214));
        painter.drawRoundedRect(cell, 3, 3);
        painter.setFont(micro);
        painter.setPen(QColor(156, 169, 171));
        painter.drawText(
            cell.adjusted(10, 5, -8, 0),
            Qt::AlignLeft | Qt::AlignTop,
            index == 0 ? QStringLiteral("NOW")
                : index == 1 ? QStringLiteral("NEXT") : QStringLiteral("THEN"));
        painter.setPen(QColor(108, 120, 122));
        painter.drawText(
            cell.adjusted(0, 5, -8, 0),
            Qt::AlignRight | Qt::AlignTop,
            chordCells.at(index).second);
        QFont runwayFont(QStringLiteral("Georgia"));
        double runwaySize = index == 0 ? 20.0 : 18.0;
        while (runwaySize > 11.0) {
            runwayFont.setPointSizeF(runwaySize);
            if (QFontMetricsF(runwayFont).horizontalAdvance(chordCells.at(index).first) <
                cell.width() - 18) {
                break;
            }
            runwaySize -= 1.0;
        }
        painter.setFont(runwayFont);
        painter.setPen(index == 0 ? QColor(184, 255, 248) : QColor(233, 230, 220));
        painter.drawText(
            cell.adjusted(9, 19, -8, -4),
            Qt::AlignLeft | Qt::AlignVCenter,
            chordCells.at(index).first);
    }
    });

    }

    const int visiblePeople = qMin(10, peers_.size()) + 1;
    const int railHeight = visiblePeople * 29;
    peerRailRect_ = QRect(
        margin,
        previewTop + previewHeight - railHeight,
        peerWidth,
        railHeight);
    webcamHitRect_ = QRect(peerRailRect_.left(),peerRailRect_.top()-35,peerRailRect_.width(),29);
    jamRecordingHitRect_ = webcamHitRect_.translated(0,-35);
    paintJamRecordingButton(painter, jamRecordingHitRect_);
    paintWebcamButton(painter,webcamHitRect_);
    paintVerticalPeerRail(painter, peerRailRect_);

    currentBeatHitRect_ = beatPreviewVisible_
        ? QRect(previewLeft, previewTop, previewWidth, previewHeight)
        : QRect{};
    nextBeatHitRect_ = beatPreviewVisible_
        ? QRect(
            previewLeft + previewWidth + previewGap,
            previewTop,
            previewWidth,
            previewHeight)
        : QRect{};
    looperHitRect_ = QRect(
        width() - margin - looperWidth,
        height() - margin - 118,
        looperWidth,
        118);
    if (tuner_.enabled) {
        tunerHitRect_ = QRect(
            looperHitRect_.left(),
            looperHitRect_.top() - 10 - looperHitRect_.height(),
            looperHitRect_.width(),
            looperHitRect_.height());
        tunerEnableHitRect_ = {};
    } else {
        tunerHitRect_ = {};
        const int enableWidth = qMin(150, looperHitRect_.width());
        tunerEnableHitRect_ = QRect(
            looperHitRect_.right() - enableWidth + 1,
            looperHitRect_.top() - 34,
            enableWidth,
            24);
    }
    const quint64 currentBarStart =
        position.totalBeats > 0
        ? position.songBeat -
            beatInBar(position.songBeat)
        : 0;
    const quint64 beatsToNextBar = position.totalBeats > 0
        ? static_cast<quint64>(beatsPerBar_) -
            beatInBar(position.songBeat)
        : static_cast<quint64>(beatsPerBar_);
    const bool nextBarUsesPendingBank = pendingBank_ >= 0 &&
        pendingBankBeatsRemaining_ > 0 &&
        pendingBankBeatsRemaining_ <= beatsToNextBar;
    if (beatPreviewVisible_) {
        paintBeatPreview(
            painter, currentBeatHitRect_, liveBank_, beatsPerBar_, currentBarStart, true);
        paintBeatPreview(
            painter,
            nextBeatHitRect_,
            nextBarUsesPendingBank ? pendingBank_ : liveBank_,
            nextBarUsesPendingBank ? pendingBankBeatsPerBar_ :
                meterMap_ && position.totalBeats ? meterMap_->atBeat(static_cast<int>(
                    (currentBarStart + beatsPerBar_) % position.totalBeats)).pattern.beats_per_bar : beatsPerBar_,
            nextBarUsesPendingBank ? 0 : position.totalBeats > 0
                ? (currentBarStart + static_cast<quint64>(beatsPerBar_)) %
                    position.totalBeats
                : 0,
            false);
    }
    paintLooperLaunch(painter, looperHitRect_);
    if (tuner_.enabled) {
        paintTuner(painter, tunerHitRect_, false);
    } else {
        tunerOffHitRect_ = {};
        painter.setPen(QPen(QColor(100, 121, 125, 205), 1));
        painter.setBrush(QColor(7, 11, 12, 225));
        painter.drawRoundedRect(tunerEnableHitRect_, 12, 12);
        QFont enableFont(QStringLiteral("Bahnschrift"));
        enableFont.setPointSizeF(7.5);
        enableFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.7);
        painter.setFont(enableFont);
        painter.setPen(QColor(184, 255, 248));
        painter.drawText(
            tunerEnableHitRect_,
            Qt::AlignCenter,
            QStringLiteral("TUNER \u00b7 ENABLE"));
    }

    painter.setPen(QPen(QColor(77, 91, 95), 1));
    painter.setBrush(QColor(23, 32, 35));
    const QVector<QPoint> screws{
        QPoint(11, 11), QPoint(width() - 11, 11),
        QPoint(11, height() - 11), QPoint(width() - 11, height() - 11)};
    for (const QPoint& screw : screws) {
        painter.drawEllipse(screw, 4, 4);
        painter.drawLine(screw + QPoint(-2, 1), screw + QPoint(2, -1));
    }

    if (tunerExpanded_ && tuner_.enabled) {
        painter.fillRect(rect(), QColor(1, 3, 5, 150));
        QSize overlaySize = currentBeatHitRect_.size();
        overlaySize.setWidth(qBound(360, overlaySize.width(), width() - 96));
        overlaySize.setHeight(qBound(210, overlaySize.height(), height() - 96));
        tunerOverlayRect_ = QRect(QPoint(0, 0), overlaySize);
        tunerOverlayRect_.moveCenter(rect().center());
        paintTuner(painter, tunerOverlayRect_, true);
        tunerOverlayCloseHitRect_ = QRect(
            tunerOverlayRect_.right() - 34,
            tunerOverlayRect_.top() + 10,
            24,
            24);
        painter.setPen(QPen(QColor(164, 181, 184), 1.5));
        painter.drawLine(
            tunerOverlayCloseHitRect_.topLeft() + QPoint(7, 7),
            tunerOverlayCloseHitRect_.bottomRight() - QPoint(6, 6));
        painter.drawLine(
            tunerOverlayCloseHitRect_.topRight() + QPoint(-7, 7),
            tunerOverlayCloseHitRect_.bottomLeft() + QPoint(6, -6));
    } else {
        tunerOverlayRect_ = {};
        tunerOverlayCloseHitRect_ = {};
        tunerOverlayOffHitRect_ = {};
    }

    const qint64 elapsed = paintClock.nsecsElapsed();
    ++renderedFrames_;
    renderTotalNanoseconds_ += elapsed;
    renderMaximumNanoseconds_ = qMax(renderMaximumNanoseconds_, elapsed);
    const qint64 windowMs = renderWindow_.elapsed();
    if (windowMs >= 1000) {
        const double fps = static_cast<double>(renderedFrames_) * 1000.0 /
            static_cast<double>(qMax<qint64>(1, windowMs));
        const double averageMs = static_cast<double>(renderTotalNanoseconds_) /
            static_cast<double>(qMax(1, renderedFrames_)) / 1000000.0;
        const double maximumMs =
            static_cast<double>(renderMaximumNanoseconds_) / 1000000.0;
        const double cacheMiB = static_cast<double>(backgroundCacheBytes_) /
            (1024.0 * 1024.0);
        const double buildMs = static_cast<double>(backgroundBuildNanoseconds_) /
            1000000.0;
        rendererStats_ = QStringLiteral(
            "Visualizer: %1 paint events/s | paint avg %2 ms | max %3 ms | "
            "background authored 3840x2160 + live 960x540 + composite %4 MiB build %5 ms | "
            "startup layers async + reveal 5 s | current beat label snaps | regional foreground %6 fps | "
            "full background <=8 fps | resize layer regen off | "
            "%7"
            "background audio/beat response off | nova stochastic 5.2 s soft")
            .arg(fps, 0, 'f', 1)
            .arg(averageMs, 0, 'f', 2)
            .arg(maximumMs, 0, 'f', 2)
            .arg(cacheMiB, 0, 'f', 1)
            .arg(buildMs, 0, 'f', 1)
            .arg(1000.0 / animationTimer_.interval(), 0, 'f', 1)
            .arg(kBackgroundMotionEnabled ? QStringLiteral("morph 24 s | parallax 56 px | ")
                                          : QStringLiteral("nebula motion frozen | "));
        renderWindow_.restart();
        renderedFrames_ = 0;
        renderTotalNanoseconds_ = 0;
        renderMaximumNanoseconds_ = 0;
    }
}

void PerformanceHomeWidget::paintEvent(QPaintEvent*)
{
    ++paintEvents_;
    if (width() >= 900) {
        paintHtmlStage();
        return;
    }
    QElapsedTimer paintClock;
    paintClock.start();
    if (spaceCache_.isNull()) {
        rebuildBackground();
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor(4, 5, 13));

    const double seconds = static_cast<double>(animationClock_.elapsed()) / 1000.0;
    const double participantComplexity =
        qBound(0.0, static_cast<double>(peers_.size()) / 8.0, 1.0);
    paintNebulaFields(painter, seconds, participantComplexity);

    if (novaStartMs_ >= 0) {
        const double age = qBound(
            0.0,
            static_cast<double>(animationClock_.elapsed() - novaStartMs_) /
                static_cast<double>(kNovaLifetimeMs),
            1.0);
        const double alpha = smoothStep(0.0, 0.24, age) *
            (1.0 - smoothStep(0.58, 1.0, age));
        const QPointF center(novaPosition_.x() * width(), novaPosition_.y() * height());
        const double radius = 50.0 + 55.0 * age;
        QRadialGradient nova(center, radius);
        nova.setColorAt(0.0, QColor(255, 245, 221, static_cast<int>(125 * alpha)));
        nova.setColorAt(0.16, QColor(230, 117, 107, static_cast<int>(62 * alpha)));
        nova.setColorAt(0.52, QColor(164, 111, 218, static_cast<int>(18 * alpha)));
        nova.setColorAt(1.0, QColor(230, 117, 107, 0));
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(nova);
        painter.drawEllipse(center, radius, radius);
        painter.restore();
    }

    const int margin = 24;
    const SongPosition position = songPosition(absoluteBeat_);
    const SongSection* section =
        model_ != nullptr && position.section < model_->sections().size()
        ? &model_->section(position.section)
        : nullptr;

    paintBankStrip(painter, margin, 14);

    painter.setPen(QColor(205, 198, 213));
    QFont microFont = font();
    microFont.setPointSizeF(qMax(9.5, font().pointSizeF() - 0.5));
    painter.setFont(microFont);
    painter.drawText(
        QRect(margin, 42, width() / 3, 24),
        Qt::AlignLeft | Qt::AlignVCenter,
        section != nullptr ? sectionName(*section) : QStringLiteral("No song section"));

    const QPair<QString, QString> lyrics = lyricLines(position);
    lyricsHitRect_ = QRect(margin, 70, width() / 3, lyrics.first.isEmpty() && lyrics.second.isEmpty() ? 0 : 66);
    if (lyricsHitRect_.height() > 0) {
        painter.setPen(theme::textStrong);
        QFont lyricFont = font();
        lyricFont.setPointSizeF(font().pointSizeF() + 2.0);
        lyricFont.setWeight(QFont::DemiBold);
        painter.setFont(lyricFont);
        painter.drawText(
            lyricsHitRect_.adjusted(0, 0, 0, -28),
            Qt::AlignLeft | Qt::AlignVCenter,
            lyrics.first);
        painter.setPen(QColor(196, 188, 205));
        lyricFont.setPointSizeF(font().pointSizeF() + 0.5);
        lyricFont.setWeight(QFont::Normal);
        painter.setFont(lyricFont);
        painter.drawText(
            lyricsHitRect_.adjusted(0, 30, 0, 0),
            Qt::AlignLeft | Qt::AlignVCenter,
            lyrics.second);
    }

    const int previewGap = 14;
    const int previewHeight = beatPreviewVisible_
        ? qBound(150, height() / 3, 320)
        : 0;
    const int previewTop = height() - margin - previewHeight;
    const int previewWidth = (width() - margin * 2 - previewGap) / 2;
    const auto visual = chordVisualLayout(previewTop, false);
    paintGenerationActions(painter, 18, width() - margin,
        chordPreviewVisible_ ? visual.exclusion : QRect{});
    chordHitRect_ = {};
    chordRunwayRect_ = {};
    if (chordPreviewVisible_) {
    const QPointF orbitCenter = visual.center;
    const double orbitRadius = visual.radius;
    painter.setPen(QPen(QColor(203, 176, 220, 55), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(orbitCenter, orbitRadius * 1.18, orbitRadius * 1.18);
    painter.drawEllipse(orbitCenter, orbitRadius * 0.92, orbitRadius * 0.92);
    painter.drawEllipse(orbitCenter, orbitRadius * 0.68, orbitRadius * 0.68);
    QPainterPath activity;
    for (int index = 0; index < history_.size(); ++index) {
        const double angle =
            static_cast<double>(index) / history_.size() * 6.283185307179586;
        const double energy = history_.at(index);
        const double flow =
            std::sin(
                angle * (2.0 + qMin(6, peers_.size())) +
                seconds * (0.7 + participantComplexity)) *
            participantComplexity * (0.015 + energy * 0.055);
        const double radius =
            orbitRadius * (0.92 + energy * 0.30 + flow);
        const QPointF point(
            orbitCenter.x() + std::cos(angle) * radius,
            orbitCenter.y() + std::sin(angle) * radius);
        if (index == 0) {
            activity.moveTo(point);
        } else {
            activity.lineTo(point);
        }
    }
    activity.closeSubpath();
    painter.setPen(QPen(QColor(91, 214, 208, 180), 2));
    painter.drawPath(activity);

    chordHitRect_ = QRect(
        static_cast<int>(orbitCenter.x() - orbitRadius * 0.62),
        static_cast<int>(orbitCenter.y() - orbitRadius * 0.62),
        static_cast<int>(orbitRadius * 1.24),
        static_cast<int>(orbitRadius * 1.24));
    paintForeground(painter, ForegroundPart::Chord,
        foregroundKey(chordHitRect_.adjusted(-1, -1, 1, 1), liveBank_, beatsPerBar_, position.songBeat),
        [&](QPainter& painter) {
    QRadialGradient lens(chordHitRect_.center(), chordHitRect_.width() / 2.0);
    lens.setColorAt(0.0, QColor(36, 21, 47, 230));
    lens.setColorAt(0.72, QColor(18, 14, 34, 230));
    lens.setColorAt(1.0, QColor(8, 9, 20, 210));
    painter.setBrush(lens);
    painter.setPen(QPen(gold(), 2));
    painter.drawEllipse(chordHitRect_);
    painter.setPen(QColor(213, 204, 218));
    painter.setFont(microFont);
    painter.drawText(
        chordHitRect_.adjusted(0, 14, 0, 0),
        Qt::AlignHCenter | Qt::AlignTop,
        QStringLiteral("CURRENT CHORD"));
    QFont chordFont = font();
    chordFont.setPointSizeF(qMax(28.0, orbitRadius * 0.28));
    chordFont.setWeight(QFont::Bold);
    painter.setFont(chordFont);
    painter.setPen(QColor(247, 237, 224));
    painter.drawText(chordHitRect_, Qt::AlignCenter, chordAt(position));
    painter.setFont(microFont);
    painter.setPen(gold());
    painter.drawText(
        chordHitRect_.adjusted(0, 0, 0, -14),
        Qt::AlignHCenter | Qt::AlignBottom,
        position.totalBeats > 0
            ? QStringLiteral("%1.%2")
                .arg(barIndex(position.songBeat) + 1)
                .arg(beatInBar(position.songBeat) + 1)
            : QStringLiteral("1.1"));

    });
    const int runwayWidth = qMin(430, width() / 3);
    chordRunwayRect_ = QRect(
        static_cast<int>(orbitCenter.x() + orbitRadius * 0.86),
        static_cast<int>(orbitCenter.y() - 46),
        runwayWidth,
        92);
    paintForeground(painter, ForegroundPart::Runway,
        foregroundKey(chordRunwayRect_.adjusted(-1, -1, 1, 1), liveBank_, beatsPerBar_, position.songBeat),
        [&](QPainter& painter) {
    const QVector<QPair<QString, QString>> upcoming = upcomingChords(position);
    const int chordCellWidth = chordRunwayRect_.width() / 3;
    for (int index = 0; index < 3; ++index) {
        const QRect cell(
            chordRunwayRect_.left() + index * chordCellWidth,
            chordRunwayRect_.top(),
            chordCellWidth - 8,
            chordRunwayRect_.height());
        painter.setPen(QPen(QColor(129, 99, 151, 150), 1));
        painter.setBrush(QColor(13, 12, 28, 190));
        painter.drawRoundedRect(cell, 8, 8);
        painter.setPen(QColor(190, 181, 199));
        painter.setFont(microFont);
        painter.drawText(
            cell.adjusted(0, 8, 0, 0),
            Qt::AlignHCenter | Qt::AlignTop,
            index == 0 ? QStringLiteral("NEXT") : QStringLiteral("THEN"));
        QFont nextFont = font();
        nextFont.setPointSizeF(font().pointSizeF() + 4.0);
        nextFont.setWeight(QFont::DemiBold);
        painter.setFont(nextFont);
        painter.setPen(QColor(235, 226, 234));
        painter.drawText(
            cell.adjusted(0, 18, 0, -14),
            Qt::AlignCenter,
            index < upcoming.size() ? upcoming.at(index).first : QStringLiteral("—"));
        painter.setFont(microFont);
        painter.setPen(QColor(187, 149, 200));
        painter.drawText(
            cell.adjusted(0, 0, 0, -7),
            Qt::AlignHCenter | Qt::AlignBottom,
            index < upcoming.size() ? upcoming.at(index).second : QString{});
    }
    });

    }

    jamRecordingHitRect_ = QRect(margin, 118, 132, 48);
    paintJamRecordingButton(painter, jamRecordingHitRect_);
    webcamHitRect_=QRect(margin,jamRecordingHitRect_.bottom()+8,132,29);
    paintWebcamButton(painter,webcamHitRect_);
    peerRailRect_ = QRect(jamRecordingHitRect_.right() + 8, 118,
        qMax(0, qMin(width() - margin - jamRecordingHitRect_.right() - 8, 1080)), 48);
    if (peerRailRect_.intersects(chordHitRect_)) {
        peerRailRect_ = QRect(margin, webcamHitRect_.bottom() + 8, 132,
            qMax(40, height() - margin - webcamHitRect_.bottom() - 8));
        paintVerticalPeerRail(painter, peerRailRect_);
    } else {
        paintPeerRail(painter, peerRailRect_);
    }

    currentBeatHitRect_ = beatPreviewVisible_
        ? QRect(margin, previewTop, previewWidth, previewHeight)
        : QRect{};
    nextBeatHitRect_ = beatPreviewVisible_
        ? QRect(
            margin + previewWidth + previewGap,
            previewTop,
            previewWidth,
            previewHeight)
        : QRect{};
    const quint64 currentBarStart =
        position.totalBeats > 0
        ? position.songBeat -
            beatInBar(position.songBeat)
        : 0;
    const quint64 beatsToNextBar = position.totalBeats > 0
        ? static_cast<quint64>(beatsPerBar_) -
            beatInBar(position.songBeat)
        : static_cast<quint64>(beatsPerBar_);
    const bool nextBarUsesPendingBank = pendingBank_ >= 0 &&
        pendingBankBeatsRemaining_ > 0 &&
        pendingBankBeatsRemaining_ <= beatsToNextBar;
    if (beatPreviewVisible_) {
        paintBeatPreview(
            painter, currentBeatHitRect_, liveBank_, beatsPerBar_, currentBarStart, true);
        paintBeatPreview(
            painter,
            nextBeatHitRect_,
            nextBarUsesPendingBank ? pendingBank_ : liveBank_,
            nextBarUsesPendingBank ? pendingBankBeatsPerBar_ :
                meterMap_ && position.totalBeats ? meterMap_->atBeat(static_cast<int>(
                    (currentBarStart + beatsPerBar_) % position.totalBeats)).pattern.beats_per_bar : beatsPerBar_,
            nextBarUsesPendingBank ? 0 : position.totalBeats > 0
                ? (currentBarStart + static_cast<quint64>(beatsPerBar_)) %
                    position.totalBeats
                : 0,
            false);
    }

    const qint64 elapsed = paintClock.nsecsElapsed();
    ++renderedFrames_;
    renderTotalNanoseconds_ += elapsed;
    renderMaximumNanoseconds_ = qMax(renderMaximumNanoseconds_, elapsed);
    const qint64 windowMs = renderWindow_.elapsed();
    if (windowMs >= 1000) {
        const double fps = static_cast<double>(renderedFrames_) * 1000.0 /
            static_cast<double>(qMax<qint64>(1, windowMs));
        const double averageMs = static_cast<double>(renderTotalNanoseconds_) /
            static_cast<double>(qMax(1, renderedFrames_)) / 1000000.0;
        const double maximumMs =
            static_cast<double>(renderMaximumNanoseconds_) / 1000000.0;
        const double cacheMiB = static_cast<double>(backgroundCacheBytes_) /
            (1024.0 * 1024.0);
        const double buildMs = static_cast<double>(backgroundBuildNanoseconds_) /
            1000000.0;
        rendererStats_ = QStringLiteral(
            "Visualizer: %1 paint events/s | paint avg %2 ms | max %3 ms | "
            "background authored 3840x2160 + live 960x540 + composite %4 MiB build %5 ms | "
            "startup layers async + reveal 5 s | current beat label snaps | regional foreground %6 fps | "
            "full background <=8 fps | resize layer regen off | "
            "%7"
            "background audio/beat response off | nova stochastic 5.2 s soft")
            .arg(fps, 0, 'f', 1)
            .arg(averageMs, 0, 'f', 2)
            .arg(maximumMs, 0, 'f', 2)
            .arg(cacheMiB, 0, 'f', 1)
            .arg(buildMs, 0, 'f', 1)
            .arg(1000.0 / animationTimer_.interval(), 0, 'f', 1)
            .arg(kBackgroundMotionEnabled ? QStringLiteral("morph 24 s | parallax 56 px | ")
                                          : QStringLiteral("nebula motion frozen | "));
        renderWindow_.restart();
        renderedFrames_ = 0;
        renderTotalNanoseconds_ = 0;
        renderMaximumNanoseconds_ = 0;
    }
}

void PerformanceHomeWidget::paintBeatPreview(
    QPainter& painter,
    const QRect& bounds,
    int bankIndex,
    int previewBeatsPerBar,
    quint64 barStart,
    bool current)
{
    const int meter = qMax(1, previewBeatsPerBar);
    const QRect layerBounds = (current
        ? bounds.united(QRect(bounds.left() + 12, bounds.top() - 24, 226, 27))
        : bounds).adjusted(-2, -2, 2, 2);
    paintForeground(painter, current ? ForegroundPart::CurrentBar : ForegroundPart::NextBar,
        foregroundKey(layerBounds, bankIndex, meter, barStart,
            current && running_ ? static_cast<int>(beatInBar(absoluteBeat_)) : -1),
        [&](QPainter& layer) { drawBeatPreview(layer, bounds, bankIndex, meter, barStart, current); });
}

void PerformanceHomeWidget::drawBeatPreview(QPainter& painter, const QRect& bounds,
    int bankIndex, int previewBeatsPerBar, quint64 barStart, bool current)
{
    previewBeatsPerBar = qMax(1, previewBeatsPerBar);
    painter.setPen(QPen(current ? gold() : QColor(135, 91, 164), 1));
    painter.setBrush(QColor(9, 10, 23, 215));
    painter.drawRoundedRect(bounds, 9, 9);
    QFont heading = font();
    heading.setWeight(QFont::DemiBold);
    painter.setFont(heading);
    painter.setPen(current ? QColor(236, 205, 147) : QColor(208, 181, 220));
    painter.drawText(
        bounds.adjusted(12, 7, -12, 0),
        Qt::AlignLeft | Qt::AlignTop,
        current ? QStringLiteral("CURRENT BAR") : QStringLiteral("NEXT BAR"));
    const int headerHeight = 35;
    const QStringList laneNames = BeatGridModel::beatVisualLaneNames();
    const QStringList storedLaneNames = BeatGridModel::beatLaneNames();
    const int laneCount = laneNames.size();
    QVector<int> laneIndices;
    laneIndices.reserve(laneCount);
    for (const QString& laneName : laneNames) {
        laneIndices.push_back(storedLaneNames.indexOf(laneName));
    }
    QFont laneFont = font();
    laneFont.setPointSizeF(qMax(8.0, font().pointSizeF() - 1.0));
    const QFontMetricsF laneMetrics(laneFont);
    int laneLabelWidth = 0;
    for (const QString& laneName : laneNames) {
        laneLabelWidth = qMax(
            laneLabelWidth,
            static_cast<int>(std::ceil(laneMetrics.horizontalAdvance(laneName))));
    }
    laneLabelWidth = qMax(52, laneLabelWidth + 3);
    const QRect grid = bounds.adjusted(laneLabelWidth + 18, headerHeight, -10, -10);
    const int laneHeight = qMax(12, grid.height() / laneCount);
    const int uniformIconSize = qBound(
        5,
        qMin(
            laneHeight - 4,
            grid.width() / qMax(1, previewBeatsPerBar * 8) - 3),
        24);
    if (current) {
        QFont legendFont(QStringLiteral("Bahnschrift"));
        legendFont.setPointSizeF(9.5);
        painter.setFont(legendFont);
        const QRect legendRect(
            bounds.left() + 12,
            bounds.top() - 24,
            226,
            27);
        painter.setPen(QPen(gold(), 1));
        painter.setBrush(QColor(9, 10, 23, 238));
        painter.drawRoundedRect(legendRect, 4, 4);
        const QStringList legendLabels{
            QStringLiteral("Hit"),
            QStringLiteral("Accent"),
            QStringLiteral("Ghost")};
        const QVector<QColor> legendColors{
            QColor(232, 92, 101),
            QColor(86, 164, 244),
            QColor(164, 111, 218)};
        const QVector<int> legendOffsets{10, 66, 150};
        for (int item = 0; item < legendLabels.size(); ++item) {
            const int legendX = legendRect.left() + legendOffsets.at(item);
            const QRect symbol(legendX, legendRect.center().y() - 4, 9, 9);
            painter.setPen(Qt::NoPen);
            painter.setBrush(legendColors.at(item));
            if (item == 2) {
                painter.drawEllipse(symbol);
            } else {
                painter.drawRect(symbol);
            }
            painter.setPen(QColor(196, 192, 195));
            painter.drawText(
                QRect(
                    symbol.right() + 4,
                    legendRect.top() + 1,
                    item == 1 ? 57 : 47,
                    legendRect.height() - 2),
                Qt::AlignLeft | Qt::AlignVCenter,
                legendLabels.at(item));
        }
    }
    painter.setFont(laneFont);
    for (int lane = 0; lane < laneCount; ++lane) {
        painter.setPen(QColor(190, 181, 198));
        painter.drawText(
            QRect(
                bounds.left() + 8,
                grid.top() + lane * laneHeight,
                laneLabelWidth,
                laneHeight),
            Qt::AlignRight | Qt::AlignVCenter,
            laneNames.at(lane));
    }
    for (int beat = 0; beat < previewBeatsPerBar; ++beat) {
        const int left = grid.left() + beat * grid.width() / previewBeatsPerBar;
        const int right = grid.left() + (beat + 1) * grid.width() / previewBeatsPerBar;
        const SongPosition beatPosition = songPositionForBankBeat(
            bankIndex, barStart + static_cast<quint64>(beat));
        const BeatPattern* pattern = nullptr;
        if (model_ != nullptr && beatPosition.totalBeats > 0) {
            pattern = &model_->section(beatPosition.section)
                .beatPatterns[beatPosition.sectionBeat];
        }
        const bool activeBeat = current && running_ &&
            beat == static_cast<int>(
                beatInBar(absoluteBeat_));
        const QRect beatNumberRect(left, bounds.top() + 6, right - left, 24);
        QFont beatNumberFont = laneFont;
        beatNumberFont.setWeight(activeBeat ? QFont::DemiBold : QFont::Normal);
        painter.setFont(beatNumberFont);
        if (activeBeat) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(226, 172, 83, 28));
            painter.drawRoundedRect(beatNumberRect.adjusted(5, 1, -5, -1), 4, 4);
        }
        painter.setPen(activeBeat ? QColor(255, 214, 142) : QColor(151, 136, 165));
        painter.drawText(
            beatNumberRect,
            Qt::AlignCenter,
            QStringLiteral("%1.%2")
                .arg(bankIndex == liveBank_ ? barIndex(barStart) + 1 :
                    barStart / static_cast<quint64>(previewBeatsPerBar) + 1)
                .arg(beat + 1));
        if (activeBeat) {
            const int underlineWidth = qMin(34, qMax(12, beatNumberRect.width() - 18));
            painter.setPen(QPen(gold(), 2, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(
                beatNumberRect.center().x() - underlineWidth / 2,
                beatNumberRect.bottom(),
                beatNumberRect.center().x() + underlineWidth / 2,
                beatNumberRect.bottom());
        }
        painter.setPen(QColor(91, 76, 108, 150));
        painter.drawLine(left, grid.top(), left, grid.bottom());
        if (pattern == nullptr) {
            continue;
        }
        const int division = qMax(1, pattern->division);
        for (int lane = 0; lane < laneCount; ++lane) {
            if (laneIndices.at(lane) < 0) continue;
            const QString hits = normalizedHits(
                pattern->lanes.value(laneIndices.at(lane)),
                division);
            const int cellWidth = qMax(1, right - left);
            for (int step = 0; step < division; ++step) {
                const int x =
                    left + (step * cellWidth + cellWidth / 2) / division;
                const int y = grid.top() + lane * laneHeight + laneHeight / 2;
                const QChar state = hits.at(step);
                const bool hit = state != QLatin1Char('.');
                const QColor color =
                    state == QLatin1Char('a') ? QColor(86, 164, 244)
                    : state == QLatin1Char('g') ? QColor(164, 111, 218)
                    : QColor(232, 92, 101);
                painter.setPen(QPen(hit ? color : QColor(80, 70, 93), 1));
                painter.setBrush(hit ? color : QColor(18, 17, 31));
                const QRect icon(
                    x - uniformIconSize / 2,
                    y - uniformIconSize / 2,
                    uniformIconSize,
                    uniformIconSize);
                if (state == QLatin1Char('g')) {
                    painter.drawEllipse(icon);
                } else {
                    painter.drawRoundedRect(icon, 2, 2);
                }
            }
        }
    }
}

PerformanceHomeWidget::ChordVisualLayout PerformanceHomeWidget::chordVisualLayout(
    int previewTop, bool wide) const
{
    // The core chord display scales with width, never with the action rows,
    // generation indicator, or a short window's height.
    const double radius = wide ? qBound(128.0, width() * 0.16, 175.0)
                               : qBound(150.0, width() * 0.16, 170.0);
    const double outerRadius = wide ? radius + 14.0 : radius * 1.18 + 8.0;
    const double preferredY = wide
        ? qMin(static_cast<double>(previewTop - 210), height() * 0.40)
        : (170.0 + static_cast<double>(previewTop)) / 2.0;
    const double halfCore = wide ? qBound(184, static_cast<int>(radius * 1.27), 224) / 2.0
                                 : radius * 0.62;
    const double latestCenter = qMax(halfCore + 60.0, previewTop - halfCore - 8.0);
    const QPointF center(width() * 0.50, qMin(latestCenter, qMax(outerRadius + 12.0, preferredY)));
    return {center, radius, QRectF(center.x() - outerRadius, center.y() - outerRadius,
        outerRadius * 2, outerRadius * 2).toAlignedRect()};
}

void PerformanceHomeWidget::paintGenerationActions(
    QPainter& painter,
    int top,
    int right,
    const QRect& chordExclusion)
{
    constexpr int gap = 8;
    static const QVector<jam2::gui::ActionTileSpec> actions{
        {QStringLiteral("GENERATE NEW IDEA"), 154},
        {QStringLiteral("CONTINUE IDEA"), 124},
        {QStringLiteral("CLEAR IDEA"), 96},
        {QStringLiteral("GENERATE WAV"), 116},
        {QStringLiteral("GROOVE LIBRARY"), 132},
        {QStringLiteral("JAMTASTER"), 126},
    };
    const int left = qMin(right, bankStripRight_ + 12);
    const QRect available(left, top, qMax(0, right - left), 31);
    if (generationActionAvailable_ != available || generationChordExclusion_ != chordExclusion ||
        generationActionDpi_ != logicalDpiY()) {
        generationActionLayout_ = jam2::gui::layoutActionTiles(
            available, actions, jam2::gui::actionTileFont(), this);
        const int singleOffset = right - generationActionLayout_.bounds.back().right() - 1;
        for (auto& bounds : generationActionLayout_.bounds) bounds.translate(singleOffset, 0);
        const QRect protectedChord = chordExclusion.isEmpty()
            ? QRect{} : chordExclusion.adjusted(-12, -12, 12, 12);
        generationActionsWrapped_ = !protectedChord.isEmpty() && std::any_of(
            generationActionLayout_.bounds.cbegin(), generationActionLayout_.bounds.cend(),
            [&protectedChord](const QRect& bounds) { return bounds.intersects(protectedChord); });
        if (generationActionsWrapped_) {
            const int sideLeft = qMin(right, qMax(left, protectedChord.right() + 1));
            const QRect rowAvailable(sideLeft, top, qMax(0, right - sideLeft), 31);
            const auto upper = jam2::gui::layoutActionTiles(rowAvailable,
                {actions[0], actions[1], actions[2]}, jam2::gui::actionTileFont(), this);
            const auto lower = jam2::gui::layoutActionTiles(rowAvailable,
                {actions[3], actions[4], actions[5]}, jam2::gui::actionTileFont(), this);
            auto& combined = generationActionLayout_;
            combined.font = upper.font.pointSizeF() < lower.font.pointSizeF() ? upper.font : lower.font;
            combined.padding = qMin(upper.padding, lower.padding);
            combined.height = qMax(upper.height, lower.height);
            const auto placeRow = [&](const jam2::gui::ActionTileLayout& row,
                                      const std::array<int, 3>& indices, int y) {
                const int offset = right - row.bounds.back().right() - 1;
                for (int i = 0; i < 3; ++i) {
                    QRect bounds = row.bounds[i].translated(offset, 0);
                    bounds.moveTop(y);
                    bounds.setHeight(combined.height);
                    combined.bounds[indices[i]] = bounds;
                }
            };
            placeRow(upper, {0, 1, 2}, top);
            placeRow(lower, {3, 4, 5}, top + combined.height + 6);
        }
        generationActionAvailable_ = available;
        generationChordExclusion_ = chordExclusion;
        generationActionDpi_ = logicalDpiY();
    }
    const auto& sizing = generationActionLayout_;
    generateIdeaHitRect_ = sizing.bounds[0];
    continueIdeaHitRect_ = sizing.bounds[1];
    clearIdeaHitRect_ = sizing.bounds[2];
    generateWavHitRect_ = sizing.bounds[3];
    browseIdeasHitRect_ = sizing.bounds[4];
    jamTasterHitRect_ = sizing.bounds[5];
    wavGenerationStatusRect_ = {};
    painter.setFont(sizing.font);
    const QFontMetrics metrics(sizing.font, this);
    const auto drawAction = [&painter, &metrics, &sizing](
                                const QRect& bounds,
                                const QString& text,
                                const QColor& outline,
                                const QColor& fill) {
        painter.setPen(QPen(outline, 1));
        painter.setBrush(fill);
        painter.drawRoundedRect(bounds, 4, 4);
        painter.setPen(QColor(243, 230, 207));
        painter.drawText(bounds.adjusted(sizing.padding, 1, -sizing.padding, -1),
            Qt::AlignCenter | Qt::TextSingleLine,
            metrics.elidedText(text, Qt::ElideRight,
                qMax(0, bounds.width() - 2 * sizing.padding - 2)));
    };
    drawAction(
        generateIdeaHitRect_,
        QStringLiteral("GENERATE NEW IDEA"),
        gold(),
        QColor(35, 27, 20, 232));
    drawAction(
        browseIdeasHitRect_,
        QStringLiteral("GROOVE LIBRARY"),
        QColor(159, 181, 111),
        QColor(28, 36, 21, 232));
    drawAction(
        continueIdeaHitRect_,
        QStringLiteral("CONTINUE IDEA"),
        QColor(102, 212, 207),
        QColor(13, 42, 43, 232));
    drawAction(
        clearIdeaHitRect_,
        QStringLiteral("CLEAR IDEA"),
        QColor(204, 107, 112),
        QColor(37, 19, 24, 232));
    drawAction(
        generateWavHitRect_,
        QStringLiteral("GENERATE WAV"),
        QColor(176, 139, 228),
        QColor(27, 20, 37, 232));
    drawAction(
        jamTasterHitRect_,
        QStringLiteral("JAMTASTER"),
        QColor(102, 175, 229),
        QColor(15, 31, 44, 232));

    if (wavGenerationActive_) {
        constexpr int statusWidth = 164;
        constexpr int statusHeight = 56;
        wavGenerationStatusRect_ = QRect(
            right - statusWidth,
            jamTasterHitRect_.bottom() + gap,
            statusWidth,
            statusHeight);
        const QRect& statusRect = wavGenerationStatusRect_;
        painter.setPen(QPen(QColor(176, 139, 228, 210), 1));
        painter.setBrush(QColor(12, 10, 19, 238));
        painter.drawRoundedRect(statusRect, 8, 8);
        painter.fillRect(
            QRect(statusRect.left(), statusRect.top() + 8, 3, statusRect.height() - 16),
            QColor(176, 139, 228));

        QFont statusFont(QStringLiteral("Bahnschrift"));
        statusFont.setPointSizeF(10.5);
        statusFont.setWeight(QFont::DemiBold);
        painter.setFont(statusFont);
        painter.setPen(QColor(235, 225, 243));
        painter.drawText(
            statusRect.adjusted(13, 1, -9, -1),
            Qt::AlignCenter,
            QStringLiteral("Generating..."));
    }
}

void PerformanceHomeWidget::paintVerticalPeerRail(
    QPainter& painter,
    const QRect& bounds)
{
    peerHitRects_.clear();
    QFont micro(QStringLiteral("Bahnschrift"));
    micro.setPointSizeF(7.5);
    micro.setLetterSpacing(QFont::AbsoluteSpacing, 0.65);
    QFont nameFont(QStringLiteral("Bahnschrift"));
    nameFont.setPointSizeF(9.0);
    const int rowHeight = 27;
    const int remoteCapacity = qMax(0, qMin(10, bounds.height() / rowHeight - 1));

    const auto drawPerson = [&](const QRect& row,
                                const QString& name,
                                const QString& detail,
                                const QColor& color,
                                double activity,
                                bool selected) {
        painter.setPen(QPen(
            selected ? QColor(255, 214, 142) : QColor(78, 95, 99, 175),
            selected ? 1.5 : 1.0));
        painter.setBrush(selected ? QColor(29, 26, 23, 232) : QColor(7, 11, 12, 216));
        painter.drawRoundedRect(row, 3, 3);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPoint(row.left() + 10, row.center().y()), 3, 3);
        painter.setFont(nameFont);
        painter.setPen(QColor(232, 231, 223));
        painter.drawText(
            detail.isEmpty()
                ? row.adjusted(18, 0, -29, 0)
                : row.adjusted(18, 2, -29, -10),
            Qt::AlignLeft | Qt::AlignVCenter,
            QFontMetrics(nameFont).elidedText(
                name, Qt::ElideRight, qMax(12, row.width() - 49)));
        if (!detail.isEmpty()) {
            painter.setFont(micro);
            painter.setPen(QColor(155, 168, 170));
            painter.drawText(
                row.adjusted(18, 12, -27, -1),
                Qt::AlignLeft | Qt::AlignVCenter,
                detail);
        }
        const QRect activityTrack(row.right() - 21, row.top() + 5, 3, row.height() - 10);
        painter.fillRect(activityTrack, QColor(45, 57, 60));
        const int fillHeight =
            qRound(activityTrack.height() * qBound(0.03, activity, 1.0));
        painter.fillRect(
            QRect(
                activityTrack.left(),
                activityTrack.bottom() - fillHeight + 1,
                activityTrack.width(),
                fillHeight),
            color);
    };

    const QRect localRow(
        bounds.left(),
        bounds.bottom() - rowHeight + 1,
        bounds.width(),
        rowHeight - 3);
    drawPerson(
        localRow,
        QStringLiteral("You"),
        QString{},
        gold(),
        qMax(0.08, envelope_),
        false);
    peerHitRects_.push_back({localRow, 0});

    const QVector<QColor> peerColors{
        QColor(102, 212, 207),
        QColor(160, 146, 218),
        QColor(223, 107, 97),
        QColor(112, 212, 157)};
    const int shown = qMax(
        0,
        qMin(remoteCapacity, peers_.size() - peerScrollOffset_));
    for (int slot = 0; slot < shown; ++slot) {
        const int peerIndex = peerScrollOffset_ + slot;
        const PerformancePeerPresentation& peer = peers_.at(peerIndex);
        const QRect row(
            bounds.left(),
            localRow.top() - (slot + 1) * rowHeight,
            bounds.width(),
            rowHeight - 3);
        peerHitRects_.push_back({row, peer.peerId});
        const double activity = peer.receiving
            ? qBound(0.18, envelope_ * (0.64 + (peerIndex % 4) * 0.11), 1.0)
            : 0.04;
        drawPerson(
            row,
            peer.label,
            peer.receiving ? dbText(peer.gainDb) : QStringLiteral("WAITING"),
            peerColors.at(peerIndex % peerColors.size()),
            activity,
            peer.selected || peer.peerId == selectedPeerId_);
    }

    if (peers_.size() > remoteCapacity) {
        painter.setFont(micro);
        painter.setPen(QColor(255, 214, 142));
        painter.drawText(
            QRect(bounds.left(), bounds.top(), bounds.width(), 15),
            Qt::AlignCenter,
            QStringLiteral("%1 PEERS · SCROLL").arg(peers_.size()));
    }
}

void PerformanceHomeWidget::paintWebcamButton(QPainter& painter,const QRect& bounds)
{
    painter.setPen(QPen(webcamState_.available ? QColor(102,212,207) : QColor(78,87,91),webcamState_.enabled ? 1.8 : 1.0));
    painter.setBrush(QColor(8,11,13,225)); painter.drawRoundedRect(bounds,4,4);
    painter.setPen(webcamState_.available ? QColor(240,234,226) : QColor(126,132,134));
    QFont buttonFont(QStringLiteral("Bahnschrift")); buttonFont.setPointSizeF(8.5); buttonFont.setWeight(QFont::DemiBold); painter.setFont(buttonFont);
    painter.drawText(bounds.adjusted(6,2,-6,-2),Qt::AlignCenter,
        webcamState_.enabled ? QStringLiteral("DISABLE WEBCAM") : QStringLiteral("ENABLE WEBCAM"));
}

void PerformanceHomeWidget::paintJamRecordingButton(
    QPainter& painter,
    const QRect& bounds)
{
    const QColor accent = jamRecordingActive_
        ? QColor(230, 92, 88)
        : QColor(176, 139, 228);
    painter.setPen(QPen(
        jamRecordingEnabled_ ? accent : QColor(78, 87, 91),
        jamRecordingActive_ ? 1.8 : 1.0));
    painter.setBrush(jamRecordingActive_
        ? QColor(46, 17, 18, 238)
        : QColor(8, 11, 13, 225));
    painter.drawRoundedRect(bounds, 4, 4);
    painter.setPen(jamRecordingEnabled_ ? QColor(240, 234, 226) : QColor(126, 132, 134));
    QFont buttonFont(QStringLiteral("Bahnschrift"));
    buttonFont.setPointSizeF(8.5);
    buttonFont.setWeight(QFont::DemiBold);
    painter.setFont(buttonFont);
    QString label = jamRecordingActive_
        ? QStringLiteral("STOP RECORDING")
        : QStringLiteral("RECORD JAM");
    if (jamRecordingActive_ && bounds.height() >= 40 && !jamRecordingTake_.isEmpty()) {
        label += QLatin1Char('\n') + jamRecordingTake_;
    }
    painter.drawText(bounds.adjusted(6, 2, -6, -2), Qt::AlignCenter, label);
}

void PerformanceHomeWidget::paintBankStrip(QPainter& painter, int left, int top)
{
    QFont font(QStringLiteral("Bahnschrift"));
    font.setPointSizeF(8.0);
    font.setWeight(QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(QColor(156, 169, 171));
    painter.drawText(QRect(left, top, 56, 24), Qt::AlignVCenter, QStringLiteral("SECTION"));
    int x = left + 60;
    const int bankCount = model_ ? model_->sections().size() : 4;
    bankHitRects_.fill(QRect{}, bankCount);
    for (int bank = 0; bank < bankCount; ++bank) {
        const QRect cell(x, top, 28, 24);
        bankHitRects_[bank] = cell;
        const bool live = bank == liveBank_;
        const bool next = bank == pendingBank_;
        painter.setPen(QPen(next ? QColor(232, 164, 74)
            : live ? QColor(102, 212, 207) : QColor(78, 94, 98), 1));
        painter.setBrush(next ? QColor(67, 42, 21, 230)
            : live ? QColor(13, 53, 54, 230) : QColor(7, 11, 12, 220));
        painter.drawRoundedRect(cell, 3, 3);
        painter.setPen(live || next ? QColor(242, 244, 235) : QColor(156, 169, 171));
        painter.drawText(cell, Qt::AlignCenter,
            QString(QChar(QLatin1Char('A').unicode() + bank)));
        x += 32;
    }
    removeSectionHitRect_ = QRect(x + 2, top, 24, 24);
    addSectionHitRect_ = QRect(removeSectionHitRect_.right() + 4, top, 24, 24);
    for (const auto& control : {
            qMakePair(removeSectionHitRect_, QStringLiteral("\u2212")),
            qMakePair(addSectionHitRect_, QStringLiteral("+"))}) {
        painter.setPen(QPen(QColor(78, 94, 98), 1));
        painter.setBrush(QColor(7, 11, 12, 220));
        painter.drawRoundedRect(control.first, 3, 3);
        painter.setPen(QColor(196, 202, 194));
        painter.drawText(control.first, Qt::AlignCenter, control.second);
    }
    x = addSectionHitRect_.right() + 4;
    arrangementHitRect_ = QRect(x + 4, top, 82, 24);
    const bool arrangementActive = arrangementRunning_ || arrangementArmed_;
    painter.setPen(QPen(arrangementActive
        ? QColor(176, 139, 228) : QColor(78, 94, 98), 1));
    painter.setBrush(arrangementActive
        ? QColor(39, 25, 53, 230) : QColor(7, 11, 12, 220));
    painter.drawRoundedRect(arrangementHitRect_, 3, 3);
    painter.setPen(arrangementActive
        ? QColor(235, 217, 250) : QColor(156, 169, 171));
    painter.drawText(arrangementHitRect_, Qt::AlignCenter,
        arrangementArmed_ ? QStringLiteral("ARMED")
            : arrangementRunning_ ? QStringLiteral("ARR. ON")
                                  : QStringLiteral("ARRANGE"));
    x = arrangementHitRect_.right() + 5;
    const QString status = !bankTransitionStatus_.isEmpty()
        ? bankTransitionStatus_
        : bankLocalOnly_ ? QStringLiteral("LOCAL") : QStringLiteral("LIVE %1")
            .arg(QChar(QLatin1Char('A').unicode() + liveBank_));
    painter.setPen(pendingBank_ >= 0 ? QColor(255, 202, 126) : QColor(132, 151, 153));
    const QRect statusRect(x + 4, top,
        qBound(56, painter.fontMetrics().horizontalAdvance(status) + 8, 150), 24);
    painter.drawText(statusRect, Qt::AlignVCenter | Qt::TextSingleLine,
        painter.fontMetrics().elidedText(status, Qt::ElideRight, statusRect.width()));
    bankStripRight_ = statusRect.right();
}

void PerformanceHomeWidget::paintLooperLaunch(QPainter& painter, const QRect& bounds)
{
    painter.setPen(QPen(QColor(78, 94, 98, 195), 1));
    painter.setBrush(QColor(7, 11, 12, 225));
    painter.drawRoundedRect(bounds, 4, 4);
    painter.fillRect(
        QRect(bounds.left(), bounds.top(), 3, bounds.height()),
        QColor(176, 139, 228));

    QFont micro(QStringLiteral("Bahnschrift"));
    micro.setPointSizeF(7.5);
    micro.setLetterSpacing(QFont::AbsoluteSpacing, 0.75);
    painter.setFont(micro);
    painter.setPen(QColor(156, 169, 171));
    painter.drawText(
        bounds.adjusted(12, 7, -8, 0),
        Qt::AlignLeft | Qt::AlignTop,
        QStringLiteral("BACKING TRACKS"));
    painter.setPen(QColor(102, 212, 207));
    painter.drawText(
        bounds.adjusted(0, 7, -10, 0),
        Qt::AlignRight | Qt::AlignTop,
        QStringLiteral("SECTION %1").arg(QChar(QLatin1Char('A').unicode() + liveBank_)));

    int noticeTop = 25;
    if (!trackTransferStatus_.isEmpty()) {
        const QRect transfer(
            bounds.left() + 12,
            bounds.top() + noticeTop,
            qMax(80, bounds.width() - 24),
            22);
        painter.setPen(QPen(QColor(102, 212, 207), 1));
        painter.setBrush(QColor(13, 53, 54, 232));
        painter.drawRoundedRect(transfer, 3, 3);
        painter.setPen(QColor(190, 244, 240));
        painter.drawText(transfer, Qt::AlignCenter, trackTransferStatus_);
        noticeTop += 26;
    }
    if (trackBpmMismatch_) {
        const QRect warning(
            bounds.left() + 12,
            bounds.top() + noticeTop,
            qMax(80, bounds.width() - 24),
            22);
        painter.setPen(QPen(QColor(255, 170, 76), 1));
        painter.setBrush(QColor(72, 34, 18, 232));
        painter.drawRoundedRect(warning, 3, 3);
        painter.setPen(QColor(255, 220, 160));
        painter.drawText(
            warning,
            Qt::AlignCenter,
            QStringLiteral("BPM OUT OF SYNC  ·  BACKING %1  /  SESSION %2")
                .arg(backingBpm_, 0, 'f', 0)
                .arg(sessionBpm_, 0, 'f', 0));
        noticeTop += 26;
    }

    const QRect wave = bounds.adjusted(12, noticeTop + 4, -12, -39);
    painter.setPen(QPen(QColor(54, 68, 72), 1));
    painter.drawLine(wave.left(), wave.center().y(), wave.right(), wave.center().y());
    QLinearGradient waveformGradient(wave.left(), 0, wave.right(), 0);
    waveformGradient.setColorAt(0.0, QColor(102, 212, 207));
    waveformGradient.setColorAt(0.42, QColor(176, 139, 228));
    waveformGradient.setColorAt(0.78, QColor(255, 125, 134));
    waveformGradient.setColorAt(1.0, QColor(201, 47, 88));
    if (trackWaveformValid_) {
        painter.setPen(QPen(QBrush(waveformGradient), 1.0));
        for (int x = 0; x <= wave.width(); ++x) {
            const int index = qBound(
                0,
                x * static_cast<int>(trackWaveformPeaks_.size()) /
                    qMax(1, wave.width()),
                static_cast<int>(trackWaveformPeaks_.size()) - 1);
            const int amplitude = qMax(
                1,
                qRound(qBound(0.0f, trackWaveformPeaks_.at(index), 1.0f) *
                    wave.height() * 0.44));
            painter.drawLine(
                wave.left() + x,
                wave.center().y() - amplitude,
                wave.left() + x,
                wave.center().y() + amplitude);
        }
    } else {
        painter.setFont(micro);
        painter.setPen(QColor(132, 143, 146));
        painter.drawText(
            wave,
            Qt::AlignCenter,
            QStringLiteral("NO CACHED SECTION WAVEFORM"));
    }

    trackSliderRect_ = QRect(
        bounds.left() + 12,
        bounds.bottom() - 26,
        qMax(20, bounds.width() - 72),
        16);
    const int trackY = trackSliderRect_.center().y();
    const double normalized = (trackGainDb_ + 60.0) / 72.0;
    const int handleX =
        trackSliderRect_.left() + qRound(qBound(0.0, normalized, 1.0) *
            trackSliderRect_.width());
    painter.setPen(QPen(QColor(55, 69, 72), 3, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(trackSliderRect_.left(), trackY, trackSliderRect_.right(), trackY);
    painter.setPen(QPen(gold(), 3, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(trackSliderRect_.left(), trackY, handleX, trackY);
    painter.setPen(QPen(QColor(255, 225, 171), 1));
    painter.setBrush(gold());
    painter.drawEllipse(QPoint(handleX, trackY), 5, 5);
    painter.setFont(micro);
    painter.setPen(QColor(255, 214, 142));
    painter.drawText(
        QRect(bounds.right() - 59, bounds.bottom() - 29, 50, 20),
        Qt::AlignRight | Qt::AlignVCenter,
        dbText(trackGainDb_));
}

QString PerformanceHomeWidget::tunerNoteText() const
{
    if (!tuner_.valid || tuner_.midi_note < 0 || tuner_.midi_note > 127) {
        return QString(QChar(0x2014));
    }
    static const std::array<const char*, 12> names{
        "C", "C#", "D", "D#", "E", "F",
        "F#", "G", "G#", "A", "A#", "B",
    };
    const int pitchClass = tuner_.midi_note % 12;
    const int octave = tuner_.midi_note / 12 - 1;
    return QStringLiteral("%1%2")
        .arg(QString::fromLatin1(names[static_cast<std::size_t>(pitchClass)]))
        .arg(octave);
}

void PerformanceHomeWidget::paintTuner(
    QPainter& painter,
    const QRect& bounds,
    bool expanded)
{
    painter.save();
    painter.setPen(QPen(QColor(78, 94, 98, 210), 1));
    QLinearGradient panel(bounds.topLeft(), bounds.bottomRight());
    panel.setColorAt(0.0, QColor(6, 10, 13, 245));
    panel.setColorAt(0.55, QColor(11, 12, 22, 242));
    panel.setColorAt(1.0, QColor(17, 8, 25, 242));
    painter.setBrush(panel);
    painter.drawRoundedRect(bounds, expanded ? 10 : 4, expanded ? 10 : 4);
    painter.fillRect(
        QRect(bounds.left(), bounds.top(), expanded ? 4 : 3, bounds.height()),
        QColor(119, 83, 190));

    QRect& offRect = expanded ? tunerOverlayOffHitRect_ : tunerOffHitRect_;
    offRect = expanded
        ? QRect(bounds.left() + 14, bounds.top() + 12, 25, 25)
        : QRect(bounds.right() - 29, bounds.top() + 7, 21, 21);
    const QPointF powerCenter = offRect.center();
    const double powerRadius = expanded ? 7.0 : 5.5;
    painter.setPen(QPen(QColor(145, 164, 168), expanded ? 1.7 : 1.3));
    painter.setBrush(Qt::NoBrush);
    painter.drawArc(
        QRectF(
            powerCenter.x() - powerRadius,
            powerCenter.y() - powerRadius,
            powerRadius * 2.0,
            powerRadius * 2.0),
        45 * 16,
        270 * 16);
    painter.drawLine(
        QPointF(powerCenter.x(), powerCenter.y() - powerRadius - 2.0),
        QPointF(powerCenter.x(), powerCenter.y() + 1.0));

    QFont noteFont(QStringLiteral("Bahnschrift"));
    noteFont.setWeight(QFont::DemiBold);
    noteFont.setPointSizeF(expanded ? 52.0 : 27.0);
    noteFont.setLetterSpacing(QFont::AbsoluteSpacing, expanded ? 1.5 : 0.7);
    painter.setFont(noteFont);
    painter.setPen(tuner_.valid ? QColor(232, 237, 234) : QColor(91, 104, 107));
    const QRect noteRect = expanded
        ? bounds.adjusted(44, 24, -44, -bounds.height() / 2)
        : bounds.adjusted(12, 7, -12, -bounds.height() / 2);
    painter.drawText(noteRect, Qt::AlignHCenter | Qt::AlignVCenter, tunerNoteText());

    const int railMargin = expanded ? 42 : 18;
    const int railY = expanded
        ? bounds.top() + qRound(bounds.height() * 0.72)
        : bounds.bottom() - 27;
    const int railLeft = bounds.left() + railMargin;
    const int railRight = bounds.right() - railMargin;
    const int railCenter = (railLeft + railRight) / 2;
    const int railWidth = qMax(1, railRight - railLeft);

    QLinearGradient railGradient(railLeft, railY, railRight, railY);
    railGradient.setColorAt(0.0, QColor(119, 83, 190, tuner_.valid ? 180 : 70));
    railGradient.setColorAt(0.48, QColor(61, 187, 190, tuner_.valid ? 210 : 80));
    railGradient.setColorAt(0.52, QColor(61, 187, 190, tuner_.valid ? 210 : 80));
    railGradient.setColorAt(1.0, QColor(190, 52, 91, tuner_.valid ? 180 : 70));
    painter.setPen(QPen(QBrush(railGradient), expanded ? 3.0 : 2.0,
        Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(railLeft, railY, railRight, railY);

    painter.setPen(QPen(QColor(110, 132, 136, tuner_.valid ? 105 : 45), 1));
    const int tickHeight = expanded ? 7 : 4;
    for (int tick = -4; tick <= 4; ++tick) {
        if (tick == 0) {
            continue;
        }
        const int x = railCenter + tick * railWidth / 10;
        painter.drawLine(x, railY - tickHeight, x, railY + tickHeight);
    }

    const bool inTune = tuner_.valid && std::abs(tuner_.cents) <= 5.0;
    if (inTune) {
        QRadialGradient lockGlow(QPointF(railCenter, railY), expanded ? 42.0 : 25.0);
        lockGlow.setColorAt(0.0, QColor(255, 222, 145, 185));
        lockGlow.setColorAt(0.30, QColor(226, 172, 83, 85));
        lockGlow.setColorAt(1.0, QColor(226, 172, 83, 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(lockGlow);
        const int radius = expanded ? 42 : 25;
        painter.drawEllipse(QPointF(railCenter, railY), radius, radius);
    }

    painter.setPen(QPen(
        inTune ? QColor(255, 222, 145) : QColor(174, 218, 214),
        expanded ? 2.4 : 1.7));
    painter.setBrush(QColor(5, 9, 12, 235));
    const int targetRadius = expanded ? 9 : 6;
    painter.drawEllipse(QPointF(railCenter, railY), targetRadius, targetRadius);

    if (tunerOrbOpacity_ > 0.02) {
        painter.setOpacity(qBound(0.0, tunerOrbOpacity_, 1.0));
        const double normalized =
            qBound(-50.0, displayedTunerCents_, 50.0) / 100.0 + 0.5;
        const double orbX = static_cast<double>(railLeft) +
            normalized * static_cast<double>(railWidth);
        const QColor orbCore =
            inTune ? QColor(255, 220, 139) : QColor(151, 119, 227);
        painter.setPen(QPen(
            QColor(orbCore.red(), orbCore.green(), orbCore.blue(), 80),
            expanded ? 4.0 : 2.5,
            Qt::SolidLine,
            Qt::RoundCap));
        painter.drawLine(QPointF(railCenter, railY), QPointF(orbX, railY));
        QRadialGradient orb(QPointF(orbX, railY), expanded ? 18.0 : 11.0);
        orb.setColorAt(0.0, QColor(255, 251, 235));
        orb.setColorAt(0.20, orbCore);
        orb.setColorAt(
            0.58,
            QColor(orbCore.red(), orbCore.green(), orbCore.blue(), 110));
        orb.setColorAt(
            1.0,
            QColor(orbCore.red(), orbCore.green(), orbCore.blue(), 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(orb);
        const int orbRadius = expanded ? 18 : 11;
        painter.drawEllipse(QPointF(orbX, railY), orbRadius, orbRadius);
    }
    painter.restore();
}

void PerformanceHomeWidget::paintPeerRail(QPainter& painter, const QRect& bounds)
{
    painter.setPen(QColor(188, 179, 198));
    QFont labelFont = font();
    labelFont.setPointSizeF(qMax(8.5, font().pointSizeF() - 1.0));
    painter.setFont(labelFont);
    const int count = peers_.size();
    const int capacity = peerVisibleCapacity();
    const int shown = qMin(capacity, count);
    for (int slot = 0; slot < shown; ++slot) {
        const int peerIndex = slot + peerScrollOffset_;
        if (peerIndex >= count) {
            break;
        }
        const QRect chip(
            bounds.left() + slot * kPeerChipWidth,
            bounds.top(),
            kPeerChipWidth - 7,
            bounds.height());
        const PerformancePeerPresentation& peer = peers_.at(peerIndex);
        painter.setPen(QPen(
            peer.receiving ? QColor(74, 198, 176) : QColor(104, 91, 116),
            1));
        painter.setBrush(QColor(12, 12, 26, 205));
        painter.drawRoundedRect(chip, 7, 7);
        painter.setPen(peer.receiving ? QColor(226, 237, 232) : QColor(190, 181, 198));
        painter.drawText(
            chip.adjusted(8, 4, -8, -20),
            Qt::AlignLeft | Qt::AlignVCenter,
            peer.label);
        painter.setPen(QColor(217, 170, 99));
        painter.drawText(
            chip.adjusted(8, 22, -8, -3),
            Qt::AlignLeft | Qt::AlignVCenter,
            dbText(peer.gainDb));
    }
    if (count > capacity) {
        painter.setPen(QColor(198, 187, 207));
        painter.drawText(
            QRect(bounds.right() - 62, bounds.top(), 62, bounds.height()),
            Qt::AlignRight | Qt::AlignVCenter,
            QStringLiteral("%1–%2/%3")
                .arg(peerScrollOffset_ + 1)
                .arg(peerScrollOffset_ + shown)
                .arg(count));
    }
}

void PerformanceHomeWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    peerScrollOffset_ = qBound(
        0,
        peerScrollOffset_,
        qMax(0, peers_.size() - peerVisibleCapacity()));
    update();
}

QVector<jam2::gui::GuiVirtualControl> PerformanceHomeWidget::guiVirtualControls() const
{
    using jam2::gui::GuiControlAvailability;
    using jam2::gui::makeGuiVirtualControl;
    QVector<jam2::gui::GuiVirtualControl> controls;
    const auto addClick = [&controls](
                              const QString& id,
                              const QString& contract,
                              GuiControlAvailability availability,
                              const QString& family,
                              QVariantMap state = {}) {
        controls.push_back(makeGuiVirtualControl(
            id, contract, availability, {QStringLiteral("click")}, family, std::move(state)));
    };
    const QVariantMap commonState{
        {QStringLiteral("live_bank"), liveBank_},
        {QStringLiteral("running"), running_},
        {QStringLiteral("actions_wrapped"), generationActionsWrapped_},
    };
    const auto withBounds = [](QVariantMap state, const QRect& bounds) {
        state.insert(QStringLiteral("bounds"), QVariantMap{
            {QStringLiteral("x"), bounds.x()}, {QStringLiteral("y"), bounds.y()},
            {QStringLiteral("width"), bounds.width()}, {QStringLiteral("height"), bounds.height()},
        });
        return state;
    };
    addClick(
        QStringLiteral("performance.home.idea.generate"), QStringLiteral("idea.generate"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"),
        withBounds(commonState, generateIdeaHitRect_));
    addClick(
        QStringLiteral("performance.home.idea.browse"), QStringLiteral("idea.catalog"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"),
        withBounds(commonState, browseIdeasHitRect_));
    addClick(
        QStringLiteral("performance.home.idea.continue"), QStringLiteral("idea.continue"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"),
        withBounds(commonState, continueIdeaHitRect_));
    addClick(
        QStringLiteral("performance.home.idea.clear"), QStringLiteral("idea.clear"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"),
        withBounds(commonState, clearIdeaHitRect_));
    QVariantMap wavState = withBounds(commonState, generateWavHitRect_);
    wavState.insert(QStringLiteral("generation_status_bounds"),
        withBounds({}, wavGenerationStatusRect_).value(QStringLiteral("bounds")));
    addClick(
        QStringLiteral("performance.home.idea.generate-wav"), QStringLiteral("idea.reference-wav"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"), std::move(wavState));
    addClick(
        QStringLiteral("performance.home.idea.jam-taster"), QStringLiteral("idea.jam-taster"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.idea"),
        withBounds(commonState, jamTasterHitRect_));
    addClick(
        QStringLiteral("performance.home.arrangement"), QStringLiteral("looper.arrangement-dialog"),
        GuiControlAvailability::Modal, QStringLiteral("performance.home.session"),
        withBounds(commonState, arrangementHitRect_));
    addClick(
        QStringLiteral("performance.home.section.add"), QStringLiteral("song.section-structure"),
        GuiControlAvailability::StateGated, QStringLiteral("performance.home.section"), commonState);
    addClick(
        QStringLiteral("performance.home.section.remove"), QStringLiteral("song.section-structure"),
        GuiControlAvailability::StateGated, QStringLiteral("performance.home.section"), commonState);
    addClick(
        QStringLiteral("performance.home.recording"), QStringLiteral("performance.jam-recording"),
        GuiControlAvailability::StateGated, QStringLiteral("performance.home.session"),
        {
            {QStringLiteral("enabled"), jamRecordingEnabled_},
            {QStringLiteral("active"), jamRecordingActive_},
            {QStringLiteral("take"), jamRecordingTake_},
        });
    addClick(QStringLiteral("performance.home.webcam"),QStringLiteral("webcam.toggle"),
        GuiControlAvailability::StateGated,QStringLiteral("performance.home.session"),
        withBounds({{QStringLiteral("enabled"),webcamState_.available},{QStringLiteral("checked"),webcamState_.enabled},
            {QStringLiteral("text"),webcamState_.enabled ? QStringLiteral("Disable Webcam") : QStringLiteral("Enable Webcam")}},webcamHitRect_));
    struct NavigationTarget { QString id; QString workspace; QRect bounds; };
    for (const auto& target : {
             NavigationTarget{QStringLiteral("performance.home.open.chords.current"), QStringLiteral("chords"), chordHitRect_},
             NavigationTarget{QStringLiteral("performance.home.open.chords.runway"), QStringLiteral("chords"), chordRunwayRect_},
             NavigationTarget{QStringLiteral("performance.home.open.lyrics"), QStringLiteral("lyrics"), lyricsHitRect_},
             NavigationTarget{QStringLiteral("performance.home.open.beats.current"), QStringLiteral("beats"), currentBeatHitRect_},
             NavigationTarget{QStringLiteral("performance.home.open.beats.next"), QStringLiteral("beats"), nextBeatHitRect_},
             NavigationTarget{QStringLiteral("performance.home.open.looper"), QStringLiteral("looper"), looperHitRect_},
         }) {
        addClick(
            target.id,
            QStringLiteral("workspace.navigation"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.navigation"),
            withBounds({{QStringLiteral("workspace"), target.workspace}}, target.bounds));
    }
    controls.push_back(makeGuiVirtualControl(
        QStringLiteral("performance.home.track-gain"),
        QStringLiteral("looper.track-mix"),
        GuiControlAvailability::StateGated,
        {QStringLiteral("set-value")},
        QStringLiteral("performance.home.mix"),
        {{QStringLiteral("gain_db"), trackGainDb_}}));

    const int bankCount = model_ ? model_->sections().size() : bankHitRects_.size();
    for (int bank = 0; bank < bankCount; ++bank) {
        addClick(
            QStringLiteral("performance.home.section.queue.%1").arg(bank),
            QStringLiteral("looper.arrangement-playback"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.section-queue"),
            {
                {QStringLiteral("bank"), bank},
                {QStringLiteral("live"), bank == liveBank_},
                {QStringLiteral("pending"), bank == pendingBank_},
            });
    }
    std::set<std::uint64_t> peerIds{0};
    for (const PerformancePeerPresentation& peer : peers_) peerIds.insert(peer.peerId);
    for (const std::uint64_t peerId : peerIds) {
        addClick(
            QStringLiteral("performance.home.peer.%1").arg(peerId),
            QStringLiteral("performance.peer-selection"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.peer"),
            {
                {QStringLiteral("peer_id"), static_cast<qulonglong>(peerId)},
                {QStringLiteral("selected"), peerId == selectedPeerId_},
            });
    }
    if (!tunerEnableHitRect_.isEmpty()) {
        addClick(
            QStringLiteral("performance.home.tuner.enable"),
            QStringLiteral("performance.tuner"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.tuner"));
    }
    if (!tunerHitRect_.isEmpty()) {
        addClick(
            QStringLiteral("performance.home.tuner.open"),
            QStringLiteral("performance.tuner"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.tuner"));
        addClick(
            QStringLiteral("performance.home.tuner.disable"),
            QStringLiteral("performance.tuner"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.tuner"));
    }
    if (tunerExpanded_) {
        addClick(
            QStringLiteral("performance.home.tuner.close"),
            QStringLiteral("performance.tuner"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.tuner"));
        addClick(
            QStringLiteral("performance.home.tuner.overlay-disable"),
            QStringLiteral("performance.tuner"),
            GuiControlAvailability::StateGated,
            QStringLiteral("performance.home.tuner"));
    }
    return controls;
}

bool PerformanceHomeWidget::invokeGuiVirtualControl(
    const QString& id,
    const QString& operation,
    const QVariant& value,
    QString& error)
{
    if (id == QStringLiteral("performance.home.track-gain")) {
        bool ok = false;
        const double gain = value.toDouble(&ok);
        if (operation != QStringLiteral("set-value") || !ok || !std::isfinite(gain) ||
            gain < -60.0 || gain > 12.0) {
            error = QStringLiteral("performance track gain must be between -60 and 12 dB");
            return false;
        }
        setTrackGainDb(gain);
        if (onTrackGainChanged) onTrackGainChanged(gain);
        return true;
    }
    if (operation != QStringLiteral("click")) {
        error = QStringLiteral("performance target requires click");
        return false;
    }
    const auto call = [&error](const std::function<void()>& callback, const QString& name) {
        if (!callback) {
            error = name + QStringLiteral(" callback is unavailable");
            return false;
        }
        callback();
        return true;
    };
    if (id == QStringLiteral("performance.home.idea.generate"))
        return call(onGenerateIdea, QStringLiteral("generate idea"));
    if (id == QStringLiteral("performance.home.idea.browse"))
        return call(onBrowseIdeas, QStringLiteral("browse ideas"));
    if (id == QStringLiteral("performance.home.idea.continue"))
        return call(onContinueIdea, QStringLiteral("continue idea"));
    if (id == QStringLiteral("performance.home.idea.clear"))
        return call(onClearIdea, QStringLiteral("clear idea"));
    if (id == QStringLiteral("performance.home.idea.generate-wav"))
        return call(onGenerateWav, QStringLiteral("generate WAV"));
    if (id == QStringLiteral("performance.home.idea.jam-taster"))
        return call(onJamTaster, QStringLiteral("JamTaster"));
    if (id == QStringLiteral("performance.home.arrangement"))
        return call(onManageArrangement, QStringLiteral("arrangement"));
    if (id == QStringLiteral("performance.home.section.add"))
        return call(onAddSection, QStringLiteral("add section"));
    if (id == QStringLiteral("performance.home.section.remove"))
        return call(onRemoveSection, QStringLiteral("remove section"));
    if (id == QStringLiteral("performance.home.webcam")) {
        if (!webcamState_.available) { error=QStringLiteral("webcam toggle requires an active jam"); return false; }
        return call(onWebcamToggle,QStringLiteral("webcam toggle"));
    }
    if (id == QStringLiteral("performance.home.recording")) {
        if (!jamRecordingEnabled_) {
            error = QStringLiteral("jam recording is disabled");
            return false;
        }
        return call(onJamRecordingToggle, QStringLiteral("jam recording"));
    }
    if (id == QStringLiteral("performance.home.tuner.enable")) {
        if (!onTunerEnabledChanged) {
            error = QStringLiteral("tuner callback is unavailable");
            return false;
        }
        onTunerEnabledChanged(true);
        return true;
    }
    if (id == QStringLiteral("performance.home.tuner.disable") ||
        id == QStringLiteral("performance.home.tuner.overlay-disable")) {
        if (!onTunerEnabledChanged) {
            error = QStringLiteral("tuner callback is unavailable");
            return false;
        }
        tunerExpanded_ = false;
        onTunerEnabledChanged(false);
        update();
        return true;
    }
    if (id == QStringLiteral("performance.home.tuner.open")) {
        tunerExpanded_ = true;
        update();
        return true;
    }
    if (id == QStringLiteral("performance.home.tuner.close")) {
        tunerExpanded_ = false;
        update();
        return true;
    }
    if (id.startsWith(QStringLiteral("performance.home.open."))) {
        QString workspace;
        if (id.contains(QStringLiteral("chords"))) workspace = QStringLiteral("chords");
        else if (id.contains(QStringLiteral("lyrics"))) workspace = QStringLiteral("lyrics");
        else if (id.contains(QStringLiteral("beats"))) workspace = QStringLiteral("beats");
        else if (id.endsWith(QStringLiteral("looper"))) workspace = QStringLiteral("looper");
        if (workspace.isEmpty() || !onOpenDetail) {
            error = QStringLiteral("performance workspace target is invalid");
            return false;
        }
        onOpenDetail(workspace);
        return true;
    }
    const QString bankPrefix = QStringLiteral("performance.home.section.queue.");
    if (id.startsWith(bankPrefix)) {
        bool ok = false;
        const int bank = id.mid(bankPrefix.size()).toInt(&ok);
        const int count = model_ ? model_->sections().size() : bankHitRects_.size();
        if (!ok || bank < 0 || bank >= count || !onBankLaunch) {
            error = QStringLiteral("performance bank target is stale or invalid");
            return false;
        }
        onBankLaunch(bank);
        return true;
    }
    const QString peerPrefix = QStringLiteral("performance.home.peer.");
    if (id.startsWith(peerPrefix)) {
        bool ok = false;
        const qulonglong peer = id.mid(peerPrefix.size()).toULongLong(&ok);
        const bool known = peer == 0 || std::any_of(
            peers_.cbegin(), peers_.cend(), [peer](const auto& item) { return item.peerId == peer; });
        if (!ok || !known || !onPeerSelected) {
            error = QStringLiteral("performance peer target is stale or invalid");
            return false;
        }
        onPeerSelected(peer);
        return true;
    }
    error = QStringLiteral("performance virtual target is invalid or stale");
    return false;
}

void PerformanceHomeWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const QPoint point = event->position().toPoint();
    if (tunerExpanded_) {
        if (tunerOverlayCloseHitRect_.contains(point) ||
            !tunerOverlayRect_.contains(point)) {
            tunerExpanded_ = false;
            update();
            return;
        }
        if (tunerOverlayOffHitRect_.contains(point)) {
            tunerExpanded_ = false;
            if (onTunerEnabledChanged) onTunerEnabledChanged(false);
            return;
        }
        return;
    }
    if (tunerEnableHitRect_.contains(point)) {
        if (onTunerEnabledChanged) onTunerEnabledChanged(true);
        return;
    }
    if (tunerOffHitRect_.contains(point)) {
        if (onTunerEnabledChanged) onTunerEnabledChanged(false);
        return;
    }
    if (tunerHitRect_.contains(point)) {
        tunerExpanded_ = true;
        update();
        return;
    }
    if (generateIdeaHitRect_.contains(point)) {
        if (onGenerateIdea) onGenerateIdea();
        return;
    }
    if (browseIdeasHitRect_.contains(point)) {
        if (onBrowseIdeas) onBrowseIdeas();
        return;
    }
    if (continueIdeaHitRect_.contains(point)) {
        if (onContinueIdea) onContinueIdea();
        return;
    }
    if (clearIdeaHitRect_.contains(point)) {
        if (onClearIdea) onClearIdea();
        return;
    }
    if (generateWavHitRect_.contains(point)) {
        if (onGenerateWav) onGenerateWav();
        return;
    }
    if (jamTasterHitRect_.contains(point)) {
        if (onJamTaster) onJamTaster();
        return;
    }
    if (arrangementHitRect_.contains(point)) {
        if (onManageArrangement) onManageArrangement();
        return;
    }
    if (removeSectionHitRect_.contains(point)) {
        if (onRemoveSection) onRemoveSection();
        return;
    }
    if (addSectionHitRect_.contains(point)) {
        if (onAddSection) onAddSection();
        return;
    }
    if (webcamHitRect_.contains(point)) {
        if (webcamState_.available && onWebcamToggle) onWebcamToggle();
        return;
    }
    if (jamRecordingHitRect_.contains(point)) {
        if (jamRecordingEnabled_ && onJamRecordingToggle) onJamRecordingToggle();
        return;
    }
    for (int bank = 0; bank < bankHitRects_.size(); ++bank) {
        if (bankHitRects_[bank].contains(point)) {
            if (onBankLaunch) onBankLaunch(bank);
            return;
        }
    }
    if (chordHitRect_.contains(point) || chordRunwayRect_.contains(point)) {
        if (onOpenDetail) onOpenDetail(QStringLiteral("chords"));
        return;
    }
    if (lyricsHitRect_.contains(point)) {
        if (onOpenDetail) onOpenDetail(QStringLiteral("lyrics"));
        return;
    }
    if (currentBeatHitRect_.contains(point) || nextBeatHitRect_.contains(point)) {
        if (onOpenDetail) onOpenDetail(QStringLiteral("beats"));
        return;
    }
    if (trackSliderRect_.contains(point)) {
        trackSliderDragging_ = true;
        applyTrackSliderPosition(point.x());
        return;
    }
    if (looperHitRect_.contains(point)) {
        if (onOpenDetail) onOpenDetail(QStringLiteral("looper"));
        return;
    }
    for (const auto& peerHit : std::as_const(peerHitRects_)) {
        if (peerHit.first.contains(point)) {
            if (onPeerSelected) {
                onPeerSelected(peerHit.second);
            }
            return;
        }
    }
}

void PerformanceHomeWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (trackSliderDragging_) {
        applyTrackSliderPosition(event->position().toPoint().x());
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void PerformanceHomeWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && trackSliderDragging_) {
        trackSliderDragging_ = false;
        applyTrackSliderPosition(event->position().toPoint().x());
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void PerformanceHomeWidget::applyTrackSliderPosition(int x)
{
    if (trackSliderRect_.width() <= 0) {
        return;
    }
    const double normalized = qBound(
        0.0,
        static_cast<double>(x - trackSliderRect_.left()) /
            static_cast<double>(trackSliderRect_.width()),
        1.0);
    const double value = std::round((-60.0 + normalized * 72.0) * 2.0) / 2.0;
    setTrackGainDb(value);
    if (onTrackGainChanged) {
        onTrackGainChanged(value);
    }
}

void PerformanceHomeWidget::wheelEvent(QWheelEvent* event)
{
    if (trackSliderRect_.contains(event->position().toPoint())) {
        const int delta =
            event->angleDelta().y() != 0
            ? event->angleDelta().y()
            : event->angleDelta().x();
        const double value = qBound(
            -60.0,
            trackGainDb_ + (delta > 0 ? 1.0 : -1.0),
            12.0);
        setTrackGainDb(value);
        if (onTrackGainChanged) onTrackGainChanged(value);
        event->accept();
        return;
    }
    const int capacity = peerVisibleCapacity();
    if (!peerRailRect_.contains(event->position().toPoint()) ||
        peers_.size() <= capacity) {
        QWidget::wheelEvent(event);
        return;
    }
    const int delta =
        event->angleDelta().y() != 0
        ? event->angleDelta().y()
        : event->angleDelta().x();
    const int maximumOffset = peers_.size() - capacity;
    peerScrollOffset_ = qBound(
        0,
        peerScrollOffset_ + (delta < 0 ? 1 : -1),
        maximumOffset);
    event->accept();
    update();
}

void PerformanceHomeWidget::keyPressEvent(QKeyEvent* event)
{
    if (tunerExpanded_ && event->key() == Qt::Key_Escape) {
        tunerExpanded_ = false;
        update();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}
