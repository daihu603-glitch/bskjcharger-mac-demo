#pragma once

#include <QByteArray>
#include <QString>
#include <QtTypes>

namespace ota {

constexpr int AppLimit = 0xb000;
constexpr int ImageHeader = 32;
constexpr int AssetLimit = 0x3c0000;
constexpr quint16 HardwareId = 9;
struct BundleTarget {
    quint8 product = 0;
    quint8 ports = 0;
    quint16 width = 0;
    quint16 height = 0;
};

struct Upgrade {
    QByteArray app;
    quint16 version = 0;
    QByteArray assets;
    quint32 layout = 0;
    BundleTarget target{};
    QString keilTarget{};
    QByteArray requiredAssetSha256{};
    quint32 requiredAssetSize = 0;
    QByteArray signedTicket{};
    bool requiresDeviceSignature = true;
    QByteArray signature{}; // DER ECDSA/P-256 over signedTicket
    QString releaseVersion{};
    QString releaseTag{};
    bool archiveBound() const { return !releaseVersion.isEmpty(); }
    QString displayVersion() const;
};

[[noreturn]] void fail(const QString &message);
quint8 byte(const QByteArray &data, qsizetype offset);
quint16 le16(const QByteArray &data, qsizetype offset);
quint32 le32(const QByteArray &data, qsizetype offset);
void append16(QByteArray &data, quint16 value);
void append32(QByteArray &data, quint32 value);
quint32 crc(const QByteArray &data);
QString versionText(quint16 version);
QByteArray readLimited(const QString &path, qsizetype maximum);
void validateApp(const QByteArray &app);
qsizetype productTargetOffset(const QByteArray &app);
bool validReleaseVersion(const QString &value);
bool validReleaseTag(const QString &value);
Upgrade readSignedBundle(const QByteArray &zip);
Upgrade readUpgrade(const QString &path);

} // namespace ota
