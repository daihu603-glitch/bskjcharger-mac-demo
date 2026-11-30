#include "window.h"
#include "studio_build.h"
#include "studio_brand.h"

#include "package.h"
#include "transport.h"
#include "image.h"
#include "online_release.h"
#include "firmware_catalog.h"
#include "monitor.h"
#include "runtime_log.h"
#include "screen_preview.h"
#include "ui.h"

#ifdef Q_OS_ANDROID
#include "android_usb.h"
#include <QResizeEvent>
#include <QSslSocket>
#include <QTabBar>
#include <QTextEdit>
#endif

#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <exception>
#include <algorithm>
#include <cmath>
#include <vector>

static void initWorkbenchResources()
{
    Q_INIT_RESOURCE(workbench);
}

namespace {

QString offlineCatalogPath()
{
#ifdef Q_OS_ANDROID
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
#else
    const auto directory = QCoreApplication::applicationDirPath();
#endif
    return QDir(directory).filePath(QStringLiteral("archive-catalog.json"));
}

QString errors(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

class MetricCard final : public QFrame {
public:
    MetricCard(QString unit, QColor color) : unit_(std::move(unit)), color_(color)
    {
        setMinimumHeight(90);
        setAccessibleName(unit_);
    }

    void setHeading(const QString &heading, bool english)
    {
        heading_ = heading;
        english_ = english;
        setAccessibleName(heading);
        refresh();
    }

    void setLimit(double limit)
    {
        if (limit_ == limit)
            return;
        limit_ = limit;
        fill_ = ratio();
        refresh();
    }

    void setValue(std::optional<double> value)
    {
        const bool first = !value_;
        value_ = value && std::isfinite(*value) ? value : std::nullopt;
        if (first || !value_)
            fill_ = ratio();
        refresh();
    }

    void animate(double elapsed, double phase)
    {
        if (!isVisible() || (!ratio() && fill_ <= .001))
            return;
        const double target = ratio();
        fill_ += (target - fill_) * (1.0 - std::exp(-elapsed / .12));
        if (std::abs(fill_ - target) < .001)
            fill_ = target;
        phase_ = phase;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF surface = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
        QPainterPath rounded;
        rounded.addRoundedRect(surface, 7, 7);
        painter.fillPath(rounded, color_.darker(300));
        if (fill_ > 0) {
            const qreal edge = surface.left() + surface.width() * fill_;
            painter.save();
            painter.setClipPath(rounded);
            painter.setClipRect(QRectF(surface.topLeft(), QSizeF(edge - surface.left(), surface.height())),
                                Qt::IntersectClip);
            QLinearGradient colorFill(0, 0, edge, 0);
            colorFill.setColorAt(0, color_.darker(135));
            colorFill.setColorAt(1, color_);
            painter.fillRect(rect(), colorFill);
            const qreal glowWidth = qMin(48.0, edge * .38);
            const qreal glow = phase_ * (edge + 2 * glowWidth) - glowWidth;
            QLinearGradient sweep(glow - glowWidth, 0, glow + glowWidth, 0);
            sweep.setColorAt(0, QColor(255, 255, 255, 0));
            sweep.setColorAt(.5, QColor(255, 255, 255, 49));
            sweep.setColorAt(1, QColor(255, 255, 255, 0));
            painter.fillRect(rect(), sweep);
            painter.fillRect(QRectF(edge - 1.5, 0, 1.5, height()), QColor(235, 252, 255, 218));
            painter.restore();
        }
        painter.setPen(color_.darker(160));
        painter.drawPath(rounded);

        constexpr int padding = 12;
        constexpr int gap = 6;
        QFont caption(font());
        caption.setPixelSize(13);
        const QFontMetrics captionSizing(caption);
#ifdef Q_OS_ANDROID
        const bool compact = width() < 134;
#else
        constexpr bool compact = false;
#endif
        const auto status = compact && value_ && limit_ > 0
            ? QString::number(qRound64(100 * qBound(0.0, *value_ / limit_, 1e6))) + QLatin1Char('%')
            : compact ? QString() : limit_ > 0
            ? (value_ ? QString::number(qRound64(100 * qBound(0.0, *value_ / limit_, 1e6))) + QStringLiteral("% · ") : QString())
                + QString::number(limit_, 'f', limit_ == std::floor(limit_) ? 0 : 2) + QLatin1Char(' ') + unit_
            : english_ ? QStringLiteral("No limit set") : QStringLiteral("未配置上限");
        const int statusWidth = captionSizing.horizontalAdvance(status);
        painter.setFont(caption);
        painter.setPen(Qt::white);
        painter.drawText(width() - padding - statusWidth, 22, status);
        caption.setWeight(QFont::DemiBold);
        painter.setFont(caption);
        const auto title = compact ? heading_.section(QLatin1Char(' '), 0, 0) : heading_;
        painter.drawText(padding, 22, QFontMetrics(caption).elidedText(title, Qt::ElideRight,
                         qMax(0, width() - 2 * padding - statusWidth - gap)));

        QFont digits(QStringLiteral("Consolas"));
        digits.setWeight(QFont::DemiBold);
        digits.setPixelSize(52);
        QFont unitFont(font());
        unitFont.setPixelSize(18);
        const int unitWidth = QFontMetrics(unitFont).horizontalAdvance(unit_);
        const auto value = value_ ? QString::number(*value_, 'f', 3) : QStringLiteral("—");
        const int available = qMax(1, width() - 2 * padding - unitWidth - gap);
        while (digits.pixelSize() > 1 && QFontMetrics(digits).horizontalAdvance(value) > available)
            digits.setPixelSize(digits.pixelSize() - 1);
        const QFontMetrics sizing(digits);
        const int baseline = height() - 14;
        painter.setFont(digits);
        painter.drawText(padding, baseline, value);
        painter.setFont(unitFont);
        painter.drawText(padding + sizing.horizontalAdvance(value) + gap, baseline, unit_);
    }

private:
    double ratio() const { return value_ && limit_ > 0 ? qBound(0.0, *value_ / limit_, 1.0) : 0; }

    void refresh()
    {
        const auto limit = limit_ > 0
            ? (english_ ? QStringLiteral("Configured maximum: %1 %2") : QStringLiteral("配置上限：%1 %2")).arg(limit_).arg(unit_)
            : english_ ? QStringLiteral("No limit set") : QStringLiteral("未配置上限");
        const auto reading = value_ ? QStringLiteral("%1 %2").arg(*value_, 0, 'f', 3).arg(unit_) : QStringLiteral("—");
        const auto description = QStringLiteral("%1\n%2\n%3").arg(heading_, reading, limit);
        setToolTip(description);
        setAccessibleDescription(description);
        update();
    }

    const QString unit_;
    const QColor color_;
    QString heading_;
    bool english_ = false;
    std::optional<double> value_;
    double limit_ = 0, fill_ = 0, phase_ = 0;
};

class CropCanvas final : public QWidget {
public:
    CropCanvas()
    {
        setMinimumSize(260, 300);
        setCursor(Qt::OpenHandCursor);
    }

    QImage source;
    QSize target{240, 240};
    QPointF pan;
    bool fill = true;
    int zoom = 100;
    std::function<void()> changed;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor("#171d21"));
        const auto scale = qMin((width() - 36) / double(target.width()), (height() - 36) / double(target.height()));
        const auto size = QSizeF(target) * scale;
        crop_ = QRectF(QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size);
        p.drawImage(crop_, cropImage(source, target, fill, zoom, pan));
        p.setPen(QPen(QColor("#7ba990"), 1.5));
        p.drawRect(crop_);
        p.setPen(QPen(QColor("#b4c4bb50"), 1, Qt::DashLine));
        for (const auto fraction : {1 / 3.0, 2 / 3.0}) {
            const auto x = crop_.left() + size.width() * fraction;
            const auto y = crop_.top() + size.height() * fraction;
            p.drawLine(QPointF(x, crop_.top()), QPointF(x, crop_.bottom()));
            p.drawLine(QPointF(crop_.left(), y), QPointF(crop_.right(), y));
        }
        if (source.isNull()) {
            p.setPen(QColor("#a5b5ac"));
            p.drawText(crop_, Qt::AlignCenter, QStringLiteral("PNG / JPEG / BMP\n%1 × %2").arg(target.width()).arg(target.height()));
        }
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (!source.isNull() && event->button() == Qt::LeftButton) {
            drag_ = event->position();
            startPan_ = pan;
            setCursor(Qt::ClosedHandCursor);
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (drag_) {
            pan = startPan_ + (event->position() - *drag_) * (target.width() / qMax(1.0, crop_.width()));
            changed();
        }
    }

    void mouseReleaseEvent(QMouseEvent *) override
    {
        drag_.reset();
        setCursor(Qt::OpenHandCursor);
    }

private:
    QRectF crop_;
    std::optional<QPointF> drag_;
    QPointF startPan_;
};

QImage sampleImage()
{
    QImage result(480, 360, QImage::Format_RGB32);
    result.fill(QColor("#081c1e"));
    QPainter p(&result);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#164b40"));
    p.drawEllipse(110, -80, 390, 390);
    p.setBrush(QColor("#328c6b"));
    p.drawEllipse(175, -18, 270, 270);
    p.setBrush(QColor("#b0dfb8"));
    p.drawPolygon(QPolygonF{{266, 50}, {193, 178}, {251, 178}, {221, 270}, {332, 127}, {272, 127}});
    p.setPen(QColor("#cce5d9"));
    p.setFont(QFont("Segoe UI", 15, QFont::DemiBold));
    p.drawText(132, 319, QStringLiteral(STUDIO_NAME_EN));
    p.end();
    return result;
}

class Studio final : public QMainWindow {
public:
    Studio(bool demo, bool real, bool smoke)
    {
        setWindowIcon(QIcon(QStringLiteral(STUDIO_ICON_RESOURCE)));
#ifndef Q_OS_ANDROID
        resize(1480, 960);
        setMinimumSize(1120, 780);
#endif
        ui_.setEnglish(settings_.value(QStringLiteral("language"), QStringLiteral("zh")) == QStringLiteral("en"));
        demo_ = demo || (!real && !smoke && settings_.value(QStringLiteral("demo_mode"), false).toBool());
        demoConnected_ = demo_;
        recordDirectory_ = settings_.value(QStringLiteral("record_path"),
            #ifdef Q_OS_ANDROID
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
#else
            QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
#endif
                .filePath(QStringLiteral(STUDIO_EXECUTABLE "/records"))).toString();
        releaseUrl_ = QUrl(settings_.value(QStringLiteral("release_catalog_url"), release::defaultCatalogUrl()).toString(), QUrl::StrictMode);
        buildWorkbench();
        try {
            offlineEntries_ = release::readArchiveCatalog(offlineCatalogPath());
        } catch (const std::exception &error) {
            studio::logEvent(QStringLiteral("ota.offline_catalog_failed"), errors(error));
            statusBar()->showMessage(QStringLiteral("离线归档目录读取失败：") + errors(error), 8000);
        }

        connect(&assetIdentity_, &QFutureWatcher<ota::ProductInfo>::finished, this, [this] {
            const auto identity = assetIdentity_.result();
            if (identity.digest == product_.digest && identity.bootTarget == product_.bootTarget) {
                product_.assetDigest = identity.assetDigest;
                product_.assetSize = identity.assetSize;
            }
            if (identity.assetDigest.size() == 32) statusBar()->clearMessage();
            else statusBar()->showMessage(QStringLiteral("设备未返回有效的在用素材指纹"), 6500);
            setBusy(false);
            syncWorkbench();
        });
        connect(&upgradeCheck_, &QFutureWatcher<CheckResult>::finished, this, [this] {
            const auto result = upgradeCheck_.result();
            if (!result.error.isEmpty()) {
                studio::logEvent(QStringLiteral("ota.package_rejected"));
                setBusy(false);
                progressText_->setText(result.error);
                return;
            }
            if (!result.upgrade.signedTicket.isEmpty() && !boot_) {
                const auto &ticket = result.upgrade.signedTicket;
                const auto issue = ota::signedBootIssue(product_.bootTarget, product_.bootVersion,
                                                        ota::le16(ticket, 8), ota::le16(ticket, 10));
                if (!issue.isEmpty()) {
                    setBusy(false);
                    studio::logEvent(QStringLiteral("ota.boot_incompatible"), issue);
                    progressText_->setText(QStringLiteral("厂商签名通过。") + issue);
                    return;
                }
            }
            auto message = QStringLiteral("安装 APP %1%2？升级期间请保持 USB 和设备供电。")
                .arg(result.upgrade.displayVersion(),
                     result.upgrade.assets.isEmpty() ? QString() : QStringLiteral(" 及配套出厂素材"));
            const auto &target = result.upgrade.target;
            if (target.product) {
                message.prepend(QStringLiteral("目标产品 %1 · %2 口 · %3 × %4\n")
                    .arg(target.product).arg(target.ports).arg(target.width).arg(target.height));
            }
            if (!result.upgrade.keilTarget.isEmpty()) {
                message.prepend((result.upgrade.signedTicket.isEmpty() ? QStringLiteral("EJC 内部验收 · %1\n") :
                                 QStringLiteral("厂商签名已验证 · %1\n")).arg(result.upgrade.keilTarget));
                if (!result.upgrade.archiveBound() && ota::productTargetOffset(result.upgrade.app) < 0)
                    message.prepend(QStringLiteral("此构建缺少 Boot 目标信息，请核对实板 MCU。\n"));
            }
            if (QMessageBox::question(this, QStringLiteral("确认固件升级"), message,
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
                studio::logEvent(QStringLiteral("ota.cancelled"));
                setBusy(false);
                progressText_->setText(QStringLiteral("已取消"));
                return;
            }
            studio::logEvent(QStringLiteral("ota.started"),
                             result.upgrade.displayVersion() + (result.upgrade.assets.isEmpty() ?
                                  QStringLiteral(" app") : QStringLiteral(" app+assets")));
            upgradeWorker_.setFuture(QtConcurrent::run([this, upgrade = result.upgrade] {
                try {
                    auto transport = ota::usbTransport();
                    QString previousPhase;
                    ota::install(*transport, upgrade, [this, &previousPhase](int percent, const QString &phase) {
                        if (phase != previousPhase) {
                            studio::logEvent(QStringLiteral("ota.phase"), phase);
                            previousPhase = phase;
                        }
                        QMetaObject::invokeMethod(this, [this, percent, phase] {
                            progress_->setValue(percent);
                            progressText_->setText(phase);
                        }, Qt::QueuedConnection);
                    });
                    return QString();
                } catch (const std::exception &error) {
                    return errors(error);
                }
            }));
        });
        connect(&upgradeWorker_, &QFutureWatcher<QString>::finished, this, [this] {
            const auto error = upgradeWorker_.result();
            studio::logEvent(error.isEmpty() ? QStringLiteral("ota.succeeded") :
                             QStringLiteral("ota.failed"), error);
            if (!error.isEmpty())
                progressText_->setText(error);
            setBusy(false);
            refreshDevices();
        });
        connect(&backgroundWorker_, &QFutureWatcher<std::pair<QString, bool>>::finished, this, [this] {
            const auto [error, legacyPending] = backgroundWorker_.result();
            studio::logEvent(error.isEmpty() ? (backgroundWriting_ ? QStringLiteral("background.written") :
                             QStringLiteral("background.erased")) : QStringLiteral("background.failed"), error);
            if (legacyPending)
                backgroundRetry_.setRemainingTime(21000);
            backgroundProgress_->hide();
            imageStatus_->setText(error.isEmpty() ? (backgroundWriting_ ? QStringLiteral("背景已写入")
                                        : QStringLiteral("背景已删除")) : error);
            backgroundWriting_ = false;
            setBusy(false);
        });
        studio::logEvent(QStringLiteral("app.started"), QStringLiteral("user"));
        if (demo_ || real || !smoke)
            refreshDevices();
        else
            syncWorkbench();
        if (!demo_ && !smoke && release::isHttps(releaseUrl_))
            refreshCatalog();
    }

    bool captureUi(const QString &directory)
    {
        QDir output(directory);
        if (!QDir().mkpath(directory))
            return false;
        const auto capture = [this, &output](QWidget *page, const char *name) {
            showPage(page);
            QApplication::processEvents();
            return grab().save(output.filePath(QString::fromLatin1(name) + QStringLiteral(".png")));
        };
        if (!demo_) {
            if (!capture(devicePage_, "device") || !capture(firmwarePage_, "firmware-real"))
                return false;
            if (tabs_->isTabVisible(tabs_->indexOf(picturesPage_))) {
                if (!capture(picturesPage_, "images-real"))
                    return false;
                if (backgroundAvailable()) {
                    setBusy(true);
                    backgroundProgress_->setValue(48);
                    backgroundProgress_->show();
                    imageStatus_->setText(QStringLiteral("正在传输背景 · 48%"));
                    const bool captured = capture(picturesPage_, "background-transfer-preview");
                    backgroundProgress_->hide();
                    setBusy(false);
                    if (!captured)
                        return false;
                }
            }
            return true;
        }
        if (!capture(overviewPage_, "desktop-overview") || !capture(firmwarePage_, "firmware") ||
            !capture(screenPage_, "mock-display"))
            return false;
        showPage(picturesPage_);
        sampleButton_->click();
        compress_->click();
        if (!capture(picturesPage_, "images") || !capture(settingsPage_, "settings"))
            return false;
        ui_.setEnglish(true);
        syncWorkbench();
        return capture(overviewPage_, "english-overview");
    }

protected:
    void closeEvent(QCloseEvent *event) override
    {
        if (busy_) {
            event->ignore();
            return;
        }
        monitor_->suspend(true);
        studio::logEvent(QStringLiteral("app.closed"));
        QMainWindow::closeEvent(event);
    }

private:
    struct CheckResult {
        ota::Upgrade upgrade;
        QString error;
    };

    void showPage(QWidget *page)
    {
        const auto index = tabs_->indexOf(page);
        if (index >= 0 && tabs_->isTabVisible(index))
            tabs_->setCurrentIndex(index);
    }

    void addTab(QWidget *page, const char *key)
    {
        const auto index = tabs_->addTab(page, QString());
        ui_.watch([this, index, key] { tabs_->setTabText(index, ui_.get(key)); });
    }

    QAction *action(QMenu *menu, const char *key, const std::function<void()> &trigger)
    {
        auto *item = menu->addAction(QString(), this, trigger);
        ui_.watch([this, item, key] { item->setText(ui_.get(key)); });
        return item;
    }

#ifdef Q_OS_ANDROID
    void resizeEvent(QResizeEvent *event) override
    {
        QMainWindow::resizeEvent(event);
        updateMobileLayout(event->size().width());
    }

    void updateMobileLayout(int width)
    {
        for (const auto &[row, minimum] : mobileRows_)
            row->setDirection(width >= minimum ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
        for (const auto &[widget, normalWidth] : mobileWidths_) {
            widget->setMinimumWidth(0);
            widget->setMaximumWidth(QWIDGETSIZE_MAX);
            if (width >= 740)
                widget->setFixedWidth(normalWidth);
        }
        sidebar_->setVisible(width >= 1050);
        badge_->setVisible(width >= 500);
        mobileNavigation_->setVisible(width < 500);
        tabs_->tabBar()->setVisible(width >= 500);
    }
#endif

    QBoxLayout *adaptiveRow([[maybe_unused]] int minimumWidth)
    {
        auto *row = new QHBoxLayout;
#ifdef Q_OS_ANDROID
        mobileRows_.emplace_back(row, minimumWidth);
#endif
        return row;
    }

    void adaptiveWidth(QWidget *widget, int width)
    {
#ifdef Q_OS_ANDROID
        mobileWidths_.emplace_back(widget, width);
#else
        widget->setFixedWidth(width);
#endif
    }

    void openLogs()
    {
#ifdef Q_OS_ANDROID
        QDialog dialog(this);
        dialog.setWindowTitle(ui_.get("activity"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *log = new QTextEdit(&dialog);
        log->setReadOnly(true);
        log->setPlainText(studio::recentLog(100).join(QLatin1Char('\n')));
        layout->addWidget(log);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.resize(width() - 24, height() * 3 / 4);
        dialog.exec();
#else
        const auto directory = studio::logDirectory();
        if (!QDir().mkpath(directory) || !QDesktopServices::openUrl(QUrl::fromLocalFile(directory)))
            QMessageBox::warning(this, ui_.get("activity"), ui_.get("io_error"));
#endif
    }

    void buildWorkbench()
    {
        auto *base = new QWidget;
        auto *outer = new QVBoxLayout(base);
        outer->setContentsMargins(13, 8, 13, 11);
        outer->setSpacing(11);
        auto *header = new QHBoxLayout;
        auto *brand = textLabel();
        ui_.watch([this, brand] { brand->setAccessibleName(ui_.get("app")); });
        brand->setPixmap(QPixmap(QStringLiteral(STUDIO_LOGO_RESOURCE)).scaledToHeight(30, Qt::SmoothTransformation));
        brand->setStyleSheet(QStringLiteral("background:#fff;border-radius:5px;padding:2px 5px;"));
        header->addWidget(brand);
        header->addStretch();
        badge_ = textLabel({}, "badge");
        header->addWidget(badge_);
        auto *language = new QPushButton(QStringLiteral("中文 / EN"));
        language->setObjectName(QStringLiteral("languageButton"));
        connect(language, &QPushButton::clicked, this, [this] { setLanguage(!ui_.english()); });
        header->addWidget(language);
        connection_ = new QPushButton;
        connection_->setObjectName(QStringLiteral("connectionButton"));
        connect(connection_, &QPushButton::clicked, this, [this] {
            if (busy_)
                return;
            if (demo_) {
                demoConnected_ = !demoConnected_;
                syncWorkbench();
            } else if (connected_) {
                connected_ = false;
                product_ = {};
                serial_.clear();
                syncWorkbench();
            } else {
#ifdef Q_OS_ANDROID
                ota::retryUsbPermission();
#endif
                refreshDevices();
            }
        });
        header->addWidget(connection_);
        outer->addLayout(header);

        auto *body = new QHBoxLayout;
        body->setSpacing(13);
        auto *sideFrame = new QFrame;
        sideFrame->setObjectName(QStringLiteral("sidebar"));
#ifndef Q_OS_ANDROID
        sideFrame->setFixedWidth(193);
#endif
        auto *side = new QVBoxLayout(sideFrame);
        side->setContentsMargins(12, 16, 12, 16);
        auto *sideHead = new QHBoxLayout;
        sideHead->addWidget(ui_.label("devices", "heading"));
        sideHead->addStretch();
#ifdef Q_OS_ANDROID
        auto *refresh = ui_.button("refresh");
#else
        auto *refresh = new QPushButton(QStringLiteral("↻"));
        refresh->setFixedWidth(34);
#endif
        refresh->setFixedHeight(36);
        ui_.watch([=] { refresh->setToolTip(ui_.get("refresh")); });
        connect(refresh, &QPushButton::clicked, this, [this] { if (!busy_) refreshDevices(); });
        sideHead->addWidget(refresh);
        side->addLayout(sideHead);
        tree_ = new QTreeWidget;
        tree_->setHeaderHidden(true);
        tree_->setIndentation(13);
        tree_->setRootIsDecorated(false);
        tree_->setMinimumHeight(130);
        tree_->setMaximumHeight(180);
        treeItem_ = new QTreeWidgetItem(tree_);
        treeItem_->setSelected(true);
        connect(tree_, &QTreeWidget::itemClicked, this, [this] {
            showPage(demo_ ? overviewPage_ : devicePage_);
        });
        side->addWidget(tree_);
        sideStatus_ = textLabel({}, "muted");
        side->addWidget(sideStatus_);
        side->addSpacing(22);
        side->addWidget(ui_.label("device_info", "heading"));
        const std::array<const char *, 5> fields{"model", "serial", "hardware", "firmware_version", "port"};
        for (size_t i = 0; i < fields.size(); ++i) {
            side->addWidget(ui_.label(fields[i], "muted"));
            sideValues_[i] = textLabel();
            sideValues_[i]->setStyleSheet(QStringLiteral("font-size:12px;color:#c0cdd4;padding-bottom:9px;"));
            side->addWidget(sideValues_[i]);
        }
        side->addStretch();
        demoMark_ = textLabel(QStringLiteral("A/B · RGB565 · WPG V0"), "muted");
        side->addWidget(demoMark_);
        side->addWidget(textLabel(QStringLiteral(STUDIO_DISPLAY_VERSION), "muted"));
#ifdef Q_OS_ANDROID
        auto *sidebarScroll = new QScrollArea;
        sidebarScroll->setWidget(sideFrame);
        sidebarScroll->setWidgetResizable(true);
        sidebarScroll->setFixedWidth(193);
        sidebar_ = sidebarScroll;
        body->addWidget(sidebarScroll);
#else
        body->addWidget(sideFrame);
#endif

        auto *work = new QVBoxLayout;
        work->setSpacing(12);
        channels_ = new QWidget;
        auto *channelRow = new QHBoxLayout(channels_);
        channelRow->setContentsMargins(0, 0, 0, 0);
        channelRow->setSpacing(6);
#ifndef Q_OS_ANDROID
        channelRow->addWidget(ui_.label("channel", "muted"));
#endif
        auto *group = new QButtonGroup(this);
        for (int index = 0; index < 5; ++index) {
            const QStringList ports{QString(), QStringLiteral("C1"), QStringLiteral("C2"), QStringLiteral("C3"), QStringLiteral("A")};
            auto *channel = index ? new QPushButton(ports[index]) : ui_.button("total");
            channel->setCheckable(true);
            channel->setChecked(index == 0);
            channel->setFixedHeight(30);
#ifndef Q_OS_ANDROID
            channel->setMinimumWidth(58);
#endif
            channel->setStyleSheet(QStringLiteral(
                "QPushButton{background:#1b2226;color:#c9d5dc;border:1px solid #4b5861;border-radius:5px;"
                "font-size:14px;padding:2px 10px;}QPushButton:hover{border-color:#8bada6;}"
                "QPushButton:checked{background:#56e3ac;color:#08281e;border-color:#7ff0c2;font-weight:700;}"));
            group->addButton(channel, index - 1);
            connect(channel, &QPushButton::clicked, this, [this, index] {
                syncMeterLimits();
                monitor_->setChannel(index - 1);
            });
            channelRow->addWidget(channel);
            channelButtons_[index] = channel;
        }
        meterLimits_ = new QPushButton;
        ui_.watch([this] { meterLimits_->setText(ui_.english() ? QStringLiteral("Meter limits") : QStringLiteral("量程设置")); });
        connect(meterLimits_, &QPushButton::clicked, this, [this] { editMeterLimits(); });
#ifndef Q_OS_ANDROID
        channelRow->addWidget(meterLimits_);
#endif
        channelRow->addStretch();
        work->addWidget(channels_);
#ifdef Q_OS_ANDROID
        work->addWidget(meterLimits_);
#endif
        work->addWidget(metricBar());
        tabs_ = new QTabWidget;
        tabs_->setObjectName(QStringLiteral("mainTabs"));
#ifdef Q_OS_ANDROID
        tabs_->tabBar()->setUsesScrollButtons(true);
        tabs_->tabBar()->setExpanding(false);
        mobileNavigation_ = new QComboBox;
        work->addWidget(mobileNavigation_);
        connect(mobileNavigation_, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (index >= 0)
                tabs_->setCurrentIndex(mobileNavigation_->itemData(index).toInt());
        });
        connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
            const QSignalBlocker block(mobileNavigation_);
            mobileNavigation_->setCurrentIndex(mobileNavigation_->findData(index));
        });
#endif

        devicePage_ = productPage();
        QVBoxLayout *overview;
        overviewPage_ = scrollPage(overview);
        monitor_ = new Monitor(ui_);
        monitor_->setRecordDirectory(recordDirectory_);
        monitor_->onSample = [this](const Measurement &point, const QString &details) {
            for (int i = 0; i < 3; ++i)
                metrics_[i]->setValue(point.value[i]);
            auxTemperature_->setText(QStringLiteral("%1 °C").arg(point.value[3], 0, 'f', 1));
            auxPorts_->setText(details);
            screen_->setReading(point);
        };
        monitor_->onNoData = [this] {
            for (auto *metric : metrics_)
                metric->setValue(std::nullopt);
            auxTemperature_->setText(QStringLiteral("—"));
            auxPorts_->clear();
        };
        monitor_->openScreen = [this] { showPage(screenPage_); };
        monitor_->openDevice = [this] { showPage(devicePage_); };
        overview->addWidget(monitor_, 1);
        firmwarePage_ = upgradePage();
        screenPage_ = buildScreenPage();
        picturesPage_ = imagePage();
        settingsPage_ = buildSettingsPage();
        addTab(devicePage_, "device_pages");
        addTab(overviewPage_, "overview");
        addTab(firmwarePage_, "firmware");
        addTab(screenPage_, "screen");
        addTab(picturesPage_, "pictures_and_background");
        addTab(settingsPage_, "settings");
        work->addWidget(tabs_, 1);
        body->addLayout(work, 1);
        outer->addLayout(body, 1);
        setCentralWidget(base);

        statusLeft_ = textLabel({}, "muted");
        statusRight_ = textLabel({}, "muted");
        statusBar()->addWidget(statusLeft_);
        statusBar()->addPermanentWidget(statusRight_);
#ifdef Q_OS_ANDROID
        statusRight_->hide();
#endif
        auto *file = menuBar()->addMenu(QString());
        auto *tools = menuBar()->addMenu(QString());
        auto *help = menuBar()->addMenu(QString());
        ui_.watch([=] {
            file->setTitle(ui_.get("file"));
            tools->setTitle(ui_.get("tools"));
            help->setTitle(ui_.get("help"));
        });
        recordAction_ = action(file, "record", [this] { if (!busy_) monitor_->record(); });
        action(file, "export", [this] { if (!busy_) monitor_->exportCsv(); });
        file->addSeparator();
        action(file, "quit", [this] { close(); });
        deviceAction_ = action(tools, "device_pages", [this] { showPage(devicePage_); });
        action(tools, "firmware", [this] { showPage(firmwarePage_); });
        screenAction_ = action(tools, "screen", [this] { showPage(screenPage_); });
        picturesAction_ = action(tools, "pictures_and_background", [this] { showPage(picturesPage_); });
        action(tools, "settings", [this] { showPage(settingsPage_); });
        action(help, "about", [this] { showPage(settingsPage_); });
        action(help, "runtime_log", [this] { openLogs(); });
#ifdef Q_OS_ANDROID
        updateMobileLayout(width());
#endif
    }

    QWidget *metricBar()
    {
        metricsBar_ = new QWidget;
#ifdef Q_OS_ANDROID
        auto *metricsLayout = new QBoxLayout(QBoxLayout::TopToBottom, metricsBar_);
        metricsLayout->setContentsMargins(0, 0, 0, 0);
        metricsLayout->setSpacing(5);
        mobileRows_.emplace_back(metricsLayout, 920);
        auto *row = new QHBoxLayout;
        metricsLayout->addLayout(row, 3);
#else
        auto *row = new QHBoxLayout(metricsBar_);
#endif
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(10);
        const std::array<const char *, 3> fields{"voltage", "current", "power"};
        const QStringList shorts{QStringLiteral("VBUS"), QStringLiteral("IBUS"), QStringLiteral("PWR")};
        const QStringList units{QStringLiteral("V"), QStringLiteral("A"), QStringLiteral("W")};
        const QStringList colors{QStringLiteral("#10a977"), QStringLiteral("#e54160"), QStringLiteral("#147eea")};
        for (int i = 0; i < 3; ++i) {
            auto *card = new MetricCard(units[i], QColor(colors[i]));
            metrics_[i] = card;
#ifdef Q_OS_ANDROID
            card->setMinimumHeight(72);
#endif
            ui_.watch([=] { card->setHeading(shorts[i] + QLatin1Char(' ') + ui_.get(fields[i]), ui_.english()); });
            row->addWidget(card, 1);
        }
        auto *animation = new QTimer(metricsBar_);
        animation->setInterval(33);
        connect(animation, &QTimer::timeout, metricsBar_, [this, clock = QElapsedTimer(), previous = qint64{0}]() mutable {
            if (!clock.isValid())
                clock.start();
            const auto now = clock.elapsed();
            const auto delta = qMin(now - previous, qint64{100}) / 1000.0;
            previous = now;
            const double phase = (now % 3400) / 3400.0;
            for (auto *card : metrics_)
                card->animate(delta, phase);
        });
        animation->start();
        QVBoxLayout *aux;
        auto *auxFrame = panel(aux);
        auxFrame->setMinimumWidth(244);
        auxFrame->setMaximumWidth(284);
        aux->setContentsMargins(12, 6, 12, 5);
        aux->setSpacing(1);
        auto *auxHeader = new QHBoxLayout;
        auto *auxHeading = textLabel({}, "muted");
        ui_.watch([=] { auxHeading->setText(QStringLiteral("SUB  /  ") + ui_.get("aux")); });
        auxHeader->addWidget(auxHeading);
        auxTotal_ = textLabel();
        auxTotal_->setStyleSheet(QStringLiteral("font-size:15px;color:#b7dec9;"));
        auxHeader->addWidget(auxTotal_, 0, Qt::AlignRight);
        aux->addLayout(auxHeader);
        auxTemperature_ = textLabel(QStringLiteral("—"));
        auxTemperature_->setStyleSheet(QStringLiteral("font-size:21px;color:#cedde3;"));
        aux->addWidget(auxTemperature_);
        auxPorts_ = textLabel();
        auxPorts_->setStyleSheet(QStringLiteral("font-family:Consolas;font-size:12px;color:#a8bcc6;"));
        aux->addWidget(auxPorts_);
        aux->addWidget(textLabel(QStringLiteral("DP/DM · CC1/CC2   —"), "muted"));
        aux->addStretch();
#ifdef Q_OS_ANDROID
        auxFrame->setMinimumWidth(0);
        auxFrame->setMaximumWidth(QWIDGETSIZE_MAX);
        auxPorts_->setWordWrap(true);
        metricsLayout->addWidget(auxFrame, 1);
#else
        row->addWidget(auxFrame);
#endif
        return metricsBar_;
    }

    QString meterProfile() const
    {
        if (demo_)
            return QStringLiteral("demo");
        if (!connected_ || product_.product != 1)
            return {};
        int channel = 0;
        for (int i = 1; i < 5; ++i) {
            if (channelButtons_[i]->isChecked())
                channel = i;
        }
        return QStringLiteral("meter_limits/%1-%2/%3").arg(product_.product).arg(product_.bootTarget).arg(channel);
    }

    void syncMeterLimits()
    {
        const auto profile = meterProfile();
        const bool changed = profile != activeMeterProfile_;
        activeMeterProfile_ = profile;
        constexpr std::array<double, 3> demoLimits{28, 5, 100};
        for (int i = 0; i < 3; ++i) {
            if (changed)
                metrics_[i]->setValue(std::nullopt);
            metrics_[i]->setLimit(demo_ ? demoLimits[i] : profile.isEmpty() ? 0 :
                settings_.value(profile + QLatin1Char('/') + QString::number(i), 0).toDouble());
        }
    }

    void editMeterLimits()
    {
        const auto profile = meterProfile();
        if (demo_ || profile.isEmpty())
            return;
        QDialog dialog(this);
        const bool english = ui_.english();
        dialog.setWindowTitle(english ? QStringLiteral("Meter limits") : QStringLiteral("量程设置"));
        auto *form = new QFormLayout(&dialog);
        QString channel;
        for (const auto *button : channelButtons_) {
            if (button->isChecked())
                channel = button->text();
        }
        auto *hint = textLabel((english ? QStringLiteral("%1 · Enter the rated limits. Set 0 to leave a limit unset.")
                                        : QStringLiteral("%1 · 填写额定上限。填 0 清除对应上限。")).arg(channel));
        hint->setWordWrap(true);
        form->addRow(hint);
        const std::array<const char *, 3> labels{"voltage", "current", "power"};
        const QStringList units{QStringLiteral(" V"), QStringLiteral(" A"), QStringLiteral(" W")};
        std::array<QDoubleSpinBox *, 3> values{};
        for (int i = 0; i < 3; ++i) {
            auto *value = new QDoubleSpinBox;
            value->setRange(0, 100000);
            value->setSuffix(units[i]);
            value->setValue(settings_.value(profile + QLatin1Char('/') + QString::number(i), 0).toDouble());
            values[i] = value;
            form->addRow(ui_.get(labels[i]), value);
        }
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        form->addRow(buttons);
        if (dialog.exec() != QDialog::Accepted)
            return;
        for (int i = 0; i < 3; ++i)
            settings_.setValue(profile + QLatin1Char('/') + QString::number(i), values[i]->value());
        syncMeterLimits();
    }

    QWidget *productPage()
    {
        QVBoxLayout *layout;
        auto *page = scrollPage(layout);
        QVBoxLayout *info;
        auto *infoFrame = panel(info);
        info->addWidget(ui_.label("device_info", "heading"));
        auto *details = new QGridLayout;
        details->setHorizontalSpacing(16);
        details->setVerticalSpacing(13);
        const std::array<const char *, 7> fields{"model", "firmware_version", "image_id", "output_ports", "panel_resolution", "boot_target", "asset_digest"};
        for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
            details->addWidget(ui_.label(fields[i], "muted"), i, 0);
            productValues_[i] = textLabel(QStringLiteral("—"));
            productValues_[i]->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
#ifdef Q_OS_ANDROID
            productValues_[i]->setWordWrap(true);
            productValues_[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
#endif
            details->addWidget(productValues_[i], i, 1);
        }
        productValues_[2]->setTextInteractionFlags(Qt::TextSelectableByMouse);
        productValues_[6]->setTextInteractionFlags(Qt::TextSelectableByMouse);
        readAssets_ = ui_.button("read_asset_digest");
        connect(readAssets_, &QPushButton::clicked, this, [this] { readArchiveIdentity(true); });
        details->setColumnStretch(1, 1);
        info->addLayout(details);
        info->addWidget(readAssets_, 0, Qt::AlignRight);
        layout->addWidget(infoFrame);
        QVBoxLayout *pages;
        productPages_ = panel(pages);
        pages->addWidget(ui_.label("firmware_pages", "heading"));
        screenPages_ = textLabel();
        screenPages_->setWordWrap(true);
        pages->addWidget(screenPages_);
        pages->addWidget(ui_.label("page_key_hint", "muted"));
        layout->addWidget(productPages_);
        layout->addStretch();
        return page;
    }

    QWidget *upgradePage()
    {
        QVBoxLayout *layout;
        auto *page = scrollPage(layout);
        firmwareNotice_ = textLabel({}, "notice");
        firmwareNotice_->setWordWrap(true);
        layout->addWidget(firmwareNotice_);
        runningVersion_ = textLabel();
        layout->addWidget(runningVersion_);
        auto *row = adaptiveRow(740);
        QVBoxLayout *left;
        auto *leftFrame = panel(left);
        firmwareHeading_ = textLabel({}, "heading");
        left->addWidget(firmwareHeading_);
        auto *resources = new QGridLayout;
        const std::array<const char *, 4> fields{"soc", "mcu", "images", "logo"};
        const QStringList capacities{QStringLiteral("128 KiB"), QStringLiteral("128 KiB"),
                                     QStringLiteral("2.4 MiB"), QStringLiteral("32 KiB")};
        for (int i = 0; i < 4; ++i) {
            auto *box = new QCheckBox;
            box->setChecked(i == 1 || i == 2);
            ui_.watch([=] { box->setText(ui_.get(fields[i]) + QStringLiteral("   /   ") + capacities[i]); });
            resources->addWidget(box, i / 2, i % 2);
            resourceChecks_[i] = box;
        }
        left->addLayout(resources);
        left->addSpacing(18);
        left->addWidget(ui_.label("package", "heading"));
        firmwareFile_ = textLabel();
        firmwareFile_->setWordWrap(true);
        firmwareFile_->setStyleSheet(QStringLiteral("background:#1a2125;padding:18px;border:1px solid #3d4a50;border-radius:5px;"));
        left->addWidget(firmwareFile_);
        auto *buttons = adaptiveRow(390);
        auto *choose = ui_.button("local_package");
        connect(choose, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, ui_.get("choose"), {},
                QStringLiteral("OTA (*.otazip)"));
            if (!path.isEmpty()) {
                firmwarePath_ = path;
                progress_->setValue(0);
                progressText_->setText(ui_.get("idle"));
                syncFirmware();
            }
        });
        buttons->addWidget(choose);
        const auto useDemo = [this] { firmwarePath_.clear(); progress_->reset(); syncFirmware(); };
        demoPackageButton_ = ui_.button("demo_package");
        connect(demoPackageButton_, &QPushButton::clicked, this, useDemo);
        buttons->addWidget(demoPackageButton_);
        left->addLayout(buttons);
        left->addStretch();
        progress_ = new QProgressBar;
        progress_->setRange(0, 100);
        progress_->setMinimumHeight(25);
        progress_->setValue(0);
        left->addWidget(progress_);
        progressText_ = textLabel(ui_.get("idle"));
        progressText_->setWordWrap(true);
        left->addWidget(progressText_);
        simulateError_ = new QCheckBox;
        ui_.watch([this] { simulateError_->setText(ui_.get("simulate_error")); });
        left->addWidget(simulateError_);
        start_ = new QPushButton;
        start_->setObjectName(QStringLiteral("upgradeButton"));
        start_->setProperty("primary", true);
        connect(start_, &QPushButton::clicked, this, [this] { startUpgrade(); });
        left->addWidget(start_);
        row->addWidget(leftFrame, 1);
        firmwareRight_ = new QWidget;
        auto *right = new QVBoxLayout(firmwareRight_);
        adaptiveWidth(firmwareRight_, 300);
        QVBoxLayout *release;
        auto *releaseFrame = panel(release);
        demoReleasePanel_ = releaseFrame;
        release->addWidget(ui_.label("release", "heading"));
        auto *version = textLabel(QStringLiteral("v1.3.0"));
        version->setStyleSheet(QStringLiteral("font-size:30px;color:#b8dec5;"));
        release->addWidget(version);
        release->addWidget(ui_.label("demo_release", "muted"));
        auto *note = ui_.label("release_note");
        note->setWordWrap(true);
        release->addWidget(note);
        auto *chooseDemo = ui_.button("demo_package");
        connect(chooseDemo, &QPushButton::clicked, this, useDemo);
        release->addWidget(chooseDemo);
        right->addWidget(releaseFrame);
        QVBoxLayout *info;
        auto *infoFrame = panel(info);
        demoFirmwareInfo_ = infoFrame;
        info->addWidget(ui_.label("device_info", "heading"));
        auto *grid = new QGridLayout;
        const std::array<const char *, 5> keys{"model", "hardware", "firmware_version", "port", "record_status"};
        const QStringList values{QStringLiteral("BS-TFT-001"), QStringLiteral("1.0"), QStringLiteral("1.2.3"),
                                 QStringLiteral("MOCK USB"), QStringLiteral("App A · DEMO")};
        grid->setVerticalSpacing(13);
        for (int i = 0; i < 5; ++i) {
            grid->addWidget(ui_.label(keys[i], "muted"), i, 0);
            grid->addWidget(textLabel(values[i]), i, 1, Qt::AlignRight);
        }
        info->addLayout(grid);
        right->addWidget(infoFrame);
        right->addWidget(onlinePanel());
        right->addStretch();
        row->addWidget(firmwareRight_);
        layout->addLayout(row, 1);
        return page;
    }

