#include "runtime_log.h"
#include "studio_brand.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStandardPaths>

namespace studio {
namespace {
constexpr qint64 LogLimit = 1024 * 1024;
}

QString logDirectory()
{
#ifdef Q_OS_ANDROID
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
#else
    const auto base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
#endif
    return QDir(base).filePath(QStringLiteral(STUDIO_ORGANIZATION "/" STUDIO_EXECUTABLE "/logs"));
}

void logEvent(const QString &event, const QString &detail)
{
    const auto folder = logDirectory();
    if (!QDir().mkpath(folder))
        return;
    const auto path = QDir(folder).filePath(QStringLiteral("runtime.log"));
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(200))
        return;

    if (QFileInfo(path).size() >= LogLimit) {
        const auto backup = path + QStringLiteral(".1");
        if (QFileInfo::exists(backup) && !QFile::remove(backup))
            return;
        if (!QFile::rename(path, backup))
            return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append))
        return;
    const auto text = detail.simplified().left(320);
    const auto line = QStringLiteral("%1 %2%3\n")
        .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs), event,
             text.isEmpty() ? QString() : QLatin1Char(' ') + text);
    file.write(line.toUtf8());
}

QStringList recentLog(int count)
{
    const auto path = QDir(logDirectory()).filePath(QStringLiteral("runtime.log"));
    if (!QFileInfo::exists(path))
        return {};
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(200))
        return {};

    QStringList result;
    for (const auto &filename : {path, path + QStringLiteral(".1")}) {
        QFile file(filename);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const auto offset = qMax<qint64>(0, file.size() - 64 * 1024);
        if (!file.seek(offset))
            continue;
        if (offset)
            file.readLine();
        const auto lines = QString::fromUtf8(file.read(64 * 1024)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (auto it = lines.crbegin(); it != lines.crend() && result.size() < count; ++it)
            result.prepend(*it);
        if (result.size() == count)
            break;
    }
    return result;
}

} // namespace studio
