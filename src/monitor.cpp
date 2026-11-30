#include "monitor.h"
#include "runtime_log.h"
#include "screen_preview.h"
#include "ui.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QDir>
#include <QHBoxLayout>
#include <QListWidget>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSpinBox>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <deque>

namespace {
const std::array<QColor, 4> Colors{QColor("#55c7a2"), QColor("#de8ba8"), QColor("#62b5f2"), QColor("#e0a35c")};
const std::array<QString, 4> Units{QStringLiteral("V"), QStringLiteral("A"), QStringLiteral("W"), QStringLiteral("°C")};
const QStringList PortNames{QStringLiteral("C1"), QStringLiteral("C2"), QStringLiteral("C3"), QStringLiteral("A")};
double temperature(quint16 raw)
{
    static constexpr double table[] = {
        324.899, 308.903, 293.781, 279.483, 265.958, 253.161, 241.049, 229.582, 218.722,
        208.435, 198.687, 189.447, 180.686, 172.377, 164.495, 157.015, 149.914, 143.173,
        136.770, 130.688, 124.908, 119.413, 114.190, 109.222, 104.497, 100.000, 95.720,
        91.646, 87.766, 84.071, 80.550, 77.195, 73.997, 70.947, 68.039, 65.265,
        62.618, 60.092, 57.681, 55.379, 53.180, 51.080, 49.073, 47.155, 45.321,
        43.569, 41.892, 40.289, 38.755, 37.286, 35.881, 34.536, 33.248, 32.014,
        30.832, 29.699, 28.614, 27.573, 26.576, 25.619, 24.701, 23.821, 22.976,
        22.166, 21.388, 20.641, 19.923, 19.234, 18.572, 17.936, 17.325, 16.738,
        16.173, 15.630, 15.108, 14.605, 14.122, 13.657, 13.209, 12.779, 12.364,
        11.965, 11.580, 11.210, 10.853, 10.509, 10.177, 9.858, 9.550, 9.253,
        8.967, 8.691, 8.424, 8.167, 7.919, 7.680, 7.449, 7.226, 7.010,
        6.802, 6.601, 6.407, 6.220, 6.039, 5.864, 5.694, 5.531, 5.373,
        5.220, 5.072, 4.929, 4.790, 4.656, 4.527, 4.401, 4.280, 4.162,
        4.048, 3.938, 3.831, 3.728, 3.628, 3.531, 3.437, 3.346, 3.257,
    };
    const auto resistance = raw / 1000.0 - 5.1;
    const auto *below = std::lower_bound(std::begin(table), std::end(table), resistance, std::greater<double>{});
    if (below == std::end(table))
        return std::size(table) - 1;
    if (below != std::begin(table) && (below[-1] - resistance) < (resistance - *below))
        --below;
    return below - std::begin(table);
}
} // namespace

class TracePlot final : public QWidget {
public:
    TracePlot()
    {
        setMinimumHeight(300);
        setMouseTracking(true);
    }

    void add(const Measurement &point)
    {
        points_.push_back(point);
        if (points_.size() > 10000)
            points_.pop_front();
        if (!paused_)
            update();
    }

    void reset()
    {
        points_.clear();
        frozen_.clear();
        update();
    }

    void setPaused(bool value)
    {
        paused_ = value;
        frozen_ = paused_ ? points_ : std::deque<Measurement>{};
        update();
    }