    void syncFirmware()
    {
        firmwareNotice_->setText(ui_.get(demo_ ? "mock_only" : "ota_package_note"));
        firmwareHeading_->setText(ui_.get(demo_ ? "select_resources" : "mcu"));
        runningVersion_->setVisible(!demo_);
        runningVersion_->setText(ui_.get("firmware_version") + QStringLiteral("   ") + sideValues_[3]->text());
        for (auto *check : resourceChecks_)
            check->setVisible(demo_);
        demoPackageButton_->setVisible(demo_);
        simulateError_->setVisible(demo_);
        demoReleasePanel_->setVisible(demo_);
        demoFirmwareInfo_->setVisible(demo_);
        onlineFrame_->setVisible(!demo_);
        syncOnlineReleases();
        firmwareFile_->setText(firmwarePath_.isEmpty() ? (demo_ ? QStringLiteral("bs_tft_v1.3.0_DEMO.bin  /  2.4 MiB")
            : ui_.get("ota_choose")) : QFileInfo(firmwarePath_).fileName());
        start_->setText(ui_.get(demo_ ? "start_upgrade" : "ota_start"));
        start_->setEnabled(demo_ ? demoConnected_ : !firmwarePath_.isEmpty());
    }

    QWidget *onlinePanel()
    {
        QVBoxLayout *layout;
        onlineFrame_ = panel(layout);
        onlineFrame_->setObjectName(QStringLiteral("panel"));
        layout->addWidget(ui_.label("release", "heading"));
        auto *actions = adaptiveRow(760);
        onlineRefresh_ = new QPushButton(QStringLiteral("检查更新"));
        onlineSettings_ = new QPushButton(QStringLiteral("目录地址"));
        actions->addWidget(onlineRefresh_);
        actions->addWidget(onlineSettings_);
        layout->addLayout(actions);
        onlineList_ = new QListWidget;
        onlineList_->setMinimumHeight(92);
        onlineList_->setMaximumHeight(186);
        layout->addWidget(onlineList_);
        onlineDetails_ = textLabel({}, "muted");
        onlineDetails_->setWordWrap(true);
        onlineDetails_->setTextFormat(Qt::PlainText);
        layout->addWidget(onlineDetails_);
        onlineProgress_ = new QProgressBar;
        onlineProgress_->setObjectName(QStringLiteral("onlineDownloadProgress"));
        onlineProgress_->setRange(0, 100);
        onlineProgress_->hide();
        layout->addWidget(onlineProgress_);
        onlineStatus_ = textLabel({}, "muted");
        onlineStatus_->setTextFormat(Qt::PlainText);
        onlineStatus_->setWordWrap(true);
        layout->addWidget(onlineStatus_);
        onlineDownload_ = new QPushButton(QStringLiteral("下载并校验"));
        layout->addWidget(onlineDownload_);
        auto *gate = textLabel({}, "muted");
        gate->setWordWrap(true);
        layout->addWidget(gate);
        connect(onlineList_, &QListWidget::currentRowChanged, this, [this] { updateOnlineSelection(); });
        connect(onlineRefresh_, &QPushButton::clicked, this, [this] { refreshCatalog(); });
        connect(onlineSettings_, &QPushButton::clicked, this, [this] { editReleaseAddress(); });
        connect(onlineDownload_, &QPushButton::clicked, this, [this] { downloadRelease(); });
        ui_.watch([this, gate] {
            onlineRefresh_->setText(ui_.english() ? QStringLiteral("Check updates") : QStringLiteral("检查更新"));
            onlineSettings_->setText(ui_.english() ? QStringLiteral("Catalog URL") : QStringLiteral("目录地址"));
            onlineDownload_->setText(ui_.english() ? QStringLiteral("Download and verify") : QStringLiteral("下载并校验"));
            gate->setText(ui_.english() ? QStringLiteral("ChargeStudio verifies the signature before sending firmware to the device.")
                                        : QStringLiteral("ChargeStudio 验证厂商签名后，将包内组件写入设备。"));
        });
        return onlineFrame_;
    }

