#include "online_release.h"
#include "ota_public_key.h"
#include <QSslCertificate>
#include <QSslConfiguration>

#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

#include <algorithm>

namespace release {
namespace {

qint64 number(const QJsonObject &record, const char *key, qint64 minimum, qint64 maximum)
{
    const auto value = record.value(QLatin1StringView(key)).toInteger(-1);
    if (value < minimum || value > maximum)
        ota::fail(QStringLiteral("发布目录字段无效：%1").arg(QString::fromLatin1(key)));
    return value;
}

bool sameOrigin(const QUrl &first, const QUrl &second)
{
    return first.host() == second.host() && first.port(443) == second.port(443);
}

// Numeric SemVer identifiers have no leading zeros and need not fit a machine integer.
int compareNumber(const QString &a, const QString &b)
{
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return QString::compare(a, b, Qt::CaseSensitive);
}

int compareVersion(const QString &first, const QString &second)
{
    const QString a = first.section('+', 0, 0), b = second.section('+', 0, 0);
    const auto aCore = a.section('-', 0, 0).split('.'), bCore = b.section('-', 0, 0).split('.');
    for (int i = 0; i < 3; ++i) {
        if (int diff = compareNumber(aCore[i], bCore[i])) return diff;
    }
    const int aDash = a.indexOf('-'), bDash = b.indexOf('-');
    if (aDash < 0 || bDash < 0) return (aDash < 0) - (bDash < 0);
    const auto aPre = a.sliced(aDash + 1).split('.'), bPre = b.sliced(bDash + 1).split('.');
    for (qsizetype i = 0; i < qMin(aPre.size(), bPre.size()); ++i) {
        const auto numeric = [](const QString &id) {
            return std::all_of(id.cbegin(), id.cend(), [](QChar c) { return c.isDigit(); });
        };
        const bool an = numeric(aPre[i]), bn = numeric(bPre[i]);
        if (an != bn) return an ? -1 : 1;
        const int diff = an ? compareNumber(aPre[i], bPre[i]) : QString::compare(aPre[i], bPre[i], Qt::CaseSensitive);
        if (diff) return diff;
    }
    return (aPre.size() > bPre.size()) - (aPre.size() < bPre.size());
}

} // namespace

QString defaultCatalogUrl()
{
    return OtaLoopbackCa[0] ? QStringLiteral("https://127.0.0.1:8443/ota-test/catalog.json") : QString();
}

bool isHttps(const QUrl &url)
{
    return url.isValid() && url.scheme() == QStringLiteral("https") && !url.host().isEmpty() &&
           url.userInfo().isEmpty() && !url.hasFragment();
}

static void readIdentity(Entry &entry, const QJsonObject &object)
{
    static const QRegularExpression hashPattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
    entry.releaseVersion = object.value("release_version").toString();
    entry.releaseTag = object.value("release_tag").toString();
    const auto appHash = object.value("app_sha256").toString();
    const auto assetHash = object.value("asset_sha256").toString();
    if (!entry.bootTarget || !ota::validReleaseVersion(entry.releaseVersion) || !ota::validReleaseTag(entry.releaseTag) ||
        !hashPattern.match(appHash).hasMatch() || !hashPattern.match(assetHash).hasMatch())
        ota::fail(QStringLiteral("发布目录的归档版本、目标或组件摘要无效"));
    entry.appDigest = QByteArray::fromHex(appHash.toLatin1());
    entry.assetDigest = QByteArray::fromHex(assetHash.toLatin1());
    entry.assetSize = number(object, "asset_size", 1, ota::AssetLimit);
}

static QList<Entry> parseEntries(const QByteArray &data, const QUrl &catalogUrl)
{
    const auto catalog = QJsonDocument::fromJson(data).object();
    const bool identitiesOnly = catalogUrl.isEmpty() && catalog.contains("identities");
    const auto array = catalog.value(identitiesOnly ? "identities" : "releases");
    if (catalog.value("schema").toInteger() != 1 || !array.isArray() || (!identitiesOnly && array.toArray().size() > 256))
        ota::fail(QStringLiteral("发布目录格式无效"));

    static const QRegularExpression hashPattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
    static const QRegularExpression namePattern(QStringLiteral("^[a-zA-Z0-9][a-zA-Z0-9_.+-]{0,199}\\.otazip$"),
                                                QRegularExpression::CaseInsensitiveOption);
    QList<Entry> entries;
    for (const auto &value : array.toArray()) {
        const auto object = value.toObject();
        const auto target = object.value("target").toObject();
        const auto name = object.value("file").toString();
        Entry entry;
        if (!identitiesOnly && (name.endsWith(".tdotac", Qt::CaseInsensitive) || name.endsWith(".tdota", Qt::CaseInsensitive) ||
            name.endsWith(".zip", Qt::CaseInsensitive))) continue;
        entry.target = {static_cast<quint8>(number(target, "product_id", 1, 255)),
                        static_cast<quint8>(number(target, "ports", 1, 32)),
                        static_cast<quint16>(number(target, "width", 1, 4096)),
                        static_cast<quint16>(number(target, "height", 1, 4096))};
        if (target.contains("boot_target"))
            entry.bootTarget = number(target, "boot_target", 1, 65535);
        if (identitiesOnly) {
            readIdentity(entry, object);
            entries.append(std::move(entry));
            continue;
        }
        const auto verification = object.value("verification");
        if (!verification.isUndefined() && verification.toString() != "host")
            ota::fail(QStringLiteral("目录中的验签方式不受支持"));
        entry.requiresDeviceSignature = verification.isUndefined();
        entry.version = number(object, "version", 1, 65535);
        entry.minimumBoot = number(object, "min_boot", 1, 65535);
        const auto schema = object.contains("schema") ? number(object, "schema", 1, 2) : 1;
        if (schema == 2) {
            if (entry.requiresDeviceSignature || entry.minimumBoot < 6)
                ota::fail(QStringLiteral("发布目录的归档验签方式或 Boot 版本无效"));
            readIdentity(entry, object);
        }
        entry.size = number(object, "size", 1, PackageLimit);
        entry.notes = object.value("notes").toString();
        entry.name = object.value("file").toString();
        const auto hash = object.value("sha256").toString();
        const QUrl location(object.value("url").toString(), QUrl::StrictMode);
        if (!catalogUrl.isEmpty()) {
            entry.url = catalogUrl.resolved(location);
            if (location.isEmpty() || !location.isValid() || !isHttps(entry.url) || !sameOrigin(entry.url, catalogUrl))
                ota::fail(QStringLiteral("发布目录包含无效的下载链接"));
        }
        if (!namePattern.match(entry.name).hasMatch() || !hashPattern.match(hash).hasMatch() ||
            entry.notes.size() > 2000)
            ota::fail(QStringLiteral("发布目录包含无效的文件名、链接或 SHA-256"));
        if (!entry.bootTarget || entry.minimumBoot < (entry.requiresDeviceSignature ? 5 : 4))
            ota::fail(QStringLiteral("OTAZIP 发布目录缺少验签 Boot 目标或版本"));
        entry.digest = QByteArray::fromHex(hash.toLatin1());

        const auto components = object.value("components").toArray();
        if (components.isEmpty() || components.size() > 3)
            ota::fail(QStringLiteral("发布目录组件列表无效"));
        QSet<QString> seen;
        for (const auto &component : components) {
            const auto type = component.toString();
            if ((type != "mcu_app" && type != "spi_assets" && type != "protocol_fw") || seen.contains(type))
                ota::fail(QStringLiteral("发布目录包含未知或重复组件"));
            entry.components.append(type);
            seen.insert(type);
        }
        entries.append(std::move(entry));
    }
    return entries;
}

QList<Entry> parseCatalog(const QByteArray &data, const QUrl &catalogUrl)
{
    if (!isHttps(catalogUrl)) ota::fail(QStringLiteral("需要有效的 HTTPS 发布目录地址"));
    if (data.size() > CatalogLimit) ota::fail(QStringLiteral("发布目录超出容量限制"));
    return parseEntries(data, catalogUrl);
}

QList<Entry> parseArchiveCatalog(const QByteArray &data)
{
    // Offline identities do not supply download URLs.
    return parseEntries(data, {});
}

QList<Entry> readArchiveCatalog(const QString &path)
{
    if (!QFileInfo::exists(path)) return {};
    return parseArchiveCatalog(ota::readLimited(path, 4 * 1024 * 1024));
}

QList<Entry> availableFor(const QList<Entry> &entries, const ota::ProductInfo &device, bool allowCurrent,
                          const QList<Entry> &offline)
{
    QList<Entry> available;
    if (!device.product)
        return available;
    const QString current = identifyRelease(entries + offline, device);
    for (const auto &entry : entries) {
        if (entry.target.product != device.product || entry.target.ports != device.ports ||
            entry.target.width != device.screen.width() || entry.target.height != device.screen.height() ||
            entry.bootTarget != device.bootTarget || device.bootVersion < entry.minimumBoot) continue;
        if (!entry.releaseVersion.isEmpty()) {
            if (allowCurrent || current.isEmpty() || compareVersion(entry.releaseVersion, current) > 0)
                available.append(entry);
        } else if ((allowCurrent || current.isEmpty()) && device.version &&
                   (entry.version > device.version || (allowCurrent && entry.version == device.version))) {
            available.append(entry);
        }
    }
    std::stable_sort(available.begin(), available.end(), [](const auto &a, const auto &b) {
        if (a.releaseVersion.isEmpty() != b.releaseVersion.isEmpty()) return !a.releaseVersion.isEmpty();
        return a.releaseVersion.isEmpty() ? a.version > b.version : compareVersion(a.releaseVersion, b.releaseVersion) > 0;
    });
    return available;
}

QString identifyRelease(const QList<Entry> &entries, const ota::ProductInfo &device)
{
    QString version, tag;
    if (device.digest.size() != 32 || device.assetDigest.size() != 32 || !device.assetSize) return {};
    for (const auto &entry : entries) {
        if (entry.releaseVersion.isEmpty() || entry.bootTarget != device.bootTarget ||
            entry.target.product != device.product || entry.target.ports != device.ports ||
            entry.target.width != device.screen.width() || entry.target.height != device.screen.height() ||
            entry.appDigest != device.digest || entry.assetDigest != device.assetDigest || entry.assetSize != device.assetSize)
            continue;
        if (!tag.isEmpty() && (version != entry.releaseVersion || tag != entry.releaseTag)) return {};
        tag = entry.releaseTag;
        version = entry.releaseVersion;
    }
    return version;
}

Entry downloadForInstall(const Entry &selected, const QList<Entry> &online, const ota::ProductInfo &device)
{
    if (selected.releaseVersion.isEmpty() || !selected.components.contains("spi_assets") ||
        !device.assetSize || device.assetDigest.size() != 32 || device.assetSize != selected.assetSize ||
        device.assetDigest != selected.assetDigest) return selected;
    for (const auto &entry : online) {
        if (entry.components == QStringList{QStringLiteral("mcu_app")} && isHttps(entry.url) &&
            entry.size < selected.size && entry.bootTarget == selected.bootTarget &&
            entry.minimumBoot == selected.minimumBoot && entry.target.product == selected.target.product &&
            entry.target.ports == selected.target.ports && entry.target.width == selected.target.width &&
            entry.target.height == selected.target.height && entry.version == selected.version &&
            entry.releaseTag == selected.releaseTag && entry.releaseVersion == selected.releaseVersion &&
            entry.appDigest == selected.appDigest && entry.assetDigest == selected.assetDigest &&
            entry.assetSize == selected.assetSize && entry.requiresDeviceSignature == selected.requiresDeviceSignature)
            return entry;
    }
    return selected;
}

ota::Upgrade verifyPackage(const Entry &entry, const QByteArray &data)
{
    if (data.size() != entry.size || QCryptographicHash::hash(data, QCryptographicHash::Sha256) != entry.digest)
        ota::fail(QStringLiteral("下载文件的长度或 SHA-256 与发布目录不一致"));
    if (!entry.name.endsWith(".otazip", Qt::CaseInsensitive))
        ota::fail(QStringLiteral("请选择 .otazip 签名升级包"));
    auto bundle = ota::readSignedBundle(data);
    QStringList types{QStringLiteral("mcu_app")};
    if (!bundle.assets.isEmpty()) types.append(QStringLiteral("spi_assets"));
    if (entry.releaseVersion != bundle.releaseVersion || entry.releaseTag != bundle.releaseTag ||
        (bundle.archiveBound() && (bundle.signedTicket.mid(28, 32) != entry.appDigest ||
            bundle.signedTicket.mid(60, 32) != entry.assetDigest || ota::le32(bundle.signedTicket, 24) != entry.assetSize)) ||
        entry.requiresDeviceSignature != bundle.requiresDeviceSignature || entry.version != bundle.version || entry.components != types ||
        entry.bootTarget != ota::le16(bundle.signedTicket, 8) || entry.minimumBoot != ota::le16(bundle.signedTicket, 10) ||
        entry.target.product != bundle.target.product || entry.target.ports != bundle.target.ports ||
        entry.target.width != bundle.target.width || entry.target.height != bundle.target.height)
        ota::fail(QStringLiteral("在线目录与已签名升级包的目标或组件不匹配"));
    return bundle;
}

void getHttps(QNetworkAccessManager &network, const QUrl &url, qsizetype limit,
              int deadlineMs, Finished finished, Progress progress)
{
    if (!isHttps(url) || limit < 1) {
        finished({}, QStringLiteral("只接受无内嵌凭据的 HTTPS 地址"));
        return;
    }
    QNetworkRequest request(url);
    if (OtaLoopbackCa[0] && url.host() == "127.0.0.1" && url.port(443) == 8443) {
        auto tls = request.sslConfiguration();
        tls.addCaCertificates(QSslCertificate::fromData(OtaLoopbackCa));
        request.setSslConfiguration(tls);
    }
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    request.setMaximumRedirectsAllowed(3);
    request.setTransferTimeout(15000);
    auto *reply = network.get(request);
    reply->setReadBufferSize(64 * 1024);
    auto bytes = std::make_shared<QByteArray>();
    auto issue = std::make_shared<QString>();
    const auto read = [reply, bytes, issue, limit, progress] {
        if (!issue->isEmpty())
            return;
        const auto remaining = limit - bytes->size();
        if (reply->bytesAvailable() > remaining) {
            *issue = QStringLiteral("服务器响应超过允许的下载大小");
            reply->abort();
            return;
        }
        bytes->append(reply->readAll());
        if (progress)
            progress(bytes->size());
    };
    QObject::connect(reply, &QNetworkReply::readyRead, reply, read);
    QTimer::singleShot(deadlineMs, reply, [reply, issue] {
        if (reply->isRunning()) {
            *issue = QStringLiteral("HTTPS 请求超时");
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
        if (reply->error() == QNetworkReply::NoError && issue->isEmpty())
            read();
        if (issue->isEmpty() && reply->error() != QNetworkReply::NoError)
            *issue = reply->errorString();
        if (issue->isEmpty() && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
            *issue = QStringLiteral("HTTPS 服务器未返回完整文件");
        reply->deleteLater();
        finished(issue->isEmpty() ? std::move(*bytes) : QByteArray(), *issue);
    });
}

} // namespace release
