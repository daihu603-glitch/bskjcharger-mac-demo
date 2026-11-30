#include "package.h"
#include "ota_public_key.h"
#include <openssl/pem.h>

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtEndian>

#include <archive.h>
#include <archive_entry.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <zlib.h>

#include <memory>
#include <stdexcept>

namespace ota {

void fail(const QString &message)
{
    throw std::runtime_error(message.toUtf8().constData());
}

quint8 byte(const QByteArray &data, qsizetype offset)
{
    return static_cast<quint8>(data.at(offset));
}

quint16 le16(const QByteArray &data, qsizetype offset)
{
    return qFromLittleEndian<quint16>(data.constData() + offset);
}

quint32 le32(const QByteArray &data, qsizetype offset)
{
    return qFromLittleEndian<quint32>(data.constData() + offset);
}

void append16(QByteArray &data, quint16 value)
{
    char bytes[2];
    qToLittleEndian(value, bytes);
    data.append(bytes, sizeof(bytes));
}

void append32(QByteArray &data, quint32 value)
{
    char bytes[4];
    qToLittleEndian(value, bytes);
    data.append(bytes, sizeof(bytes));
}

quint32 crc(const QByteArray &data)
{
    return crc32(0, reinterpret_cast<const Bytef *>(data.constData()), static_cast<uInt>(data.size()));
}

QString versionText(quint16 version)
{
    return QStringLiteral("v%1.%2").arg(version / 100).arg(version % 100, 2, 10, QLatin1Char('0'));
}

QByteArray readLimited(const QString &path, qsizetype maximum)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        fail(file.errorString());
    const auto data = file.read(maximum + 1);
    if (file.error() != QFileDevice::NoError)
        fail(file.errorString());
    if (data.size() > maximum)
        fail(QStringLiteral("文件超过 OTA 容量限制"));
    return data;
}

void validateApp(const QByteArray &app)
{
    if (app.size() < 8 || app.size() > AppLimit)
        fail(QStringLiteral("APP 镜像长度超出范围"));
    const auto stack = le32(app, 0);
    const auto entry = le32(app, 4);
    if (stack % 8 || stack <= 0x20000000 || stack > 0x20002000)
        fail(QStringLiteral("APP 初始栈顶无效"));
    if (!(entry & 1) || (entry & ~1u) < 0x08004000 ||
        (entry & ~1u) >= 0x08004000 + static_cast<quint32>(app.size()))
        fail(QStringLiteral("APP 入口地址无效"));
}

constexpr int BundleLimit = AppLimit + ImageHeader + AssetLimit + 128 * 1024;

qsizetype productTargetOffset(const QByteArray &app)
{
    const QByteArray profile("VINAPRF\x01", 8);
    const auto start = app.indexOf(profile);
    if (start < 0) return -1;
    auto offset = start + 21;
    if (app.mid(offset, 4) == "ASET") offset += 36;
    if (app.mid(offset, 4) != QByteArray("TGT\x01", 4)) return -1;
    if (app.indexOf(profile, start + 1) >= 0 || app.size() < offset + 6 ||
        byte(app, offset + 5) != byte(app, start + 9) ||
        (byte(app, offset + 4) != 0x71 && byte(app, offset + 4) != 0x72))
        fail(QStringLiteral("APP 的 Boot 目标记录无效"));
    return offset;
}

bool validReleaseVersion(const QString &value)
{
    static const QRegularExpression semver(QStringLiteral(
        R"(^((?:0|[1-9][0-9]*)\.){2}(0|[1-9][0-9]*)(-(?:0|[1-9][0-9]*|[0-9]*[a-zA-Z-][0-9a-zA-Z-]*)(?:\.(?:0|[1-9][0-9]*|[0-9]*[a-zA-Z-][0-9a-zA-Z-]*))*)?(?:\+[0-9a-zA-Z-]+(?:\.[0-9a-zA-Z-]+)*)?\z)"));
    return value.size() <= 200 && semver.match(value).hasMatch();
}

bool validReleaseTag(const QString &value)
{
    return !value.isEmpty() && value.size() <= 200 && !value.contains(QRegularExpression(QStringLiteral("[\\s\\x00-\\x1f\\x7f]")));
}

QString Upgrade::displayVersion() const
{
    return archiveBound() ? QStringLiteral("v") + releaseVersion : versionText(version);
}