    void editReleaseAddress()
    {
        bool accepted = false;
        const auto text = QInputDialog::getText(this, QStringLiteral("在线固件目录"),
            QStringLiteral("发布索引 HTTPS 地址（留空关闭在线目录）"), QLineEdit::Normal,
            releaseUrl_.toString(), &accepted).trimmed();
        if (!accepted)
            return;
        const QUrl candidate(text, QUrl::StrictMode);
        if (!text.isEmpty() && !release::isHttps(candidate)) {
            onlineStatus_->setText(QStringLiteral("请输入有效的 HTTPS 地址"));
            return;
        }
        releaseUrl_ = candidate;
        settings_.setValue(QStringLiteral("release_catalog_url"), text);
        onlineEntries_.clear();
        onlineCatalogLoaded_ = false;
        onlineStatus_->clear();
        onlineProgress_->hide();
        syncOnlineReleases();
        if (!text.isEmpty())
            refreshCatalog();
    }

    bool isAcceptanceCatalog() const
    {
        return !release::defaultCatalogUrl().isEmpty() && releaseUrl_ == QUrl(release::defaultCatalogUrl());
    }

    bool canInstallOnline(const release::Entry &entry) const
    {
        if (demo_ || !connected_ || !entry.name.endsWith(".otazip", Qt::CaseInsensitive)) return false;
        const auto eligible = release::availableFor(onlineEntries_, product_, isAcceptanceCatalog(), offlineEntries_);
        return std::any_of(eligible.cbegin(), eligible.cend(), [&](const auto &item) { return item.digest == entry.digest; });
    }