    void setSeconds(int value) { seconds_ = value; update(); }
    void setSeries(int index, bool value) { enabled_[index] = value; update(); }
    bool paused() const { return paused_; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), QColor("#151a1d"));
        const auto &points = paused_ ? frozen_ : points_;
        const auto end = points.empty() ? 0 : points.back().elapsed;
        const auto start = end - seconds_;
        const auto first = std::lower_bound(points.begin(), points.end(), start,
                              [](const auto &point, double time) { return point.elapsed < time; });
        const int axes = std::count(enabled_.begin(), enabled_.end(), true);
        plotRect_ = QRectF(56, 30, qMax(100, width() - 56 - 25 - qMax(0, axes - 1) * 57), height() - 69);
        p.setFont(QFont("Segoe UI", 8));
        for (int i = 0; i < 7; ++i) {
            const auto x = plotRect_.left() + plotRect_.width() * i / 6;
            p.setPen(QPen(QColor("#30383f"), 1, Qt::DotLine));
            p.drawLine(QPointF(x, plotRect_.top()), QPointF(x, plotRect_.bottom()));
            p.setPen(QColor("#83929c"));
            p.drawText(QRectF(x - 30, plotRect_.bottom() + 10, 60, 18), Qt::AlignCenter,
                       QStringLiteral("%1s").arg(-seconds_ + seconds_ * i / 6));
        }
        for (int i = 0; i < 6; ++i) {
            const auto y = plotRect_.top() + plotRect_.height() * i / 5;
            p.setPen(QPen(QColor("#30383f"), 1, Qt::DotLine));
            p.drawLine(QPointF(plotRect_.left(), y), QPointF(plotRect_.right(), y));
        }
        int axis = 0;
        for (int channel = 0; channel < 4; ++channel) {
            if (!enabled_[channel])
                continue;
            double low = first == points.end() ? 0 : first->value[channel];
            double high = first == points.end() ? 1 : low;
            for (auto it = first; it != points.end(); ++it) {
                low = qMin(low, it->value[channel]);
                high = qMax(high, it->value[channel]);
            }
            constexpr double floors[]{0.015, 0.02, 0.25, 1.0};
            const auto padding = qMax(floors[channel], (high - low) * 0.25);
            low = qMax(0.0, low - padding);
            high += padding;
            const auto x = axis ? plotRect_.right() + 9 + (axis - 1) * 57 : 17;
            p.setPen(Colors[channel]);
            p.drawText(QPointF(x, 18), Units[channel]);
            for (int i = 0; i < 6; ++i) {
                const auto y = plotRect_.top() + plotRect_.height() * i / 5;
                p.drawText(QRectF(axis ? x : 1, y - 9, axis ? 53 : 48, 18),
                           (axis ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter,
                           QString::number(high - (high - low) * i / 5, 'f', channel == 3 ? 1 : high - low < 1 ? 3 : 2));
            }
            QPainterPath line;
            const auto stride = qMax<qsizetype>(1, (points.end() - first) / 1600);
            qsizetype index = 0;
            for (auto it = first; it != points.end(); ++it, ++index) {
                if (index % stride)
                    continue;
                const auto px = plotRect_.left() + (it->elapsed - start) / seconds_ * plotRect_.width();
                const auto py = plotRect_.bottom() - (it->value[channel] - low) / (high - low) * plotRect_.height();
                if (!index)
                    line.moveTo(px, py);
                else
                    line.lineTo(px, py);
            }
            p.setPen(QPen(Colors[channel], 1.8));
            p.drawPath(line);
            ++axis;
        }
        if (cursor_ && plotRect_.contains(*cursor_)) {
            p.setPen(QPen(QColor("#a1b7af"), 1, Qt::DashLine));
            p.drawLine(QPointF(cursor_->x(), plotRect_.top()), QPointF(cursor_->x(), plotRect_.bottom()));
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        cursor_ = event->position();
        const auto &points = paused_ ? frozen_ : points_;
        if (!points.empty() && plotRect_.contains(*cursor_)) {
            const auto offset = (cursor_->x() - plotRect_.left()) / plotRect_.width();
            const auto time = points.back().elapsed - seconds_ * (1 - offset);
            const auto it = std::lower_bound(points.begin(), points.end(), time,
                                [](const auto &point, double target) { return point.elapsed < target; });
            const auto &p = it == points.end() ? points.back() : *it;
            QToolTip::showText(event->globalPosition().toPoint(),
                QStringLiteral("%1 V   %2 A   %3 W   %4 °C").arg(p.value[0], 0, 'f', 4)
                .arg(p.value[1], 0, 'f', 4).arg(p.value[2], 0, 'f', 3).arg(p.value[3], 0, 'f', 1), this);
        }
        update();
    }

    void leaveEvent(QEvent *) override
    {
        cursor_.reset();
        QToolTip::hideText();
        update();
    }

private:
    std::deque<Measurement> points_, frozen_;
    std::array<bool, 4> enabled_{true, true, false, true};
    std::optional<QPointF> cursor_;
    QRectF plotRect_;
    int seconds_ = 60;
    bool paused_ = false;
};

