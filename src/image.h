#pragma once

#include <QByteArray>
#include <QImage>

struct WpgImage {
    QImage preview;
    QByteArray data;
};
QImage cropImage(const QImage &source, QSize target, bool fill, int zoomPercent, QPointF offset = {});
WpgImage makeWpg(const QImage &source, QSize target, bool fill, int zoomPercent, QPointF offset = {});
