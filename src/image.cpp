#include "image.h"

#include "package.h"

#include <QPainter>
#include <array>
#include <vector>

namespace {

int indexFor(quint16 pixel)
{
    return ((pixel >> 5) * 6 + (pixel >> 11) * 12 + pixel) & 7;
}

void flushRun(QByteArray &out, int run)
{
    for (const auto &part : {std::pair{1024, 0x3e}, std::pair{256, 0x3f}, std::pair{62, 0x3d}}) {
        while (run >= part.first) {
            out.append(char(part.second));
            run -= part.first;
        }
    }
    if (run)
        out.append(char(run - 1));
}

QByteArray encode(const std::vector<quint16> &pixels, QSize size)
{
    QByteArray out("WYPG");
    ota::append16(out, size.width());
    ota::append16(out, size.height());
    out.append('\x10').append('\x04');
    std::array<quint16, 8> history{};
    quint16 previous = 0;
    int run = 0, literalCount = 0;
    qsizetype literal = -1;
    for (size_t i = 0; i < pixels.size(); ++i) {
        const auto pixel = pixels[i];
        if (pixel == previous) {
            ++run;
            literal = -1;
            continue;
        }
        flushRun(out, run);
        run = 0;
        const int index = indexFor(pixel);
        if (i + 1 < pixels.size() && history[index] == pixel) {
            const auto next = pixels[i + 1];
            const int nextIndex = indexFor(next);
            if (history[nextIndex] == next) {
                out.append(char(0xc0 | index | (nextIndex << 3)));
                previous = next;
                ++i;
                literal = -1;
                continue;
            }
        }
        history[index] = pixel;
        const int red = (pixel >> 11) - (previous >> 11);
        const int green = ((pixel >> 5) & 63) - ((previous >> 5) & 63);
        const int blue = (pixel & 31) - (previous & 31);
        if (red >= -2 && red <= 1 && green >= -2 && green <= 1 && blue >= -2 && blue <= 1) {
            out.append(char(0x80 | ((red + 2) << 4) | ((green + 2) << 2) | (blue + 2)));
            literal = -1;
        } else {
            if (literal < 0 || literalCount == 64) {
                literal = out.size();
                literalCount = 0;
                out.append(char(0x40));
            }
            out[literal] = char(0x40 | literalCount++);
            ota::append16(out, pixel);
        }
        previous = pixel;
    }
    flushRun(out, run);
    return out;
}

} // namespace

QImage cropImage(const QImage &source, QSize target, bool fill, int zoomPercent, QPointF offset)
{
    if (target.isEmpty() || target.width() > 4096 || target.height() > 4096 ||
        zoomPercent < 50 || zoomPercent > 300)
        ota::fail(QStringLiteral("图片或目标尺寸无效"));
    QImage preview(target, QImage::Format_RGB32);
    if (preview.isNull())
        ota::fail(QStringLiteral("无法分配图片缓冲区"));
    preview.fill(Qt::black);
    if (source.isNull())
        return preview;
    const auto width = target.width() / double(source.width());
    const auto height = target.height() / double(source.height());
    const QSizeF scaled = QSizeF(source.size()) * (fill ? qMax(width, height) : qMin(width, height)) * zoomPercent / 100.0;
    QPainter painter(&preview);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(QRectF((target.width() - scaled.width()) / 2 + offset.x(),
                             (target.height() - scaled.height()) / 2 + offset.y(),
                             scaled.width(), scaled.height()), source);
    painter.end();
    return preview;
}

WpgImage makeWpg(const QImage &source, QSize target, bool fill, int zoomPercent, QPointF offset)
{
    if (source.isNull())
        ota::fail(QStringLiteral("请先选择图片"));
    auto preview = cropImage(source, target, fill, zoomPercent, offset);
    std::vector<quint16> pixels;
    pixels.reserve(target.width() * target.height());
    for (int row = 0; row < target.height(); ++row) {
        auto *line = reinterpret_cast<QRgb *>(preview.scanLine(row));
        for (int column = 0; column < target.width(); ++column) {
            const auto rgb = line[column];
            const auto r = qRed(rgb) & 248;
            const auto g = qGreen(rgb) & 252;
            const auto b = qBlue(rgb) & 248;
            pixels.push_back((r << 8) | (g << 3) | (b >> 3));
            line[column] = qRgb(r, g, b);
        }
    }
    return {preview, encode(pixels, target)};
}