Monitor::Monitor(UiText &ui) : ui_(ui)
{
#ifdef Q_OS_ANDROID
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *recordActions = new QHBoxLayout;
    outer->addLayout(recordActions);
    auto *row = new QHBoxLayout;
    contentRow_ = row;
    outer->addLayout(row);
#else
    auto *row = new QHBoxLayout(this);
#endif
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(12);
    auto *main = new QVBoxLayout;
    main->setSpacing(12);

    QVBoxLayout *chart;
    auto *chartFrame = panel(chart);
    auto *header = new QHBoxLayout;
#ifdef Q_OS_ANDROID
    chartHeader_ = header;
    auto *chartControls = new QHBoxLayout;
    header->addWidget(ui_.label("chart", "heading"), 1);
    header->addLayout(chartControls);
#else
    auto *chartControls = header;
    header->addWidget(ui_.label("chart", "heading"));
    header->addStretch();
#endif
    auto *window = new QComboBox;
    window->addItems({QString(), QString()});
    ui_.watch([=] {
        window->setItemText(0, ui_.get("last60"));
        window->setItemText(1, ui_.get("last180"));
    });
    chartControls->addWidget(window);
    auto *pause = new QPushButton;
    pause->setObjectName(QStringLiteral("pauseButton"));
    auto *legend = new QHBoxLayout;
    static const QStringList series{QStringLiteral("VBUS"), QStringLiteral("IBUS"),
                                    QStringLiteral("PWR"), QStringLiteral("TEMP")};
    plot_ = new TracePlot;
    for (int index = 0; index < 4; ++index) {
        auto *toggle = new QCheckBox(series[index]);
        toggle->setStyleSheet(QStringLiteral("color:%1;").arg(Colors[index].name()));
        toggle->setChecked(index != 2);
        connect(toggle, &QCheckBox::toggled, plot_, [this, index](bool value) { plot_->setSeries(index, value); });
        legend->addWidget(toggle);
    }
    legend->addStretch();
#ifndef Q_OS_ANDROID
    legend->addWidget(ui_.label("auto_range", "muted"));
#endif
    ui_.watch([=] { pause->setText(ui_.get(plot_->paused() ? "resume" : "pause")); });
    connect(pause, &QPushButton::clicked, this, [=] {
        plot_->setPaused(!plot_->paused());
        pause->setText(ui_.get(plot_->paused() ? "resume" : "pause"));
    });
    connect(window, &QComboBox::currentIndexChanged, plot_, [this](int index) { plot_->setSeconds(index ? 180 : 60); });
    chartControls->addWidget(pause);
    chart->addLayout(header);
    chart->addLayout(legend);
#ifdef Q_OS_ANDROID
    chart->addWidget(ui_.label("auto_range", "muted"), 0, Qt::AlignRight);
#endif
    chart->addWidget(plot_, 1);
    main->addWidget(chartFrame, 1);

    QVBoxLayout *session;
    auto *sessionFrame = panel(session);
    auto *sessionRow = new QHBoxLayout;
#ifdef Q_OS_ANDROID
    sessionRow_ = sessionRow;
#endif
    const std::array<const char *, 4> fields{"duration", "charge", "energy", "temperature"};
    for (int i = 0; i < 4; ++i) {
        auto *column = new QVBoxLayout;
        column->addWidget(ui_.label(fields[i], "muted"));
        session_[i] = textLabel();
        session_[i]->setStyleSheet(QStringLiteral("font-family:Consolas;font-size:20px;color:#dbe7e6;"));
        column->addWidget(session_[i]);
        sessionRow->addLayout(column, 1);
    }
    session->addLayout(sessionRow);
    main->addWidget(sessionFrame);

    QVBoxLayout *logs;
    auto *logFrame = panel(logs);
    auto *logHeader = new QHBoxLayout;
    logHeader->addWidget(ui_.label("activity", "heading"));
    logHeader->addStretch();
    logBadge_ = textLabel(QStringLiteral("LIVE"), "muted");
    logHeader->addWidget(logBadge_);
    logs->addLayout(logHeader);
    logs_ = new QListWidget;
    logs_->setMinimumHeight(65);
    logs_->setMaximumHeight(105);
    logs->addWidget(logs_);
    main->addWidget(logFrame);
    row->addLayout(main, 1);

    auto *controls = new QWidget;
    auto *right = new QVBoxLayout(controls);
    right->setContentsMargins(0, 0, 0, 0);
    right->setSpacing(12);
    QVBoxLayout *control;
    auto *controlFrame = panel(control);
    control->addWidget(ui_.label("acquisition", "heading"));
    record_ = new QPushButton;
    record_->setObjectName(QStringLiteral("recordButton"));
    record_->setProperty("primary", true);
    export_ = ui_.button("export");
    export_->setObjectName(QStringLiteral("exportButton"));
#ifdef Q_OS_ANDROID
    recordActions->addWidget(record_, 1);
    recordActions->addWidget(export_, 1);
#else
    control->addWidget(record_);
    control->addWidget(export_);
#endif
    state_ = textLabel({}, "muted");
    control->addWidget(state_);
    control->addWidget(ui_.label("rate", "muted"));
    rate_ = new QComboBox;
    for (const int rate : {1, 10, 50})
        rate_->addItem(QStringLiteral("%1 SPS").arg(rate), rate);
    rate_->setCurrentIndex(1);
    control->addWidget(rate_);

    low_ = new QCheckBox;
    ui_.watch([this] { low_->setText(ui_.get("condition")); });
    control->addWidget(low_);
    threshold_ = new QDoubleSpinBox;
    threshold_->setRange(0, 5000);
    threshold_->setValue(10);
    threshold_->setSuffix(QStringLiteral(" mA"));
    hold_ = new QSpinBox;
    hold_->setRange(1, 600);
    hold_->setValue(10);
    hold_->setSuffix(QStringLiteral(" s"));
    timed_ = new QCheckBox;
    ui_.watch([this] { timed_->setText(ui_.get("timed_stop")); });
    limit_ = new QSpinBox;
    limit_->setRange(1, 86400);
    limit_->setValue(60);
    limit_->setSuffix(QStringLiteral(" s"));
    const auto line = [&](QWidget *label, QWidget *field) {
        auto *l = new QHBoxLayout;
        l->addWidget(label, 1);
        field->setFixedWidth(113);
        l->addWidget(field);
        control->addLayout(l);
    };
    line(ui_.label("low_current", "muted"), threshold_);
    line(ui_.label("hold", "muted"), hold_);
    line(timed_, limit_);
    count_ = textLabel({}, "muted");
    control->addWidget(count_);
    right->addWidget(controlFrame);

    QVBoxLayout *preview;
    auto *previewFrame = panel(preview);
    preview->addWidget(ui_.label("screen_preview", "heading"));
    preview_ = new ScreenPreview;
    preview_->setMinimumHeight(185);
    preview->addWidget(preview_);
    screenButton_ = ui_.button("open_debug");
    deviceButton_ = ui_.button("device_pages");
    preview->addWidget(screenButton_);
    preview->addWidget(deviceButton_);
    right->addWidget(previewFrame);
    right->addStretch();
#ifdef Q_OS_ANDROID
    row->addWidget(controls, 0, Qt::AlignTop);
#else
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(controls);
    scroll->setFixedWidth(280);
    row->addWidget(scroll);
#endif

    connect(record_, &QPushButton::clicked, this, &Monitor::record);
    connect(export_, &QPushButton::clicked, this, &Monitor::exportCsv);
    connect(screenButton_, &QPushButton::clicked, this, [this] { if (openScreen) openScreen(); });
    connect(deviceButton_, &QPushButton::clicked, this, [this] { if (openDevice) openDevice(); });
    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, &Monitor::tick);
    connect(rate_, &QComboBox::currentIndexChanged, this, [this] {
        timer_->start(1000 / rate_->currentData().toInt());
    });
    ui_.watch([this] {
        preview_->setConnection(active_, ui_.get("disconnected"));
        preview_->setPopupText(ui_.get("popup"));
        updateSession();
    });
    timer_->start(100);
}