static Upgrade parseArchiveBundle(const QJsonObject &meta, QByteArray app, QByteArray assets, const QByteArray &ticket)
{
    static const QRegularExpression digestPattern(QStringLiteral("^[0-9a-f]{64}\\z"));
    validateApp(app);
    const auto target = meta.value("target").toObject();
    const auto boot = le16(ticket, 8);
    const auto chip = boot & 0xff;
    const auto product = boot >> 8;
    const bool panel = product == 2 || product == 3;
    const QString name = target.value("keil_target").toString();
    const BundleTarget expected{static_cast<quint8>(product), static_cast<quint8>(panel ? product - 1 : 4),
                                static_cast<quint16>(panel ? 160 : 172), static_cast<quint16>(panel ? 80 : 320)};
    if (meta.value("kind").toString() != "otazip" || meta.value("verification").toString() != "host" ||
        le16(ticket, 10) < 6 || !le16(ticket, 12) ||
        !((product == 1 && ((chip == 0x71 && name == "TD_009_F071_APP") || (chip == 0x72 && name == "TD_009_F072_APP"))) ||
          (chip == 0x71 && ((product == 2 && name == "P7360A_PANEL_F071") || (product == 3 && name == "P7360B_PANEL_F071")))) ||
        target.value("product_id").toInteger() != product || target.value("ports").toInteger() != expected.ports ||
        target.value("width").toInteger() != expected.width || target.value("height").toInteger() != expected.height ||
        target.value("layout_id").toInteger() != (product * 65536 + 1))
        fail(QStringLiteral("归档包的硬件目标、Boot 版本或布局无效"));

    Upgrade result;
    result.version = le16(ticket, 12);
    result.keilTarget = name;
    result.target = expected;
    result.layout = target.value("layout_id").toInteger();
    result.releaseVersion = meta.value("release_version").toString();
    result.releaseTag = meta.value("release_tag").toString();
    if (!validReleaseVersion(result.releaseVersion) || !validReleaseTag(result.releaseTag))
        fail(QStringLiteral("归档包的发布版本或 tag 无效"));

    const bool combined = !assets.isEmpty();
    const auto components = meta.value("components").toArray();
    bool hasApp = false, hasAssets = false;
    for (const auto &value : components) {
        const auto item = value.toObject();
        const auto type = item.value("type").toString();
        const bool isApp = type == "mcu_app";
        const auto &bytes = isApp ? app : assets;
        if ((isApp ? (hasApp || item.value("version").toInteger() != result.version) :
                     (type != "spi_assets" || !combined || hasAssets)) ||
            item.value("file").toString() != (isApp ? "app.bin" : "assets.bin") ||
            item.value("size").toInteger() != bytes.size() ||
            item.value("sha256").toString().toLatin1() != QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
            fail(QStringLiteral("归档组件长度、版本或 SHA-256 不匹配"));
        if (isApp) hasApp = true; else hasAssets = true;
    }
    if (!hasApp || hasAssets != combined) fail(QStringLiteral("签名清单缺少归档组件"));
    if (!combined) {
        const auto dependencies = meta.value("requires").toObject();
        const auto asset = dependencies.value("spi_assets").toObject();
        const auto hash = asset.value("sha256").toString();
        const auto size = asset.value("size").toInteger();
        if (dependencies.size() != 1 || size < 1 || size > AssetLimit || !digestPattern.match(hash).hasMatch())
            fail(QStringLiteral("MCU 包缺少配套素材的长度或 SHA-256"));
        result.requiredAssetSha256 = QByteArray::fromHex(hash.toLatin1());
        result.requiredAssetSize = static_cast<quint32>(size);
    } else if (meta.contains("requires")) {
        fail(QStringLiteral("组合包声明了额外的素材依赖"));
    }
    result.app = std::move(app);
    result.assets = std::move(assets);
    return result;
}

static Upgrade parseManifestBundle(const QByteArray &manifest, QByteArray app, QByteArray assets)
{
    const auto root = QJsonDocument::fromJson(manifest).object();
    const auto target = root.value("target").toObject();
    const auto components = root.value("components").toArray();
    const QByteArray marker("VINAPRF\x01", 8);
    const auto offset = app.indexOf(marker);
    const bool combined = !assets.isEmpty();
    if (root.value("schema").toInt() != 1 || components.size() != (combined ? 2 : 1) ||
        offset < 0 || app.indexOf(marker, offset + 1) >= 0 ||
        app.size() - offset < (combined ? 57 : 21))
        fail(QStringLiteral("组合包清单或 APP 产品描述无效"));
    validateApp(app);
    const auto profile = app.mid(offset + 8, combined ? 49 : 13);
    const BundleTarget device{byte(profile, 1), byte(profile, 2), le16(profile, 3), le16(profile, 5)};
    const auto version = le16(profile, 7);
    const auto layout = le32(profile, 9);
    const auto assetHash = QCryptographicHash::hash(assets, QCryptographicHash::Sha256);
    if (byte(profile, 0) != 1 || !device.product || !device.ports || !device.width || !device.height ||
        !version || !layout || target.value("product_id").toInt() != device.product ||
        target.value("ports").toInt() != device.ports || target.value("width").toInt() != device.width ||
        target.value("height").toInt() != device.height || target.value("layout_id").toInteger() != layout ||
        (combined && (profile.mid(13, 4) != "ASET" || profile.mid(17, 32) != assetHash)))
        fail(QStringLiteral("组合包目标与 APP 产品描述或素材 SHA-256 不匹配"));

    const auto keilTarget = target.value("keil_target").toString();
    const bool supported =
        (device.product == 1 && (keilTarget == "TD_009_F071_APP" || keilTarget == "TD_009_F072_APP")) ||
        (device.product == 2 && keilTarget == "P7360A_PANEL_F071") ||
        (device.product == 3 && keilTarget == "P7360B_PANEL_F071");
    const auto targetOffset = productTargetOffset(app);
    if (targetOffset >= 0 && byte(app, targetOffset + 4) != (keilTarget == "TD_009_F072_APP" ? 0x72 : 0x71))
        fail(QStringLiteral("APP 的 MCU 与归档目标不一致"));
    if (root.value("kind").toString() != "otazip" || !supported)
        fail(QStringLiteral("EJC 验收包缺少有效的 Keil 目标"));

    bool appListed = false, assetsListed = false;
    const auto appHash = QCryptographicHash::hash(app, QCryptographicHash::Sha256);
    for (const auto &item : components) {
        const auto component = item.toObject();
        const auto type = component.value("type").toString();
        const auto file = component.value("file").toString();
        const auto length = component.value("size").toInteger();
        const auto digest = component.value("sha256").toString().toLatin1();
        if (type == "mcu_app" && !appListed && file == "app.bin" && length == app.size() &&
            digest == appHash.toHex() && component.value("version").toInt() == version) {
            appListed = true;
        } else if (combined && type == "spi_assets" && !assetsListed && file == "assets.bin" &&
                   length == assets.size() && digest == assetHash.toHex()) {
            assetsListed = true;
        } else {
            fail(QStringLiteral("组合包组件类型、版本、长度或 SHA-256 无效"));
        }
    }
    if (!appListed || (combined && !assetsListed))
        fail(QStringLiteral("升级包缺少清单声明的组件"));
    QByteArray requiredHash;
    quint32 requiredSize = 0;
    if (!combined && app.mid(offset + 21, 4) == "ASET") {
        requiredHash = app.mid(offset + 25, 32);
        if (requiredHash.size() != 32)
            fail(QStringLiteral("APP 的素材依赖信息不完整"));
    }
    if (root.contains("requires")) {
        const auto dependencies = root.value("requires").toObject();
        const auto asset = dependencies.value("spi_assets").toObject();
        const auto size = asset.value("size").toInteger(-1);
        if (requiredHash.isEmpty() || dependencies.size() != 1 ||
            asset.value("sha256").toString().toLatin1() != requiredHash.toHex() ||
            (asset.contains("size") && (size < 1 || size > AssetLimit)))
            fail(QStringLiteral("素材依赖清单与 MCU 固件不匹配"));
        if (size > 0) requiredSize = static_cast<quint32>(size);
    }
    return {std::move(app), version, std::move(assets), layout, device, keilTarget, requiredHash, requiredSize};
}

static void verifyTicket(const QByteArray &ticket, const QByteArray &signature)
{
    if (ticket.size() != 124 || (!ticket.startsWith("OTAZIP01") && !ticket.startsWith("OTAZIP02")) || signature.size() < 8 || signature.size() > 72)
        fail(QStringLiteral("OTAZIP 签名记录无效"));
    if (!OtaSigningPublicKey[0])
        fail(QStringLiteral("此版本尚未配置受信任的 OTA 发布公钥"));
    const std::unique_ptr<BIO, decltype(&BIO_free)> pem(BIO_new_mem_buf(OtaSigningPublicKey, -1), BIO_free);
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        pem ? PEM_read_bio_PUBKEY(pem.get(), nullptr, nullptr, nullptr) : nullptr, EVP_PKEY_free);
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    char group[64]{};
    if (!key || !ctx || !EVP_PKEY_is_a(key.get(), "EC") ||
        EVP_PKEY_get_group_name(key.get(), group, sizeof(group), nullptr) != 1 ||
        QByteArray(group) != "prime256v1" ||
        EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
        EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char *>(signature.constData()), signature.size(),
                        reinterpret_cast<const unsigned char *>(ticket.constData()), ticket.size()) != 1)
        fail(QStringLiteral("OTAZIP 厂商签名校验失败"));
}

