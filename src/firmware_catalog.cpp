#include "firmware_catalog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

namespace ota {
namespace {

QStringList catalogLocations()
{
    QDir folder(QCoreApplication::applicationDirPath());
    QStringList paths{folder.filePath(QStringLiteral("firmware-catalog")), QStringLiteral(":/firmware-catalog")};
#ifdef Q_OS_MACOS
    paths.insert(1, folder.absoluteFilePath(QStringLiteral("../Resources/firmware-catalog")));
#endif
    const auto custom = qEnvironmentVariable("VINA_FIRMWARE_CATALOG");
    if (!custom.isEmpty())
        paths.append(custom);
    do {
        if (folder.dirName() == QStringLiteral("02_STUDIO")) {
            paths.append(folder.absoluteFilePath(QStringLiteral("../01_FIRMWARE/bin/firmware-catalog")));
            break;
        }
    } while (folder.cdUp());
    paths.removeDuplicates();
    return paths;
}

} // namespace

ProductInfo lookupProduct(const QByteArray &digest)
{
    ProductInfo result;
    result.digest = digest;
    if (digest.size() != 32)
        return result;
    const auto hex = QString::fromLatin1(digest.toHex());
    for (const auto &root : catalogLocations()) {
        QFile entry(QDir(root).filePath(hex + QStringLiteral(".json")));
        if (!entry.exists())
            continue;
        if (!entry.open(QIODevice::ReadOnly))
            fail(entry.errorString());
        const auto record = QJsonDocument::fromJson(entry.read(8192)).object();
        const auto product = record.value("product_id").toInt();
        const auto ports = record.value("port_count").toInt();
        const auto width = record.value("width").toInt();
        const auto height = record.value("height").toInt();
        const auto version = record.value("version_raw").toInt(-1);
        const QSize screen(width, height);
        if (record.value("sha256").toString() != hex || record.value("schema").toInt() != 1 ||
            product < 1 || product > 255 || ports < 1 || ports > 32 ||
            width < 1 || width > 4096 || height < 1 || height > 4096 || version < 0 || version > 65535 ||
            (result.product && (result.product != product || result.ports != ports ||
                                result.screen != screen || result.version != version)))
            fail(QStringLiteral("固件目录记录无效或冲突"));
        result.product = product;
        result.ports = ports;
        result.screen = screen;
        result.version = version;
    }
    return result;
}

} // namespace ota