#ifdef Q_OS_ANDROID
void Monitor::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    const int width = event->size().width();
    contentRow_->setDirection(width >= 720 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    sessionRow_->setDirection(width >= 440 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    chartHeader_->setDirection(width >= 440 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
}
#endif

void Monitor::setMode(bool demo, bool connected)
{
    if (demo_ == demo && active_ == connected)
        return;
    demo_ = demo;
    active_ = connected;
    reset();
    preview_->setVisible(demo);
    preview_->setConnection(connected, ui_.get("disconnected"));
    screenButton_->setVisible(demo);
    deviceButton_->setVisible(!demo);
    logBadge_->setText(demo ? QStringLiteral("DEMO") : QStringLiteral("LIVE"));
    if (!connected && onNoData)
        onNoData();
    if (demo && connected) {
        for (int i = -600; i < 0; ++i)
            plot_->add(demoSample(i / 10.0));
        addActivity(ui_.get("log_ready"));
    }
    tick();
}

void Monitor::setScreenPage(int value)
{
    preview_->setPage(value);
}

void Monitor::setBrightness(int value)
{
    preview_->setBrightness(value);
}

void Monitor::setChannel(int index)
{
    if (index == channel_)
        return;
    channel_ = index;
    stopRecording();
    plot_->reset();
    tick();
}

void Monitor::suspend(bool paused)
{
    paused_ = paused;
    if (paused) {
        stopRecording();
        link_.reset();
        transport_.reset();
        buffer_.clear();
        deviceScan_.invalidate();
    }
    updateSession();
}

void Monitor::reset()
{
    stopRecording();
    link_.reset();
    transport_.reset();
    lastFrame_.invalidate();
    deviceScan_.invalidate();
    buffer_.clear();
    ports_ = {};
    elapsed_.start();
    plot_->reset();
    updateSession();
}

Measurement Monitor::demoSample(double time) const
{
    return demoMeasurement(time, virtual_);
}

void Monitor::tick()
{
    if (paused_ || !active_)
        return;
    const auto time = elapsed_.elapsed() / 1000.0;
    if (demo_) {
        sample(demoSample(time));
        return;
    }
    try {
        if (!link_ && (!deviceScan_.isValid() || deviceScan_.elapsed() >= 1000)) {
            deviceScan_.start();
            if (!transport_)
                transport_ = ota::usbTransport();
            const auto devices = transport_->devices();
            if (devices.size() == 1 && devices.first().mode == ota::Mode::App)
                link_ = transport_->open(devices.first());
        }
        for (int count = 0; link_ && count < 24; ++count) {
            const auto report = link_->read(0);
            if (report.isEmpty())
                break;
            buffer_ += ota::appPayload(report);
            while (true) {
                const auto start = buffer_.indexOf(QByteArrayLiteral("\x55\xb3"));
                if (start < 0) { buffer_ = buffer_.right(1); break; }
                if (start)
                    buffer_.remove(0, start);
                if (buffer_.size() < 3)
                    break;
                if (ota::byte(buffer_, 2) != 0x24) { buffer_.remove(0, 1); continue; }
                if (buffer_.size() < 36)
                    break;
                if (consumeFrame(buffer_.left(36)))
                    lastFrame_.start();
                buffer_.remove(0, 36);
            }
        }
    } catch (const std::exception &) {
        reset();
    }
    if (!lastFrame_.isValid() || lastFrame_.elapsed() > 3000) {
        stopRecording();
        if (onNoData)
            onNoData();
        return;
    }
    double voltage = 0, current = 0, power = 0;
    for (int i = 0; i < 4; ++i) {
        const auto &port = ports_[i];
        if (port.online && (channel_ < 0 || i == channel_)) {
            if (voltage == 0)
                voltage = port.voltage;
            current += port.current;
            power += port.voltage * port.current;
        }
    }
    sample({time, {voltage, current, power, temperature_}});
}

bool Monitor::consumeFrame(const QByteArray &frame)
{
    const auto valueAt = [&](int offset) {
        return ota::byte(frame, 3 + offset) * 256 + ota::byte(frame, 4 + offset);
    };
    const auto mask = ota::byte(frame, 33);
    if (mask & 0xf0)
        return false;
    std::array<Port, 4> ports{};
    constexpr std::array<int, 4> offsets{0, 11, 22, 26};
    for (int i = 0; i < 4; ++i) {
        if (!(mask & (1 << i)))
            continue;
        const auto voltage = valueAt(offsets[i]);
        const auto current = valueAt(offsets[i] + 2);
        if (voltage > 48000 || current > 30000)
            return false;
        ports[i] = {true, voltage / 1000.0, current / 1000.0};
    }
    ports_ = ports;
    temperature_ = temperature(valueAt(31));
    return true;
}

void Monitor::sample(const Measurement &reading)
{
    plot_->add(reading);
    preview_->setReading(reading);
    temperature_ = reading.value[3];
    QStringList details;
    for (int i = 0; i < 4; ++i) {
        if (ports_[i].online)
            details.append(QStringLiteral("%1 %2W").arg(PortNames[i])
                           .arg(ports_[i].voltage * ports_[i].current, 0, 'f', 1));
    }
    if (onSample)
        onSample(reading, details.join(QStringLiteral(" · ")));
    if (csv_.isOpen()) {
        const auto &value = reading.value;
        const auto mode = demo_ ? QStringLiteral("DEMO") : channel_ < 0 ?
            QStringLiteral("REAL-TOTAL") : QStringLiteral("REAL-") + PortNames[channel_];
        if (previous_) {
            const auto dt = qMax(0.0, reading.elapsed - previous_->elapsed);
            duration_ += dt;
            charge_ += (value[1] + previous_->value[1]) * 0.5 * dt / 3600;
            energy_ += (value[2] + previous_->value[2]) * 0.5 * dt / 3600;
        }
        previous_ = reading;
        const auto row = QStringLiteral("%1,%2,%3,%4,%5,%6,%7\r\n")
            .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)).arg(duration_, 0, 'f', 3)
            .arg(value[0], 0, 'f', 5).arg(value[1], 0, 'f', 5).arg(value[2], 0, 'f', 5)
            .arg(value[3], 0, 'f', 3).arg(mode).toUtf8();
        if (csv_.write(row) != row.size() || (++samples_ % 10 == 0 && !csv_.flush())) {
            stopRecording();
            addActivity(ui_.get("io_error"));
        } else if (timed_->isChecked() && duration_ >= limit_->value()) {
            stopRecording();
            addActivity(ui_.get("timed_out"));
        } else if (low_->isChecked() && value[1] * 1000 < threshold_->value()) {
            if (!lowTime_.isValid())
                lowTime_.start();
            if (lowTime_.elapsed() >= hold_->value() * 1000) {
                stopRecording();
                addActivity(ui_.get("low_stopped"));
            }
        } else {
            lowTime_.invalidate();
        }
    }
    updateSession();
}

