#pragma once

#include "transport.h"

#include <QNetworkAccessManager>
#include <QUrl>
#include <functional>
#include <optional>

namespace release {

constexpr qsizetype CatalogLimit = 256 * 1024;
constexpr qsizetype PackageLimit = ota::AppLimit + ota::AssetLimit + 128 * 1024;

struct Entry {
    ota::BundleTarget target;
    quint16 version = 0;
    quint16 minimumBoot = 0;
    quint16 bootTarget = 0;
    QStringList components;
    QString notes;
    QUrl url;
    QString name;
    qsizetype size = 0;
    QByteArray digest;
    bool requiresDeviceSignature = true;
    QString releaseVersion, releaseTag;
    QByteArray appDigest, assetDigest;
    quint32 assetSize = 0;
};

QString defaultCatalogUrl();
bool isHttps(const QUrl &url);
QList<Entry> parseCatalog(const QByteArray &data, const QUrl &catalogUrl);
QList<Entry> parseArchiveCatalog(const QByteArray &data);
QList<Entry> readArchiveCatalog(const QString &path);
QList<Entry> availableFor(const QList<Entry> &entries, const ota::ProductInfo &device, bool allowCurrent = false,
                          const QList<Entry> &offline = {});
QString identifyRelease(const QList<Entry> &entries, const ota::ProductInfo &device);
Entry downloadForInstall(const Entry &selected, const QList<Entry> &online, const ota::ProductInfo &device);
ota::Upgrade verifyPackage(const Entry &entry, const QByteArray &data);

using Finished = std::function<void(QByteArray, QString)>;
using Progress = std::function<void(qsizetype)>;
void getHttps(QNetworkAccessManager &network, const QUrl &url, qsizetype limit,
              int deadlineMs, Finished finished, Progress progress = {});

} // namespace release
