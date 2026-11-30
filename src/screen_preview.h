#pragma once

#include "measurement.h"

#include <QWidget>

class QPainter;

class ScreenPreview final : public QWidget {
public:
    explicit ScreenPreview(QWidget *parent = nullptr);
    void setReading(const Measurement &reading) { reading_ = reading; update(); }
    void setPage(int page) { page_ = page; update(); }
    void setBrightness(int value) { brightness_ = value; update(); }
    void setConnection(bool connected, const QString &disconnected);
    void setPopupText(const QString &text) { popup_ = text; update(); }
    QImage image() const;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    void paintScreen(QPainter &p, const QRectF &target) const;
    Measurement reading_;
    QString disconnected_, popup_;
    bool connected_ = true;
    int page_ = 0;
    int brightness_ = 80;
};