void Monitor::record()
{
    if (csv_.isOpen()) {
        stopRecording();
        return;
    }
    if (paused_ || !active_ || (!demo_ && (!lastFrame_.isValid() || lastFrame_.elapsed() > 3000)))
        return;
    const auto path = QDir(directory_).filePath(QStringLiteral("ChargeStudio-%1.csv")
                          .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"))));
    const QByteArray header = "\xef\xbb\xbftimestamp_utc,elapsed_s,voltage_V,current_A,power_W,temperature_C,mode\r\n";
    csv_.setFileName(path);
    if (!QDir().mkpath(directory_) || !csv_.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        csv_.write(header) != header.size() || !csv_.flush()) {
        csv_.close();
        studio::logEvent(QStringLiteral("record.failed"));
        addActivity(ui_.get("io_error"));
        return;
    }
    samples_ = 0;
    charge_ = energy_ = duration_ = 0;
    previous_.reset();
    lowTime_.invalidate();
    lastFile_ = path;
    studio::logEvent(QStringLiteral("record.started"), demo_ ? QStringLiteral("demo") : QStringLiteral("usb"));
    addActivity(ui_.get("log_record"));
    updateSession();
}

void Monitor::exportCsv()
{
    if (lastFile_.isEmpty() || !samples_)
        return;
    const auto path = QFileDialog::getSaveFileName(this, ui_.get("export"), lastFile_, QStringLiteral("CSV (*.csv)"));
    if (path.isEmpty() || QFileInfo(path).absoluteFilePath() == QFileInfo(lastFile_).absoluteFilePath())
        return;
    if (csv_.isOpen() && !csv_.flush()) {
        addActivity(ui_.get("io_error"));
        return;
    }
    QFile source(lastFile_);
    if (!source.open(QIODevice::ReadOnly)) {
        addActivity(ui_.get("io_error"));
        return;
    }
    const auto error = saveStudioFile(path, [&source](QIODevice &output) {
        while (!source.atEnd()) {
            const auto chunk = source.read(64 * 1024);
            if (chunk.isEmpty() || output.write(chunk) != chunk.size())
                return false;
        }
        return source.error() == QFileDevice::NoError;
    });
    addActivity(ui_.get(error.isEmpty() ? "log_export" : "io_error"));
}

void Monitor::stopRecording()
{
    if (csv_.isOpen()) {
        csv_.close();
        studio::logEvent(QStringLiteral("record.stopped"), QStringLiteral("samples=%1").arg(samples_));
        addActivity(ui_.get("log_stopped"));
    }
    updateSession();
}

void Monitor::addActivity(const QString &message)
{
    logs_->insertItem(0, QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")) + QStringLiteral("  ") + message);
    while (logs_->count() > 100)
        delete logs_->takeItem(logs_->count() - 1);
}

void Monitor::updateSession()
{
    const auto time = static_cast<int>(duration_);
    session_[0]->setText(QStringLiteral("%1:%2:%3").arg(time / 3600, 2, 10, QLatin1Char('0'))
                         .arg(time / 60 % 60, 2, 10, QLatin1Char('0')).arg(time % 60, 2, 10, QLatin1Char('0')));
    session_[1]->setText(QStringLiteral("%1 Ah").arg(charge_, 0, 'f', 4));
    session_[2]->setText(QStringLiteral("%1 Wh").arg(energy_, 0, 'f', 4));
    session_[3]->setText(QStringLiteral("%1 °C").arg(temperature_, 0, 'f', 1));
    record_->setText(ui_.get(csv_.isOpen() ? "stop" : "record"));
    record_->setEnabled(!paused_ && active_ && (demo_ || (lastFrame_.isValid() && lastFrame_.elapsed() <= 3000)));
    export_->setEnabled(!lastFile_.isEmpty() && samples_);
    state_->setText(QStringLiteral("●  ") + ui_.get(csv_.isOpen() ? "recording" : "not_recording"));
    count_->setText(QStringLiteral("%1: %2").arg(ui_.get("samples_saved")).arg(samples_));
}