Upgrade readSignedBundle(const QByteArray &zip)
{
    if (zip.size() > BundleLimit) fail(QStringLiteral("OTAZIP 文件超出容量"));
    const std::unique_ptr<archive, decltype(&archive_read_free)> input(archive_read_new(), archive_read_free);
    if (!input || archive_read_support_format_zip(input.get()) != ARCHIVE_OK ||
        archive_read_open_memory(input.get(), zip.constData(), zip.size()) != ARCHIVE_OK)
        fail(QStringLiteral("无法打开素材组合包"));
    QByteArray image, assets, manifest, ticket, signature;
    archive_entry *entry = nullptr;
    int status;
    while ((status = archive_read_next_header(input.get(), &entry)) == ARCHIVE_OK) {
        const QByteArray name(archive_entry_pathname(entry));
        auto *data = name == "app.bin" ? &image : name == "assets.bin" ? &assets :
            name == "manifest.json" ? &manifest : name == "ticket.bin" ? &ticket :
            name == "ticket.sig" ? &signature : nullptr;
        const auto limit = name == "app.bin" ? AppLimit :
            name == "manifest.json" ? 16384 : name == "ticket.bin" ? 124 : name == "ticket.sig" ? 72 : AssetLimit;
        const auto size = archive_entry_size(entry);
        if (!data || !data->isEmpty() || archive_entry_filetype(entry) != AE_IFREG ||
            archive_entry_is_encrypted(entry) > 0 || size <= 0 || size > limit)
            fail(QStringLiteral("组合包含未知文件、重复文件或组件超出分区容量"));
        data->resize(size);
        qsizetype received = 0;
        while (received < size) {
            const auto count = archive_read_data(input.get(), data->data() + received, size - received);
            if (count <= 0)
                fail(QStringLiteral("组合包内容不完整"));
            received += count;
        }
        char excess;
        if (archive_read_data(input.get(), &excess, 1) != 0)
            fail(QStringLiteral("组合包内容或 CRC 无效"));
    }
    if (status != ARCHIVE_EOF || image.isEmpty() || manifest.isEmpty())
        fail(QStringLiteral("签名升级包不完整"));
    verifyTicket(ticket, signature);
    const auto hash = [](const QByteArray &data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256); };
    const auto meta = QJsonDocument::fromJson(manifest).object();
    const auto target = meta.value("target").toObject();
    const auto verification = meta.value("verification");
    if (!verification.isUndefined() && verification.toString() != "host")
        fail(QStringLiteral("升级清单的验签方式不受支持"));
    const bool archiveBound = meta.value("schema").toInteger() == 2;
    if (archiveBound != ticket.startsWith("OTAZIP02"))
        fail(QStringLiteral("签名协议与清单版本不匹配"));
    auto result = archiveBound ? parseArchiveBundle(meta, std::move(image), std::move(assets), ticket)
                               : parseManifestBundle(manifest, std::move(image), std::move(assets));
    // Packages issued before host verification was introduced require the SIG1 device protocol.
    result.requiresDeviceSignature = verification.isUndefined();
    const auto profile = archiveBound ? -1 : productTargetOffset(result.app);
    const bool combined = !result.assets.isEmpty();
    const auto dependency = result.requiredAssetSha256.isEmpty() ? QByteArray(32, char(0)) : result.requiredAssetSha256;
    if ((!archiveBound && (profile < 0 || le16(ticket, 8) != le16(result.app, profile + 4))) ||
        target.value("boot_target").toInteger() != le16(ticket, 8) ||
        le16(ticket, 10) < (result.requiresDeviceSignature ? 5 : 4) || meta.value("min_boot").toInteger() != le16(ticket, 10) ||
        le16(ticket, 12) != result.version || le16(ticket, 14) != (combined ? 3 : 1) ||
        le32(ticket, 16) != result.layout || le32(ticket, 20) != result.app.size() ||
        le32(ticket, 24) != (combined ? result.assets.size() : result.requiredAssetSize) ||
        ticket.mid(28, 32) != hash(result.app) || ticket.mid(60, 32) != (combined ? hash(result.assets) : dependency) ||
        ticket.mid(92, 32) != hash(manifest))
        fail(QStringLiteral("签名记录与升级清单或组件不匹配"));
    result.signedTicket = ticket;
    result.signature = signature;
    return result;
}

Upgrade readUpgrade(const QString &path)
{
    if (!path.endsWith(QStringLiteral(".otazip"), Qt::CaseInsensitive))
        fail(QStringLiteral("请选择 EJC 签名的 .otazip 升级包"));
    return readSignedBundle(readLimited(path, BundleLimit));
}

} // namespace ota