    void updateOnlineSelection()
    {
        const auto row = onlineList_->currentRow();
        const bool selected = row >= 0 && row < onlineAvailable_.size();
        onlineDownload_->setEnabled(selected && !onlineBusy_ && !busy_);
        onlineRefresh_->setEnabled(release::isHttps(releaseUrl_) && !onlineBusy_ && !busy_);
        onlineSettings_->setEnabled(!onlineBusy_ && !busy_);
        if (!selected) {
            onlineDetails_->clear();
            return;
        }
        const auto &entry = onlineAvailable_[row];
        onlineDownload_->setText(canInstallOnline(entry) ?
            (ui_.english() ? QStringLiteral("Download and install") : QStringLiteral("下载并安装")) :
            (ui_.english() ? QStringLiteral("Download and verify") : QStringLiteral("下载并校验")));
        QStringList components;
        for (const auto &type : entry.components) {
            components.append(type == "mcu_app" ? QStringLiteral("MCU APP") :
                type == "spi_assets" ? QStringLiteral("出厂素材") : QStringLiteral("协议固件"));
        }
        auto details = QStringLiteral("%1 · %2\n最低 Boot %3%4")
            .arg(components.join(QStringLiteral(" + ")), sizeText(entry.size), ota::versionText(entry.minimumBoot),
                 entry.notes.isEmpty() ? QString() : QStringLiteral("\n") + entry.notes);
        if (connected_ && !demo_ && !boot_ && entry.name.endsWith(".otazip", Qt::CaseInsensitive)) {
            const auto issue = ota::signedBootIssue(product_.bootTarget, product_.bootVersion, entry.bootTarget, entry.minimumBoot);
            if (!issue.isEmpty()) details += QStringLiteral("\n") + issue;
            if (!isAcceptanceCatalog() && canInstallOnline(entry)) {
                const auto actual = release::downloadForInstall(entry, onlineAvailable_, product_);
                if (actual.digest != entry.digest)
                    details += QStringLiteral("\n板上素材已匹配，将下载同一归档的 MCU 单包（%1）").arg(sizeText(actual.size));
            }
        }
        onlineDetails_->setText(details);
    }

