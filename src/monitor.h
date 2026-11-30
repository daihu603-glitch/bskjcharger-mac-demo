#pragma once

#include "measurement.h"
#include "transport.h"

#include <QElapsedTimer>
#include <QFile>
#include <QWidget>
#include <array>
#include <functional>
#include <optional>

class QLabel;
class QPushButton;
class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QSpinBox;
class QTimer;
class QListWidget;
class UiText;
class TracePlot;
class ScreenPreview;
#ifdef Q_OS_ANDROID
class QBoxLayout;
class QResizeEvent;
#endif

class Monitor final : public QWidget {
public:
    explicit Monitor(UiText &ui);
    void suspend(bool paused);
    void setMode(bool demo, bool connected);
    void setChannel(int index);
    void record();
    void exportCsv();
    void setRecordDirectory(const QString &directory) { directory_ = directory; }
    void setVirtual(std::optional<std::pair<double, double>> value) { virtual_ = value; }
    void setScreenPage(int value);
    void setBrightness(int value);
    void addActivity(const QString &message);
    std::function<void(const Measurement &, const QString &)> onSample;
    std::function<void()> onNoData;
    std::function<void()> openScreen;
    std::function<void()> openDevice;

#ifdef Q_OS_ANDROID
protected:
    void resizeEvent(QResizeEvent *event) override;
#endif

private:
#ifdef Q_OS_ANDROID
    QBoxLayout *contentRow_ = nullptr;
    QBoxLayout *sessionRow_ = nullptr;
    QBoxLayout *chartHeader_ = nullptr;
#endif
    void tick();
    void reset();
    void stopRecording();
    bool consumeFrame(const QByteArray &frame);
    void sample(const Measurement &reading);
    Measurement demoSample(double elapsed) const;
    void updateSession();

    UiText &ui_;
    std::unique_ptr<ota::Transport> transport_;
    std::unique_ptr<ota::Link> link_;
    QByteArray buffer_;
    QElapsedTimer lastFrame_, recordTime_, deviceScan_, elapsed_, lowTime_;
    QFile csv_;
    QString directory_, lastFile_;
    int samples_ = 0, channel_ = -1;
    bool paused_ = false, demo_ = false, active_ = false;
    double charge_ = 0, energy_ = 0, duration_ = 0, temperature_ = 0;
    std::optional<Measurement> previous_;
    std::optional<std::pair<double, double>> virtual_;
    QTimer *timer_;
    QLabel *state_, *count_, *logBadge_;
    QPushButton *record_, *export_, *screenButton_, *deviceButton_;
    QComboBox *rate_;
    QCheckBox *timed_, *low_;
    QDoubleSpinBox *threshold_;
    QSpinBox *hold_, *limit_;
    QListWidget *logs_;
    std::array<QLabel *, 4> session_{};
    TracePlot *plot_;
    ScreenPreview *preview_;
    struct Port { bool online; double voltage; double current; };
    std::array<Port, 4> ports_{};
};
