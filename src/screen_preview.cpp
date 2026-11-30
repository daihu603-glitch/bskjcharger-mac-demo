#include "screen_preview.h"
#include "studio_brand.h"

#include <QPainter>

ScreenPreview::ScreenPreview(QWidget *parent)
    : QWidget(parent)
{
    setMinimumSize(180, 180);
    setMaximumHeight(360);
    setStyleSheet(QStringLiteral("background:transparent;"));
}

void ScreenPreview::setConnection(bool connected, const QString &disconnected)
{
    connected_ = connected;
    disconnected_ = disconnected;
    update();
}

QImage ScreenPreview::image() const
{
    QImage result(480, 480, QImage::Format_RGB32);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing);
    paintScreen(painter, QRectF(0, 0, 480, 480));
    painter.end();
    return result;
}

void ScreenPreview::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto side = qMin(width(), height()) - 4;
    const QRectF area((width() - side) / 2.0, 2, side, side);
    painter.setPen(QPen(QColor("#40544e"), 1));
    painter.setBrush(QColor("#080f12"));
    painter.drawRoundedRect(area, 9, 9);
    paintScreen(painter, area.adjusted(2, 2, -2, -2));
}

void ScreenPreview::paintScreen(QPainter &p, const QRectF &area) const
{
    p.fillRect(area, QColor("#080f12"));
    p.setOpacity(.25 + .75 * brightness_ / 100);
    if (!connected_ || page_ == 3) {
        p.setPen(QColor("#6d7c78"));
        p.setFont(QFont("Segoe UI", 12));
        p.drawText(area, Qt::AlignCenter, connected_ ? QStringLiteral("DISPLAY OFF") : disconnected_);
        return;
    }
    p.save();
    p.translate(area.left(), area.top());
    p.scale(area.width() / 240, area.height() / 240);
    p.setPen(QColor("#98c9af"));
    p.setFont(QFont("Segoe UI", 9, QFont::DemiBold));
    p.drawText(QRectF(18, 15, 180, 20), QStringLiteral(STUDIO_NAME_EN));
    p.setPen(QColor("#78918c"));
    p.setFont(QFont("Segoe UI", 7));
    p.drawText(QRectF(170, 16, 55, 20), Qt::AlignRight, QStringLiteral("MOCK"));
    if (page_ == 1) {
        p.setPen(QColor("#b9e1cd"));
        p.setFont(QFont("Segoe UI", 23, QFont::DemiBold));
        p.drawText(QRectF(0, 77, 240, 40), Qt::AlignCenter, QStringLiteral("PD 3.0 PPS"));
        p.setFont(QFont("Segoe UI", 10));
        p.drawText(QRectF(0, 135, 240, 30), Qt::AlignCenter, QStringLiteral("5 V / 9 V / 12 V / 20 V"));
    } else if (page_ == 2) {
        p.setPen(QPen(QColor("#80b99b"), 1));
        p.setBrush(QColor("#172b25"));
        p.drawRoundedRect(QRectF(22, 73, 196, 100), 8, 8);
        p.setFont(QFont("Segoe UI", 16));
        p.drawText(QRectF(22, 90, 196, 62), Qt::AlignCenter, popup_);
    } else {
        p.setPen(QColor("#b8e9c9"));
        p.setFont(QFont("Consolas", 42, QFont::Medium));
        p.drawText(QRectF(5, 64, 230, 72), Qt::AlignCenter, QString::number(reading_.value[2], 'f', 1));
        p.setFont(QFont("Segoe UI", 10));
        p.drawText(QRectF(0, 132, 240, 22), Qt::AlignCenter, QStringLiteral("WATTS"));
        p.setPen(QColor("#afc3d3"));
        p.setFont(QFont("Consolas", 13));
        p.drawText(QRectF(0, 169, 240, 25), Qt::AlignCenter,
            QStringLiteral("%1 V   %2 A").arg(reading_.value[0], 0, 'f', 2).arg(reading_.value[1], 0, 'f', 2));
    }
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#274038"));
    p.drawRoundedRect(QRectF(18, 207, 204, 3), 1, 1);
    p.setBrush(QColor("#8bc7a5"));
    p.drawRoundedRect(QRectF(18, 207, 126, 3), 1, 1);
    p.setPen(QColor("#73918b"));
    p.setFont(QFont("Segoe UI", 7));
    p.drawText(QRectF(18, 219, 135, 15), QStringLiteral("PD 3.0 PPS · DEMO"));
    p.drawText(QRectF(160, 219, 62, 15), Qt::AlignRight,
               QStringLiteral("%1 °C").arg(reading_.value[3], 0, 'f', 1));
    p.restore();
}