    void syncOnlineReleases()
    {
        const auto previous = onlineList_->currentRow();
        const auto selected = previous >= 0 && previous < onlineAvailable_.size() ?
            onlineAvailable_[previous].url : QUrl();
        const QSignalBlocker blocker(onlineList_);
        const bool localTest = isAcceptanceCatalog();
        if (localTest && (!connected_ || !product_.bootTarget))
            onlineAvailable_ = onlineEntries_;
        else
            onlineAvailable_ = connected_ && !demo_ ? release::availableFor(onlineEntries_, product_, localTest, offlineEntries_) : QList<release::Entry>();
        onlineList_->clear();
        const bool unknown = connected_ && release::identifyRelease(onlineEntries_ + offlineEntries_, product_).isEmpty() &&
            std::any_of(onlineAvailable_.cbegin(), onlineAvailable_.cend(), [](const auto &e) { return !e.releaseVersion.isEmpty(); });
        int row = unknown && !localTest ? -1 : 0;
        for (int i = 0; i < onlineAvailable_.size(); ++i) {
            const auto &entry = onlineAvailable_[i];
            onlineList_->addItem(QStringLiteral("%1   %2").arg(entry.releaseVersion.isEmpty() ? ota::versionText(entry.version) : QStringLiteral("v") + entry.releaseVersion, entry.name));
            if (entry.url == selected)
                row = i;
        }
        if (!onlineAvailable_.isEmpty())
            onlineList_->setCurrentRow(row);
        if (!onlineBusy_ && onlineCatalogLoaded_) {
            onlineStatus_->setText(localTest ? QStringLiteral("本机验收目录 · %1 个签名包").arg(onlineAvailable_.size()) :
                !connected_ || !product_.product ?
                QStringLiteral("目录已获取；连接可识别的 APP 设备后查看适用版本") :
                unknown ? QStringLiteral("当前发布版本未知，请手动选择兼容包（%1 个）").arg(onlineAvailable_.size()) :
                onlineAvailable_.isEmpty() ? QStringLiteral("没有匹配机型的更新版本") :
                QStringLiteral("找到 %1 个匹配机型的更新版本").arg(onlineAvailable_.size()));
        } else if (!onlineBusy_ && onlineStatus_->text().isEmpty())
            onlineStatus_->setText(!release::isHttps(releaseUrl_) ? QStringLiteral("请设置 HTTPS 目录地址") :
                !connected_ || !product_.product ? QStringLiteral("连接可识别的 APP 设备后查看适用版本") :
                QStringLiteral("检查更新以获取可用版本"));
        updateOnlineSelection();
    }

    void refreshCatalog()
    {
        if (onlineBusy_ || busy_ || demo_ || !release::isHttps(releaseUrl_))
            return;
        onlineBusy_ = true;
        onlineCatalogLoaded_ = false;
        onlineEntries_.clear();
        syncOnlineReleases();
        onlineProgress_->hide();
        onlineStatus_->setText(QStringLiteral("正在获取在线固件目录…"));
        const auto url = releaseUrl_;
        release::getHttps(releaseNetwork_, url, release::CatalogLimit, 20000,
            [this, url](QByteArray data, QString error) {
                if (error.isEmpty()) {
                    try { onlineEntries_ = release::parseCatalog(data, url); }
                    catch (const std::exception &failure) { error = errors(failure); }
                }
                onlineBusy_ = false;
                onlineCatalogLoaded_ = error.isEmpty();
                syncWorkbench();
                readArchiveIdentity();
                if (!error.isEmpty())
                    onlineStatus_->setText(error);
                studio::logEvent(error.isEmpty() ? QStringLiteral("ota.catalog_loaded") : QStringLiteral("ota.catalog_failed"));
            });
    }

    void downloadRelease()
    {
        const auto row = onlineList_->currentRow();
        if (onlineBusy_ || busy_ || row < 0 || row >= onlineAvailable_.size())
            return;
        const auto selected = onlineAvailable_[row];
        const auto directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        const bool install = canInstallOnline(selected);
        const auto entry = install && !isAcceptanceCatalog() ?
            release::downloadForInstall(selected, onlineAvailable_, product_) : selected;
        const auto path = install ? QString() : QFileDialog::getSaveFileName(this, QStringLiteral("保存固件升级包"),
            QDir(directory).filePath(entry.name), QStringLiteral("OTA (*.otazip)"));
        if (!install && path.isEmpty())
            return;
        onlineBusy_ = true;
        updateOnlineSelection();
        onlineProgress_->setValue(0);
        onlineProgress_->show();
        onlineStatus_->setText(entry.digest == selected.digest ? QStringLiteral("正在通过 HTTPS 下载…") :
            QStringLiteral("板上素材已匹配，正在下载同一归档的 MCU 单包…"));
        release::getHttps(releaseNetwork_, entry.url, entry.size, 120000,
            [this, entry, path, install](QByteArray data, QString error) {
                if (error.isEmpty()) {
                    try {
                        auto upgrade = release::verifyPackage(entry, data);
                        if (install) {
                            onlineBusy_ = false;
                            onlineProgress_->setValue(100);
                            onlineStatus_->setText(QStringLiteral("签名包已验证"));
                            setBusy(true);
                            upgradeCheck_.setFuture(QtConcurrent::run([upgrade = std::move(upgrade)]() mutable {
                                return CheckResult{std::move(upgrade), {}};
                            }));
                            return;
                        }
                        const auto saveError = saveStudioFile(path, [&data](QIODevice &output) {
                            return output.write(data) == data.size();
                        });
                        if (!saveError.isEmpty())
                            ota::fail(saveError);
                    } catch (const std::exception &failure) { error = errors(failure); }
                }
                onlineBusy_ = false;
                updateOnlineSelection();
                if (error.isEmpty())
                    onlineProgress_->setValue(100);
                else
                    onlineProgress_->hide();
                onlineStatus_->setText(error.isEmpty() ? QStringLiteral("已保存并校验下载文件") : error);
                studio::logEvent(error.isEmpty() ? QStringLiteral("ota.download_verified") : QStringLiteral("ota.download_failed"));
            }, [this, entry](qsizetype size) {
                onlineProgress_->setValue(static_cast<int>(size * 100 / entry.size));
            });
    }

    QWidget *buildScreenPage()
    {
        QVBoxLayout *layout;
        auto *page = scrollPage(layout);
        auto *note = ui_.label("screen_note", "notice");
        note->setWordWrap(true);
        layout->addWidget(note);
        auto *row = adaptiveRow(740);
        QVBoxLayout *display;
        auto *displayFrame = panel(display);
        display->addWidget(ui_.label("screen_preview", "heading"));
        display->addStretch();
        screen_ = new ScreenPreview;
#ifdef Q_OS_ANDROID
        screen_->setMinimumSize(0, 230);
#else
        screen_->setMinimumSize(320, 320);
#endif
        display->addWidget(screen_);
        display->addWidget(textLabel(QStringLiteral("240 × 240  /  RGB565  /  MOCK FRAME"), "muted"),
                           0, Qt::AlignCenter);
        display->addStretch();
        auto *save = ui_.button("screenshot");
        connect(save, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getSaveFileName(this, ui_.get("screenshot"),
                QStringLiteral("ChargeStudio-screen.png"), QStringLiteral("PNG (*.png)"));
            if (path.isEmpty())
                return;
            const auto error = saveStudioFile(path, [this](QIODevice &output) {
                return screen_->image().save(&output, "PNG");
            });
            if (!error.isEmpty())
                statusBar()->showMessage(ui_.get("io_error"), 5000);
        });
        display->addWidget(save);
        row->addWidget(displayFrame, 1);
        QVBoxLayout *controls;
        auto *controlsFrame = panel(controls);
        adaptiveWidth(controlsFrame, 340);
        controls->addWidget(ui_.label("screen_controls", "heading"));
        auto *grid = new QGridLayout;
        auto *group = new QButtonGroup(this);
        const std::array<const char *, 4> pages{"home", "protocol_page", "popup", "black"};
        for (int i = 0; i < 4; ++i) {
            auto *button = ui_.button(pages[i]);
            button->setCheckable(true);
            button->setChecked(i == 0);
            button->setStyleSheet(QStringLiteral("QPushButton:checked{color:#b5e4cb;background:#344b3f;border-color:#6d947a;}"));
            group->addButton(button, i);
            connect(button, &QPushButton::clicked, screen_, [=] {
                screen_->setPage(i);
                monitor_->setScreenPage(i);
            });
            grid->addWidget(button, i / 2, i % 2);
        }
        controls->addLayout(grid);
        controls->addSpacing(12);
        controls->addWidget(ui_.label("brightness", "muted"));
        auto *brightness = new QHBoxLayout;
        auto *slider = new QSlider(Qt::Horizontal);
        slider->setRange(10, 100);
        slider->setValue(80);
        auto *percent = textLabel(QStringLiteral("80%"));
        connect(slider, &QSlider::valueChanged, screen_, [=](int value) {
            screen_->setBrightness(value);
            monitor_->setBrightness(value);
            percent->setText(QStringLiteral("%1%").arg(value));
        });
        brightness->addWidget(slider);
        brightness->addWidget(percent);
        controls->addLayout(brightness);
        controls->addSpacing(18);
        controls->addWidget(ui_.label("virtual", "heading"));
        auto *values = new QHBoxLayout;
        auto *voltage = new QDoubleSpinBox;
        voltage->setRange(0, 48);
        voltage->setValue(20);
        voltage->setSuffix(QStringLiteral(" V"));
        auto *current = new QDoubleSpinBox;
        current->setRange(0, 5);
        current->setValue(3);
        current->setSuffix(QStringLiteral(" A"));
        values->addWidget(voltage);
        values->addWidget(current);
        controls->addLayout(values);
        auto *apply = ui_.button("apply", true);
        auto *restore = ui_.button("restore");
        connect(apply, &QPushButton::clicked, monitor_, [=] { monitor_->setVirtual(std::pair{voltage->value(), current->value()}); });
        connect(restore, &QPushButton::clicked, monitor_, [this] { monitor_->setVirtual(std::nullopt); });
        controls->addWidget(apply);
        controls->addWidget(restore);
        controls->addStretch();
        row->addWidget(controlsFrame);
        layout->addLayout(row, 1);
        return page;
    }

    QWidget *buildSettingsPage()
    {
        QVBoxLayout *layout;
        auto *page = scrollPage(layout);
        auto *row = adaptiveRow(740);
        QVBoxLayout *settings;
        auto *settingsFrame = panel(settings);
        settings->addWidget(ui_.label("settings", "heading"));
        settings->addWidget(ui_.label("language", "heading"));
        settings->addWidget(ui_.label("language_desc", "muted"));
        languageChoice_ = new QComboBox;
        languageChoice_->addItems({QStringLiteral("简体中文"), QStringLiteral("English")});
        languageChoice_->setCurrentIndex(ui_.english() ? 1 : 0);
        connect(languageChoice_, &QComboBox::currentIndexChanged, this, [this](int item) { setLanguage(item == 1); });
        settings->addWidget(languageChoice_);
        settings->addSpacing(15);
        auto *demo = new QCheckBox;
        demo->setChecked(demo_);
        ui_.watch([=] { demo->setText(ui_.get("demo_mode_setting")); });
        connect(demo, &QCheckBox::toggled, this, [this](bool value) {
            demo_ = value;
            demoConnected_ = value;
            settings_.setValue(QStringLiteral("demo_mode"), value);
            firmwarePath_.clear();
            progress_->setValue(0);
            progressText_->setText(ui_.get("idle"));
            refreshDevices();
        });
        settings->addWidget(demo);
        auto *demoNote = ui_.label("demo_mode_note", "muted");
        demoNote->setWordWrap(true);
        settings->addWidget(demoNote);
        settings->addSpacing(15);
        settings->addWidget(ui_.label("record_path", "heading"));
        auto *path = textLabel(QDir::toNativeSeparators(recordDirectory_), "muted");
        path->setWordWrap(true);
        path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        settings->addWidget(path);
        auto *browse = ui_.button("browse");
        connect(browse, &QPushButton::clicked, this, [=] {
            const auto directory = QFileDialog::getExistingDirectory(this, ui_.get("record_path"), recordDirectory_);
            if (!directory.isEmpty()) {
                recordDirectory_ = directory;
                path->setText(QDir::toNativeSeparators(directory));
                monitor_->setRecordDirectory(directory);
                settings_.setValue(QStringLiteral("record_path"), directory);
            }
        });
        settings->addWidget(browse);
#ifdef Q_OS_ANDROID
        auto *importCatalog = new QPushButton;
        ui_.watch([this, importCatalog] {
            importCatalog->setText(ui_.english() ? QStringLiteral("Import archive catalog")
                                                 : QStringLiteral("导入离线归档目录"));
        });
        connect(importCatalog, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, ui_.get("choose"), {}, QStringLiteral("JSON (*.json)"));
            if (path.isEmpty())
                return;
            try {
                const auto data = ota::readLimited(path, 4 * 1024 * 1024);
                auto entries = release::parseArchiveCatalog(data);
                const auto destination = offlineCatalogPath();
                if (!QDir().mkpath(QFileInfo(destination).absolutePath()))
                    ota::fail(ui_.get("io_error"));
                const auto error = saveStudioFile(destination, [&data](QIODevice &output) {
                    return output.write(data) == data.size();
                });
                if (!error.isEmpty())
                    ota::fail(error);
                offlineEntries_ = std::move(entries);
                syncWorkbench();
                statusBar()->showMessage(ui_.get("saved"), 5000);
            } catch (const std::exception &error) {
                statusBar()->showMessage(errors(error), 5000);
            }
        });
        settings->addWidget(importCatalog);
