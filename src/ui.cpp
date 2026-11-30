#include "ui.h"
#include "studio_brand.h"

#ifdef Q_OS_ANDROID
#include <QScroller>
#endif

#include "ui_strings.inc"

#include <QFile>
#include <QSaveFile>

QString UiText::get(const char *key) const
{
    const auto entry = translations.constFind(QByteArray(key));
    return entry == translations.constEnd() ? QString::fromUtf8(key) : (english_ ? entry->second : entry->first);
}

void UiText::watch(std::function<void()> refresh)
{
    refresh();
    refresh_.push_back(std::move(refresh));
}

void UiText::setEnglish(bool value)
{
    english_ = value;
    for (const auto &refresh : refresh_)
        refresh();
}

QLabel *UiText::label(const char *key, const QString &role)
{
    auto *widget = textLabel({}, role);
    watch([=] { widget->setText(get(key)); });
    return widget;
}

QPushButton *UiText::button(const char *key, bool primary)
{
    auto *widget = new QPushButton;
    if (primary)
        widget->setProperty("primary", true);
    watch([=] { widget->setText(get(key)); });
    return widget;
}

QLabel *textLabel(const QString &text, const QString &role)
{
    auto *widget = new QLabel(text);
    widget->setObjectName(role);
    return widget;
}

QFrame *panel(QVBoxLayout *&layout)
{
    auto *frame = new QFrame;
    frame->setObjectName(QStringLiteral("panel"));
    layout = new QVBoxLayout(frame);
    layout->setContentsMargins(16, 14, 16, 15);
    layout->setSpacing(12);
    return frame;
}

QScrollArea *scrollPage(QVBoxLayout *&layout)
{
    auto *content = new QWidget;
    layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(12);
    auto *scroll = new QScrollArea;
    scroll->setWidget(content);
    scroll->setWidgetResizable(true);
#ifdef Q_OS_ANDROID
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
#endif
    return scroll;
}

QString saveStudioFile(const QString &path, const std::function<bool(QIODevice &)> &write)
{
#ifdef Q_OS_ANDROID
    if (path.startsWith(QStringLiteral("content://"))) {
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate) && write(file) && file.flush())
            return {};
        return file.errorString();
    }
#endif
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && write(file) && file.commit())
        return {};
    return file.errorString();
}

QString sizeText(qint64 size)
{
    if (size < 0)
        return QStringLiteral("—");
    if (size < 1024)
        return QStringLiteral("%1 B").arg(size);
    return QStringLiteral("%1 KiB").arg(size / 1024.0, 0, 'f', 2);
}
