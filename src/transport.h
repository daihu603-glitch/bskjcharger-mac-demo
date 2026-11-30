#pragma once

#include "package.h"

#include <QSize>
#include <functional>
#include <memory>

namespace ota {

enum class Mode { Any, App, Boot };
struct DeviceInfo {
    Mode mode;
    QByteArray path;
    QString serial;
};

struct ProductInfo {
    QByteArray digest;
    quint16 version = 0;
    quint8 product = 0;
    quint8 ports = 0;
    QSize screen;
    quint16 bootTarget = 0;
    quint16 bootVersion = 0;
    QByteArray assetDigest{};
    quint32 assetSize = 0;
};

class Link {
public:
    virtual ~Link() = default;
    virtual void write(const QByteArray &payload) = 0;
    virtual QByteArray read(int timeoutMs) = 0;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual QList<DeviceInfo> devices() = 0;
    virtual std::unique_ptr<Link> open(const DeviceInfo &device) = 0;
};

std::unique_ptr<Transport> usbTransport();
ProductInfo inspectProduct(Link &link);
void inspectActiveAssets(Link &link, ProductInfo &device);
QString bootTargetName(quint16 target);
QString signedBootIssue(quint16 target, quint16 version, quint16 requiredTarget, quint16 minimumVersion);
using Progress = std::function<void(int, const QString &)>;
void verifyInstalled(Transport &transport, const Upgrade &upgrade, int expectedAssetSlot, const Progress &progress);
void install(Transport &transport, const Upgrade &upgrade, const Progress &progress);
QByteArray appPayload(const QByteArray &report);
void writeBackground(Transport &transport, const QByteArray &wpg, QSize size,
                     const Progress &progress, bool *legacyPending = nullptr);
void eraseBackground(Transport &transport, QSize size);

} // namespace ota