#endif
        settings->addSpacing(15);
        settings->addWidget(ui_.label("privacy", "heading"));
        auto *privacy = ui_.label("privacy_note", "muted");
        privacy->setWordWrap(true);
        settings->addWidget(privacy);
        settings->addStretch();
        row->addWidget(settingsFrame, 1);
        QVBoxLayout *about;
        auto *aboutFrame = panel(about);
        about->addWidget(ui_.label("about", "heading"));
        auto *title = ui_.label("app");
        title->setStyleSheet(QStringLiteral("font-size:26px;color:#b7ddc5;"));
        about->addWidget(title);
        about->addWidget(textLabel(QStringLiteral(STUDIO_DISPLAY_VERSION " · " STUDIO_BUILD_REVISION), "muted"));
#ifdef Q_OS_ANDROID
        auto *note = textLabel();
        ui_.watch([this, note] {
            note->setText(ui_.english() ? QStringLiteral("Android workbench with USB Host support.")
                                       : QStringLiteral("Android 工作台，支持通过 USB Host 连接充电器。"));
        });
#else
        auto *note = ui_.label("about_note");
#endif
        note->setWordWrap(true);
        about->addWidget(note);
        about->addSpacing(18);
        about->addWidget(ui_.label("update", "heading"));
        auto *update = ui_.label("update_note");
        update->setWordWrap(true);
        about->addWidget(update);
        auto *check = ui_.button("check_update");
        connect(check, &QPushButton::clicked, this, [this] { statusBar()->showMessage(ui_.get("latest"), 5000); });
        about->addWidget(check);
        auto *logs = ui_.button("runtime_log");
        connect(logs, &QPushButton::clicked, this, [this] { openLogs(); });
        about->addWidget(logs);
        about->addStretch();
        row->addWidget(aboutFrame, 1);
        layout->addLayout(row, 1);
        return page;
    }

    void setLanguage(bool english)
    {
        ui_.setEnglish(english);
        const QSignalBlocker block(languageChoice_);
        languageChoice_->setCurrentIndex(english ? 1 : 0);
        settings_.setValue(QStringLiteral("language"), english ? QStringLiteral("en") : QStringLiteral("zh"));
        syncWorkbench();
    }

    QWidget *imagePage()
    {
        QVBoxLayout *layout;
        auto *page = scrollPage(layout);
        pictureNotice_ = textLabel({}, "notice");
        pictureNotice_->setWordWrap(true);
        layout->addWidget(pictureNotice_);
        auto *row = adaptiveRow(740);
        QVBoxLayout *crop;
        auto *cropFrame = panel(crop);
        auto *toolbar = adaptiveRow(410);
        cropHeading_ = textLabel({}, "heading");
        toolbar->addWidget(cropHeading_);
        toolbar->addStretch();
        auto *open = ui_.button("import_image");
        sampleButton_ = ui_.button("sample_image");
        toolbar->addWidget(open);
        toolbar->addWidget(sampleButton_);
        crop->addLayout(toolbar);
        canvas_ = new CropCanvas;
#ifdef Q_OS_ANDROID
        canvas_->setMinimumWidth(0);
#endif
        canvas_->changed = [this] { invalidatePicture(); };
        crop->addWidget(canvas_, 1);
        auto *tools = adaptiveRow(410);
        auto *fit = ui_.button("fit");
        auto *fill = ui_.button("fill");
        auto *reset = ui_.button("reset");
        tools->addWidget(fit);
        tools->addWidget(fill);
        tools->addWidget(reset);
        tools->addWidget(ui_.label("zoom", "muted"));
        zoom_ = new QSlider(Qt::Horizontal);
        zoom_->setRange(50, 300);
        zoom_->setValue(100);
        tools->addWidget(zoom_, 1);
        crop->addLayout(tools);
        crop->addWidget(ui_.label("crop_help", "muted"));
        sourceLabel_ = textLabel(QStringLiteral("PNG / JPEG / BMP"), "muted");
        crop->addWidget(sourceLabel_);
        compress_ = new QPushButton;
        compress_->setObjectName(QStringLiteral("compressButton"));
        compress_->setProperty("primary", true);
        crop->addWidget(compress_);
        row->addWidget(cropFrame, 1);

        QVBoxLayout *result;
        auto *resultFrame = panel(result);
        adaptiveWidth(resultFrame, 310);
        previewHeading_ = textLabel({}, "heading");
        result->addWidget(previewHeading_);
        preview_ = textLabel();
        preview_->setAlignment(Qt::AlignCenter);
        preview_->setWordWrap(true);
        preview_->setStyleSheet(QStringLiteral("background:#0a0e10;border:1px solid #53665b;border-radius:5px;color:#a3b4aa;"));
        result->addWidget(preview_, 0, Qt::AlignCenter);
        slotRow_ = new QWidget;
        auto *slot = new QHBoxLayout(slotRow_);
        slot->setContentsMargins(0, 0, 0, 0);
        slot->addWidget(ui_.label("bg_slot", "muted"));
        slotChoice_ = new QComboBox;
        for (int kib : {32, 64, 128, 256, 512})
            slotChoice_->addItem(QStringLiteral("%1 KiB").arg(kib), kib * 1024);
        slotChoice_->setCurrentIndex(2);
        slot->addWidget(slotChoice_, 1);
        result->addWidget(slotRow_);
        auto *details = new QGridLayout;
        details->setHorizontalSpacing(16);
        details->setVerticalSpacing(13);
        const std::array<const char *, 6> fields{"source_size", "output_size", "raw_size",
                                                 "encoded_size", "slot_size", "remaining"};
        for (int i = 0; i < 6; ++i) {
            pictureFields_[i] = ui_.label(fields[i], "muted");
            pictureValues_[i] = textLabel(QStringLiteral("—"));
            pictureValues_[i]->setAlignment(Qt::AlignRight);
            details->addWidget(pictureFields_[i], i, 0);
            details->addWidget(pictureValues_[i], i, 1);
        }
        details->setColumnStretch(1, 1);
        result->addLayout(details);
        imageStatus_ = textLabel({}, "muted");
        imageStatus_->setWordWrap(true);
        result->addWidget(imageStatus_);
        saveWpg_ = ui_.button("download_wpg");
        saveWpg_->setObjectName(QStringLiteral("saveWpgButton"));
        result->addWidget(saveWpg_);
        backgroundProgress_ = new QProgressBar;
        backgroundProgress_->setObjectName(QStringLiteral("backgroundProgress"));
        backgroundProgress_->setRange(0, 100);
        backgroundProgress_->setTextVisible(false);
        backgroundProgress_->hide();
        result->addWidget(backgroundProgress_);
        writeWpg_ = new QPushButton;
        writeWpg_->setProperty("primary", true);
        result->addWidget(writeWpg_);
        eraseWpg_ = ui_.button("bg_erase");
        result->addWidget(eraseWpg_);
        pictureHint_ = textLabel({}, "muted");
        pictureHint_->setWordWrap(true);
        result->addWidget(pictureHint_);
        result->addStretch();
        row->addWidget(resultFrame);
        layout->addLayout(row, 1);

        connect(open, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, ui_.get("import_image"), {},
                QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp)"));
            if (path.isEmpty())
                return;
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const auto size = reader.size();
            const auto bytes = QFileInfo(path).size();
            if (bytes > 20 * 1024 * 1024 || size.isEmpty() || qint64(size.width()) * size.height() > 16000000) {
                imageStatus_->setText(ui_.get("big_image"));
                return;
            }
            auto image = reader.read();
            if (image.isNull()) {
                imageStatus_->setText(reader.errorString());
                return;
            }
            loadPicture(std::move(image), QFileInfo(path).fileName(), bytes);
        });
        connect(sampleButton_, &QPushButton::clicked, this, [this] {
            auto sample = sampleImage();
            QBuffer buffer;
            buffer.open(QIODevice::WriteOnly);
            sample.save(&buffer, "PNG");
            loadPicture(std::move(sample), QStringLiteral("charge-studio-sample.png"), buffer.size());
        });
        connect(fit, &QPushButton::clicked, this, [this] { canvas_->fill = false; resetCrop(); });
        connect(fill, &QPushButton::clicked, this, [this] { canvas_->fill = true; resetCrop(); });
        connect(reset, &QPushButton::clicked, this, &Studio::resetCrop);
        connect(zoom_, &QSlider::valueChanged, this, [this](int zoom) {
            canvas_->zoom = zoom;
            invalidatePicture();
        });
        connect(compress_, &QPushButton::clicked, this, &Studio::renderImage);
        connect(slotChoice_, &QComboBox::currentIndexChanged, this, &Studio::updatePictureData);
        connect(saveWpg_, &QPushButton::clicked, this, [this] {
            QFileDialog dialog(this, ui_.get("download_wpg"));
            dialog.setAcceptMode(QFileDialog::AcceptSave);
            dialog.setNameFilter(QStringLiteral("WPG (*.wpg)"));
            dialog.setDefaultSuffix(QStringLiteral("wpg"));
            if (dialog.exec() != QDialog::Accepted)
                return;
            const auto error = saveStudioFile(dialog.selectedFiles().constFirst(), [this](QIODevice &output) {
                return output.write(wpg_) == wpg_.size();
            });
            imageStatus_->setText(error.isEmpty() ? ui_.get("saved") : error);
        });
        connect(writeWpg_, &QPushButton::clicked, this, [this] {
            if (demo_) {
                imageStatus_->setText(ui_.get("written"));
                monitor_->addActivity(ui_.get("written"));
            } else {
                changeBackground(true);
            }
        });
        connect(eraseWpg_, &QPushButton::clicked, this, [this] { changeBackground(false); });
        return page;
    }

    bool backgroundAvailable() const
    {
        return !demo_ && connected_ && (product_.product == 1 || product_.product == 3);
    }

    void syncPictures()
    {
        const QSize target = demo_ ? QSize(240, 240) : product_.screen.isValid() ? product_.screen : QSize(240, 240);
        const bool changed = canvas_->target != target;
        canvas_->target = target;
        const bool background = backgroundAvailable();
        auto note = ui_.get(demo_ ? "picture_note" : background ? "bgtest_note" : "local_image_note");
        note.replace(QStringLiteral("{w}"), QString::number(target.width()));
        note.replace(QStringLiteral("{h}"), QString::number(target.height()));
        note.replace(QStringLiteral("{cap}"), QStringLiteral("32.00 KiB"));
        pictureNotice_->setText(note);
        cropHeading_->setText(ui_.get(background ? "bg_crop" : "crop"));
        previewHeading_->setText(ui_.get(background ? "bg_preview" : "decoded_preview"));
        compress_->setText(ui_.get(background ? "bg_generate" : "compress"));
        writeWpg_->setText(ui_.get(demo_ ? "write_asset" : "bg_push"));
        writeWpg_->setVisible(demo_ || background);
        eraseWpg_->setVisible(background);
        slotRow_->setVisible(background);
        pictureFields_[4]->setVisible(!background);
        pictureValues_[4]->setVisible(!background);
        pictureHint_->setText(ui_.get(background ? "bg_push_note" : "compressed_big"));
        preview_->setFixedSize(background ? target : target.scaled(176, 176, Qt::KeepAspectRatio));
        if (changed)
            resetCrop();
        else
            updatePictureData();
    }

    void loadPicture(QImage image, const QString &name, qint64 size)
    {
        canvas_->source = std::move(image);
        sourceLabel_->setText(name);
        sourceBytes_ = size;
        resetCrop();
    }

    void resetCrop()
    {
        const QSignalBlocker block(zoom_);
        zoom_->setValue(100);
        canvas_->zoom = 100;
        canvas_->pan = {};
        invalidatePicture();
    }

    void invalidatePicture()
    {
        wpg_.clear();
        canvas_->update();
        updatePictureData();
    }

    void updatePictureData()
    {
        const auto target = canvas_->target;
        const bool background = backgroundAvailable();
        const int capacity = demo_ ? 32 * 1024 : background ? slotChoice_->currentData().toInt() : 0;
        const bool encoded = !wpg_.isEmpty();
        const bool fits = !capacity || wpg_.size() <= capacity;
        if (!encoded)
            preview_->setText(ui_.get(background ? "bg_not_encoded" : "not_encoded"));
        pictureValues_[0]->setText(sizeText(sourceBytes_));
        pictureValues_[1]->setText(QStringLiteral("%1 × %2 px").arg(target.width()).arg(target.height()));
        pictureValues_[2]->setText(sizeText(qint64(target.width()) * target.height() * 2));
        pictureValues_[3]->setText(sizeText(encoded ? wpg_.size() : -1));
        pictureValues_[4]->setText(capacity ? sizeText(capacity) + (demo_ ? QStringLiteral(" · DEMO") : QString()) : QStringLiteral("—"));
        pictureValues_[5]->setText(encoded && capacity ? sizeText(qMax<qint64>(0, capacity - wpg_.size())) : QStringLiteral("—"));
        imageStatus_->setText(ui_.get(encoded ? !fits ? "over_capacity" : background ? "bg_ready" :
            demo_ ? "unverified" : "local_preview_ready" : canvas_->source.isNull() ?
            background ? "bg_pending" : demo_ ? "demo_budget" : "not_encoded" : "stale"));
        compress_->setEnabled(!canvas_->source.isNull());
        saveWpg_->setEnabled(encoded);
        writeWpg_->setEnabled(encoded && fits && (demo_ ? demoConnected_ : wpg_.size() <= 128 * 1024 - 16));
    }

    void renderImage()
    {
        if (canvas_->source.isNull())
            return;
        try {
            const auto result = makeWpg(canvas_->source, canvas_->target, canvas_->fill, canvas_->zoom, canvas_->pan);
            wpg_ = result.data;
            preview_->setPixmap(QPixmap::fromImage(result.preview.scaled(preview_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
            updatePictureData();
            monitor_->addActivity(ui_.get("encoded"));
        } catch (const std::exception &error) {
            imageStatus_->setText(errors(error));
        }
    }

    void changeBackground(bool write)
    {
        if (!backgroundRetry_.hasExpired()) {
            imageStatus_->setText(backgroundWait());
            return;
        }
        if (!write && QMessageBox::question(this, QStringLiteral("删除背景"),
                QStringLiteral("删除当前设备的自定义背景？")) != QMessageBox::Yes)
            return;
        backgroundWriting_ = write;
        if (write)
            studio::logEvent(QStringLiteral("background.started"),
                             QStringLiteral("%1x%2 bytes=%3 crc32=%4")
                             .arg(canvas_->target.width()).arg(canvas_->target.height()).arg(wpg_.size())
                             .arg(ota::crc(wpg_), 8, 16, QLatin1Char('0')));
        setBusy(true);
        backgroundProgress_->setValue(0);
        backgroundProgress_->setVisible(write);
        imageStatus_->setText(write ? QStringLiteral("准备写入背景") : QStringLiteral("正在删除背景"));
        backgroundWorker_.setFuture(QtConcurrent::run([this, write, data = wpg_,
                                                       size = canvas_->target] {
            bool legacyPending = false;
            try {
                auto transport = ota::usbTransport();
                if (write) {
                    ota::writeBackground(*transport, data, size, [this](int percent, const QString &phase) {
                        QMetaObject::invokeMethod(this, [this, percent, phase] {
                            if (!backgroundWriting_)
                                return;
                            backgroundProgress_->setValue(percent);
                            imageStatus_->setText(QStringLiteral("%1 · %2%").arg(phase).arg(percent));
                        }, Qt::QueuedConnection);
                    }, &legacyPending);
                } else {
                    ota::eraseBackground(*transport, size);
                }
                return std::pair{QString(), false};
            } catch (const std::exception &error) {
                return std::pair{errors(error), legacyPending};
            }
        }));
    }

    QString backgroundWait() const
    {
        return QStringLiteral("上一笔背景传输可能仍在接收，请等待 %1 秒")
            .arg((backgroundRetry_.remainingTime() + 999) / 1000);
    }

    void refreshDevices()
    {
        if (demo_) {
            syncWorkbench();
            return;
        }
        monitor_->suspend(true);
        connected_ = false;
        boot_ = false;
        product_ = {};
        serial_.clear();
        try {
            const auto transport = ota::usbTransport();
            const auto devices = transport->devices();
            studio::logEvent(QStringLiteral("usb.scan"), QStringLiteral("devices=%1").arg(devices.size()));
            if (devices.size() > 1)
                statusBar()->showMessage(ui_.get("multiple_devices"), 6500);
            if (devices.size() == 1) {
                const auto &device = devices.first();
                boot_ = device.mode == ota::Mode::Boot;
                serial_ = device.serial;
                if (!boot_) {
                    if (const auto link = transport->open(device)) {
                        connected_ = true;
                        product_ = ota::inspectProduct(*link);
                        if (!product_.digest.isEmpty()) {
                            const auto known = ota::lookupProduct(product_.digest);
                            if (known.product) {
                                if (product_.product && (known.product != product_.product || known.ports != product_.ports ||
                                    known.screen != product_.screen || known.version != product_.version))
                                    ota::fail(QStringLiteral("实板信息与固件索引不一致"));
                                product_ = {known.digest, known.version, known.product, known.ports, known.screen,
                                            product_.bootTarget, product_.bootVersion};
                            }
                        }
                    }
                }
            }
        } catch (const std::exception &error) {
            product_ = {};
            studio::logEvent(QStringLiteral("usb.scan_failed"));
            statusBar()->showMessage(errors(error), 6500);
        }
        monitor_->suspend(false);
        syncWorkbench();
#ifdef Q_OS_ANDROID
        if (ota::usbPermissionPending()) {
            statusBar()->showMessage(QStringLiteral("请在 Android 对话框中允许 USB 访问"), 2500);
            if (!permissionPoll_) {
                permissionPoll_ = true;
                QTimer::singleShot(450, this, [this] {
                    permissionPoll_ = false;
                    if (!busy_ && !demo_)
                        refreshDevices();
                });
            }
        }
#endif
        readArchiveIdentity();
    }

    void readArchiveIdentity(bool requested = false)
    {
        if (!connected_ || demo_ || busy_ || product_.digest.size() != 32 || (!requested && !product_.assetDigest.isEmpty())) return;
        const auto candidates = onlineEntries_ + offlineEntries_;
        const bool possible = std::any_of(candidates.cbegin(), candidates.cend(), [this](const auto &entry) {
            return entry.bootTarget == product_.bootTarget && (entry.appDigest == product_.digest ||
                (!entry.url.isEmpty() && !entry.assetDigest.isEmpty() && entry.components.contains("spi_assets")));
        });
        if (!requested && !possible) return;
        if (requested) {
            product_.assetDigest.clear();
            product_.assetSize = 0;
            syncWorkbench();
        }
        statusBar()->showMessage(QStringLiteral("正在核对设备在用素材，匹配归档版本…"));
        setBusy(true);
        assetIdentity_.setFuture(QtConcurrent::run([expected = product_, serial = serial_]() -> ota::ProductInfo {
            try {
                auto transport = ota::usbTransport();
                const auto devices = transport->devices();
                if (devices.size() == 1 && devices.first().mode == ota::Mode::App && devices.first().serial == serial) {
                    if (auto link = transport->open(devices.first())) {
                        auto identity = ota::inspectProduct(*link);
                        if (identity.digest == expected.digest && identity.bootTarget == expected.bootTarget) {
                            ota::inspectActiveAssets(*link, identity);
                            return identity;
                        }
                    }
                }
            } catch (const std::exception &) {}
            return {};
        }));
    }

    void syncWorkbench()
    {
        const bool visibleConnected = demo_ ? demoConnected_ : connected_;
        const bool four = !demo_ && connected_ && product_.product == 1;
        const bool single = !demo_ && connected_ && product_.product == 2;
        const bool dual = !demo_ && connected_ && product_.product == 3;
        const bool logging = demo_ || four;
#ifdef Q_OS_ANDROID
        const bool pictures = true;
#else
        const bool pictures = demo_ || (connected_ && product_.screen.isValid());
#endif
        const char *state = demo_ ? "demo" : connected_ ? "real" : boot_ ? "boot_detected" : "wait_device";
        setWindowTitle(QStringLiteral("%1  " STUDIO_DISPLAY_VERSION "  |  %2")
            .arg(ui_.get("app"), ui_.get(state)));
        badge_->setText(ui_.get(state));
        statusLeft_->setText(QStringLiteral("●  %1    |    %2").arg(ui_.get("local"), ui_.get(state)));
        statusRight_->setText(ui_.get(demo_ ? "footer" : "footer_real"));
        connection_->setText(ui_.get(visibleConnected ? "disconnect" : demo_ ? "connect" : "connect_real"));
        sideStatus_->setText(QStringLiteral("●  ") + ui_.get(visibleConnected ? "connected" : boot_ && !demo_ ? "boot_detected" : "disconnected"));
        demoMark_->setVisible(demo_);
        QString model = QStringLiteral("—");
        if (demo_) model = QStringLiteral("BS-TFT-001");
        else if (four) model = QStringLiteral("BS-TFT 4-PORT");
        else if (single) model = QStringLiteral("P7360A");
        else if (dual) model = QStringLiteral("P7360B");
        else if (boot_) model = QStringLiteral("Boot");
        else if (connected_ && product_.product) model = QStringLiteral("USB HID (ID %1)").arg(product_.product);
        else if (connected_ && !product_.digest.isEmpty()) model = ui_.get("unknown_firmware");
        const auto serial = demo_ ? QStringLiteral("DEMO2026000888") :
            (serial_.isEmpty() ? QStringLiteral("—") : serial_);
        const auto releaseVersion = release::identifyRelease(onlineEntries_ + offlineEntries_, product_);
        const QString version = demo_ ? QStringLiteral("1.2.3") : !releaseVersion.isEmpty() ?
            QStringLiteral("v") + releaseVersion : connected_ ? QStringLiteral("发布版本未知") : QStringLiteral("—");
        treeItem_->setText(0, visibleConnected || demo_ ? model + QLatin1Char('\n') + serial : ui_.get(state));
        treeItem_->setForeground(0, QColor(visibleConnected ? "#b9e9d2" : "#778b94"));
        sideValues_[0]->setText(model);
        sideValues_[1]->setText(serial);
        sideValues_[2]->setText(demo_ ? QStringLiteral("1.0") : QStringLiteral("—"));
        sideValues_[3]->setText(version);
        sideValues_[4]->setText(demo_ ? QStringLiteral("MOCK USB HID") :
            boot_ ? QStringLiteral("USB HID FFFF:0448") : connected_ ? QStringLiteral("USB HID FFFF:0449") : QStringLiteral("—"));
        productValues_[0]->setText(model);
        productValues_[1]->setText(version);
        productValues_[2]->setText(product_.digest.isEmpty() ? QStringLiteral("—") : QString::fromLatin1(product_.digest.toHex()));
        productValues_[6]->setText(product_.assetDigest.isEmpty() ? QStringLiteral("—") : QString::fromLatin1(product_.assetDigest.toHex()));
        readAssets_->setEnabled(connected_ && !demo_ && !boot_ && product_.digest.size() == 32);
        productValues_[3]->setText(four ? QStringLiteral("C1 / C2 / C3 / A") : single ? QStringLiteral("C1")
            : dual ? QStringLiteral("C1 / C2") : product_.ports ? QString::number(product_.ports) : QStringLiteral("—"));
        productValues_[4]->setText(product_.screen.isEmpty() ? QStringLiteral("—")
            : QStringLiteral("%1 × %2 px").arg(product_.screen.width()).arg(product_.screen.height()));
        QString bootText = QStringLiteral("—");
        if (!demo_ && product_.bootTarget) {
            bootText = ota::bootTargetName(product_.bootTarget) + QStringLiteral(" · ") + ota::versionText(product_.bootVersion);
        }
        productValues_[5]->setText(bootText);
        productPages_->setVisible(four || single || dual);
        screenPages_->setText(ui_.get(dual ? "dual_pages" : single ? "single_pages" : "four_pages"));
        channels_->setVisible(four || single);
        for (int i = 0; i < 5; ++i)
            channelButtons_[i]->setVisible(four || (single && i == 1));
        metricsBar_->setVisible(logging);
        meterLimits_->setVisible(four);
        syncMeterLimits();
        auxTotal_->setText(demo_ ? QStringLiteral("USB PD 3.0 PPS") : QStringLiteral("USB HID"));
        auxPorts_->setVisible(!demo_);
        const auto currentPage = tabs_->currentWidget();
        tabs_->setTabVisible(tabs_->indexOf(devicePage_), !demo_);
        tabs_->setTabVisible(tabs_->indexOf(overviewPage_), logging);
        tabs_->setTabVisible(tabs_->indexOf(screenPage_), demo_);
        tabs_->setTabVisible(tabs_->indexOf(picturesPage_), pictures);
#ifdef Q_OS_ANDROID
        {
            const QSignalBlocker block(mobileNavigation_);
            mobileNavigation_->clear();
            for (int index = 0; index < tabs_->count(); ++index) {
                if (tabs_->isTabVisible(index))
                    mobileNavigation_->addItem(tabs_->tabText(index), index);
            }
            mobileNavigation_->setCurrentIndex(mobileNavigation_->findData(tabs_->currentIndex()));
        }
#endif
        deviceAction_->setVisible(!demo_);
        screenAction_->setVisible(demo_);
        picturesAction_->setVisible(pictures);
        recordAction_->setEnabled(logging && visibleConnected);
        if (boot_ && !demo_)
            showPage(firmwarePage_);
        else if (!currentPage || !tabs_->isTabVisible(tabs_->indexOf(currentPage)))
            showPage(logging ? overviewPage_ : devicePage_);
        monitor_->setMode(demo_, logging && visibleConnected);
        screen_->setConnection(demoConnected_, ui_.get("disconnected"));
        screen_->setPopupText(ui_.get("popup"));
        syncFirmware();
        syncPictures();
    }

    void setBusy(bool busy)
    {
        busy_ = busy;
        tabs_->setEnabled(!busy);
        updateOnlineSelection();
        monitor_->suspend(busy);
    }

    void startUpgrade()
    {
        if (demo_) {
            if (!demoConnected_ || std::none_of(resourceChecks_.begin(), resourceChecks_.end(),
                    [](const auto *box) { return box->isChecked(); })) {
                statusBar()->showMessage(ui_.get(demoConnected_ ? "select_one" : "need_device"), 6500);
                return;
            }
            auto *timer = new QTimer(this);
            setBusy(true);
            progress_->setValue(0);
            progressText_->setText(ui_.get("validating"));
            connect(timer, &QTimer::timeout, this, [this, timer] {
                const auto value = progress_->value() + 5;
                const bool failed = simulateError_->isChecked() && value >= 85;
                progress_->setValue(value);
                progressText_->setText(ui_.get(failed ? "failed" : value >= 100 ? "succeeded" :
                    value >= 90 ? "confirming" : value >= 80 ? "verifying" : "transferring"));
                if (failed || value >= 100) {
                    timer->stop();
                    timer->deleteLater();
                    setBusy(false);
                }
            });
            timer->start(100);
            return;
        }
        if (!backgroundRetry_.hasExpired()) {
            progressText_->setText(backgroundWait());
            return;
        }
        const auto path = firmwarePath_;
        setBusy(true);
        progress_->setValue(0);
        progressText_->setText(QStringLiteral("正在校验升级包"));
        upgradeCheck_.setFuture(QtConcurrent::run([path] {
            try {
                return CheckResult{ota::readUpgrade(path), {}};
            } catch (const std::exception &error) {
                return CheckResult{{}, errors(error)};
            }
        }));
    }

#ifdef Q_OS_ANDROID
    QWidget *sidebar_ = nullptr;
    QComboBox *mobileNavigation_ = nullptr;
    std::vector<std::pair<QBoxLayout *, int>> mobileRows_;
    std::vector<std::pair<QWidget *, int>> mobileWidths_;
    bool permissionPoll_ = false;
#endif
    UiText ui_;
    QSettings settings_{QStringLiteral(STUDIO_ORGANIZATION), release::defaultCatalogUrl().isEmpty() ? QStringLiteral("ChargeStudioNative") : QStringLiteral("ChargeStudioLocalAcceptance")};
    bool demo_ = false, demoConnected_ = false, connected_ = false, boot_ = false;
    QString recordDirectory_, firmwarePath_, serial_;
    ota::ProductInfo product_;
    bool busy_ = false;
    bool backgroundWriting_ = false;
    QTabWidget *tabs_;
    Monitor *monitor_;
    ScreenPreview *screen_;
    QWidget *devicePage_, *overviewPage_, *firmwarePage_, *screenPage_, *picturesPage_, *settingsPage_;
    QWidget *channels_, *metricsBar_, *productPages_;
    QWidget *firmwareRight_;
    QWidget *demoReleasePanel_, *demoFirmwareInfo_, *onlineFrame_;
    QListWidget *onlineList_;
    QLabel *onlineDetails_, *onlineStatus_;
    QProgressBar *onlineProgress_;
    QPushButton *onlineRefresh_, *onlineSettings_, *onlineDownload_;
    QUrl releaseUrl_;
    bool onlineBusy_ = false;
    bool onlineCatalogLoaded_ = false;
    QList<release::Entry> onlineEntries_, onlineAvailable_, offlineEntries_;
    QNetworkAccessManager releaseNetwork_;
    QLabel *badge_, *sideStatus_, *statusLeft_, *statusRight_, *demoMark_, *screenPages_;
    QLabel *auxTotal_, *auxTemperature_, *auxPorts_;
    QLabel *firmwareNotice_, *firmwareHeading_, *runningVersion_, *firmwareFile_;
    std::array<QLabel *, 5> sideValues_{};
    std::array<QLabel *, 7> productValues_{};
    QPushButton *readAssets_ = nullptr;
    std::array<MetricCard *, 3> metrics_{};
    QPushButton *meterLimits_ = nullptr;
    QString activeMeterProfile_;
    std::array<QPushButton *, 5> channelButtons_{};
    std::array<QCheckBox *, 4> resourceChecks_{};
    QPushButton *connection_, *demoPackageButton_;
    QCheckBox *simulateError_;
    QTreeWidget *tree_;
    QTreeWidgetItem *treeItem_;
    QAction *recordAction_, *deviceAction_, *screenAction_, *picturesAction_;
    QComboBox *languageChoice_;
    QPushButton *start_;
    QProgressBar *progress_;
    QProgressBar *backgroundProgress_;
    QLabel *progressText_;
    QSlider *zoom_;
    QLabel *preview_, *imageStatus_;
    QLabel *pictureNotice_, *sourceLabel_, *cropHeading_, *previewHeading_, *pictureHint_;
    QWidget *slotRow_;
    QComboBox *slotChoice_;
    std::array<QLabel *, 6> pictureFields_{}, pictureValues_{};
    QPushButton *saveWpg_, *writeWpg_, *eraseWpg_, *sampleButton_, *compress_;
    CropCanvas *canvas_;
    qint64 sourceBytes_ = -1;
    QByteArray wpg_;
    QDeadlineTimer backgroundRetry_;
    QFutureWatcher<ota::ProductInfo> assetIdentity_;
    QFutureWatcher<CheckResult> upgradeCheck_;
    QFutureWatcher<QString> upgradeWorker_;
    QFutureWatcher<std::pair<QString, bool>> backgroundWorker_;
};

} // namespace

int runStudio(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral(STUDIO_NAME_EN));
    app.setApplicationVersion(QStringLiteral(STUDIO_DISPLAY_VERSION));
    app.setStyle(QStringLiteral("Fusion"));
    QImageReader::setAllocationLimit(128);
    initWorkbenchResources();
    QFile style(QStringLiteral(":/workbench/workbench.qss"));
    if (style.open(QIODevice::ReadOnly))
        app.setStyleSheet(QString::fromUtf8(style.readAll()));
#ifdef Q_OS_WIN
    const QDir fonts(QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"))).filePath(QStringLiteral("Fonts")));
    for (const auto *file : {"segoeui.ttf", "msyh.ttc", "msyhbd.ttc", "consola.ttf"}) {
        const auto path = fonts.filePath(QString::fromLatin1(file));
        if (QFile::exists(path))
            QFontDatabase::addApplicationFont(path);
    }
    app.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 9));
#elif defined(Q_OS_MACOS)
    app.setFont(QFont(QStringLiteral("PingFang SC"), 13));
#endif
    const auto args = app.arguments();
    const auto capture = args.indexOf(QStringLiteral("--capture-ui"));
    const bool smoke = args.contains(QStringLiteral("--smoke-test")) || capture >= 0;
    Studio window(true, false, smoke);
#ifdef Q_OS_ANDROID
    qInfo("ChargeStudio Android TLS: %s", QSslSocket::supportsSsl() ? "available" : "unavailable");
    window.showMaximized();
#else
    window.show();
#endif
    if (capture >= 0 && capture + 1 < args.size()) {
        QTimer::singleShot(200, &app, [&] { app.exit(window.captureUi(args[capture + 1]) ? 0 : 1); });
    } else if (smoke) {
        QTimer::singleShot(150, &app, &QApplication::quit);
    }
    return app.exec();
}
