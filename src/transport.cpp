#include "transport.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QList>
#include <QThread>

#ifndef Q_OS_ANDROID
#include <hidapi/hidapi.h>
#endif

#include <algorithm>
#include <array>
#include <optional>

namespace ota {
namespace {

constexpr int Report = 64;
#ifndef Q_OS_ANDROID
constexpr quint16 VendorId = 0xffff;
constexpr quint16 AppId = 0x0449;
constexpr quint16 BootId = 0x0448;

class HidLink final : public Link {
public:
    explicit HidLink(hid_device *handle) : handle_(handle, hid_close) {}

    void write(const QByteArray &payload) override
    {
        if (payload.size() > Report)
            fail(QStringLiteral("HID 报告过长"));
        QByteArray report(Report + 1, '\0');
        std::copy(payload.cbegin(), payload.cend(), report.begin() + 1);
        if (hid_write(handle_.get(), reinterpret_cast<const unsigned char *>(report.constData()),
                      report.size()) != report.size())
            fail(QStringLiteral("USB 写入失败，请检查设备连接"));
    }

    QByteArray read(int timeoutMs) override
    {
        std::array<unsigned char, Report + 1> raw{};
        const int count = hid_read_timeout(handle_.get(), raw.data(), raw.size(), timeoutMs);
        if (count < 0)
            fail(QStringLiteral("USB 连接已中断"));
        const bool hasId = count == Report + 1 && raw[0] == 0;
        return QByteArray(reinterpret_cast<const char *>(raw.data()) + hasId, count - hasId);
    }

private:
    std::unique_ptr<hid_device, decltype(&hid_close)> handle_;
};

class HidTransport final : public Transport {
public:
    QList<DeviceInfo> devices() override
    {
        QList<DeviceInfo> result;
        for (const auto id : {AppId, BootId}) {
            const std::unique_ptr<hid_device_info, decltype(&hid_free_enumeration)>
                list(hid_enumerate(VendorId, id), hid_free_enumeration);
            for (auto *p = list.get(); p; p = p->next) {
                result.append(DeviceInfo{id == AppId ? Mode::App : Mode::Boot, QByteArray(p->path),
                    p->serial_number ? QString::fromWCharArray(p->serial_number) : QString()});
            }
        }
        return result;
    }

    std::unique_ptr<Link> open(const DeviceInfo &device) override
    {
        if (auto *handle = hid_open_path(device.path.constData()))
            return std::make_unique<HidLink>(handle);
        return {};
    }
};

#endif

struct Connection {
    Mode mode;
    std::unique_ptr<Link> link;
};

Connection connect(Transport &transport, Mode mode, int timeoutMs)
{
    QDeadlineTimer deadline(timeoutMs);
    do {
        const auto devices = transport.devices();
        if (devices.size() > 1)
            fail(QStringLiteral("请只连接一台设备再升级"));
        if (!devices.isEmpty() && (mode == Mode::Any || devices.first().mode == mode)) {
            if (auto link = transport.open(devices.first()))
                return {devices.first().mode, std::move(link)};
        }
        if (!deadline.hasExpired())
            QThread::msleep(100);
    } while (!deadline.hasExpired());
    return {Mode::Any, {}};
}

QByteArray readUntil(Link &link, int timeoutMs, const std::function<bool(const QByteArray &)> &matches)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!deadline.hasExpired()) {
        auto reply = link.read(static_cast<int>(qMin<qint64>(deadline.remainingTime(), 120)));
        if (!reply.isEmpty() && matches(reply))
            return reply;
    }
    return {};
}

QByteArray bootCommand(Link &link, quint8 cmd, const QByteArray &payload = {}, int timeoutMs = 1500)
{
    link.write(QByteArray(1, char(cmd)) + payload);
    return readUntil(link, timeoutMs, [cmd](const QByteArray &reply) {
        return reply.size() >= 2 && byte(reply, 0) == (cmd | 0x40);
    });
}

void requireOk(const QByteArray &reply, const QString &operation)
{
    if (reply.size() < 2)
        fail(QStringLiteral("%1 超时，请检查连接和设备状态").arg(operation));
    if (byte(reply, 1))
        fail(QStringLiteral("%1 被设备拒绝（状态 %2）").arg(operation).arg(byte(reply, 1)));
}

void appWrite(Link &link, const QByteArray &command)
{
    link.write(QByteArray(1, char(command.size())) + command);
}

QString backgroundStatus(quint8 code)
{
    switch (code) {
    case 2: return QStringLiteral("设备正在接收另一笔传输");
    case 3: return QStringLiteral("数据长度或偏移不符");
    case 4: return QStringLiteral("收到的整图 CRC 不符");
    case 5: return QStringLiteral("背景格式或传输标识不符");
    case 6: return QStringLiteral("Flash 回读或背景槽切换校验失败");
    case 7: return QStringLiteral("背景槽擦除校验失败");
    case 8: return QStringLiteral("设备等待数据超时，请重新写入");
    default: return QStringLiteral("设备状态 %1").arg(code);
    }
}

QByteArray framedApp(Link &link, quint8 command, const QByteArray &arguments, int length,
                     std::optional<quint32> expected = {}, bool hasStatus = true,
                     int attempts = 3, int timeoutMs = 1500, std::optional<quint32> imageCrc = {},
                     bool optionalReply = false)
{
    const QByteArray prefix = QByteArray::fromHex("b04f") + char(command);
    const int offset = prefix.size() + hasStatus;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        appWrite(link, prefix + arguments);
        QDeadlineTimer deadline(timeoutMs);
        QByteArray stream;
        while (!deadline.hasExpired()) {
            stream += appPayload(link.read(static_cast<int>(qMin<qint64>(deadline.remainingTime(), 120))));
            const auto start = stream.indexOf(prefix);
            if (start < 0) {
                stream = stream.right(2);
                continue;
            }
            if (stream.size() - start < offset + length)
                continue;
            const auto result = stream.mid(start + offset, length);
            if (imageCrc && le32(result, 4) != *imageCrc) {
                stream.remove(0, start + offset + length);
                continue;
            }
            if (imageCrc && byte(stream, start + 3))
                fail(QStringLiteral("%1（设备已收 %2 字节）")
                     .arg(backgroundStatus(byte(stream, start + 3))).arg(le32(result, 0)));
            if (hasStatus && byte(stream, start + 3))
                fail(QStringLiteral("设备拒绝命令 0x%1（状态 %2）").arg(command, 2, 16, QLatin1Char('0'))
                     .arg(byte(stream, start + 3)));
            const bool valid = hasStatus || crc(result.left(32)) == le32(result, 32);
            if (valid && (!expected || le32(result, 0) == *expected))
                return result;
            stream.remove(0, start + (valid ? offset + length : 1));
        }
    }
    if (optionalReply) return {};
    fail(QStringLiteral("等待设备命令 0x%1 响应超时").arg(command, 2, 16, QLatin1Char('0')));
}

bool matchesTarget(const QByteArray &caps, const BundleTarget &target)
{
    return byte(caps, 0) == 1 && byte(caps, 1) == target.product &&
           byte(caps, 2) == target.ports && le16(caps, 3) == target.width &&
           le16(caps, 5) == target.height && le32(caps, 9) && byte(caps, 13) <= 1;
}

// A 0x02 response has only a B0 marker. UART telemetry uses 36-byte 55 B3 24
// frames on the same stream and can contain B0 or even a complete status pattern.
// Use this filter only for status/short legacy replies, never for binary digests.
class StatusStream {
public:
    void append(const QByteArray &report) {
        static const auto sync = QByteArray::fromHex("55b324");
        raw_ += appPayload(report);
        while (!raw_.isEmpty()) {
            const auto start = raw_.indexOf(sync);
            if (start < 0) {
                const int keep = raw_.endsWith(sync.left(2)) ? 2 : int(raw_.endsWith(sync.left(1)));
                bytes += raw_.left(raw_.size() - keep);
                raw_ = raw_.right(keep);
                break;
            }
            bytes += raw_.left(start);
            raw_.remove(0, start);
            if (raw_.size() < 36) break;
            raw_.remove(0, 36);
        }
    }
    QByteArray bytes;
private:
    QByteArray raw_;
};

QByteArray shortStatus(Link &link, int length, int timeoutMs, const std::function<bool(const QByteArray &)> &valid)
{
    StatusStream stream;
    QDeadlineTimer deadline(timeoutMs);
    while (!deadline.hasExpired()) {
        stream.append(link.read(static_cast<int>(qMin<qint64>(deadline.remainingTime(), 120))));
        while (!stream.bytes.isEmpty()) {
            const auto start = stream.bytes.indexOf(char(0xb0));
            if (start < 0) { stream.bytes.clear(); break; }
            stream.bytes.remove(0, start);
            if (stream.bytes.size() < length) break;
            const auto reply = stream.bytes.left(length);
            if (valid(reply)) return reply;
            stream.bytes.remove(0, 1);
        }
    }
    return {};
}

bool installedStatus(Link &link, const Upgrade &upgrade, int timeoutMs)
{
    auto request = QByteArray::fromHex("b04f02");
    QByteArray idle(1, char(0xb0));
    append16(idle, upgrade.version);
    idle.append(2, char(0)); // IDLE, zero boot attempts
    append16(idle, upgrade.version);
    const bool paired = upgrade.target.product != 0;
    if (paired) request += QByteArray::fromHex("b04f20");
    appWrite(link, request);
    QDeadlineTimer deadline(timeoutMs);
    StatusStream stream;
    const auto capsPrefix = QByteArray::fromHex("b04f2000");
    while (!deadline.hasExpired()) {
        stream.append(link.read(static_cast<int>(qMin<qint64>(deadline.remainingTime(), 120))));
        if (!paired) {
            if (stream.bytes.contains(idle)) return true;
            stream.bytes = stream.bytes.right(idle.size() - 1);
            continue;
        }
        // 0x02 and 0x20 were submitted in one OUT report. Accept the exact status
        // immediately before a matching model's complete 0x20 reply.
        const auto capsAt = stream.bytes.indexOf(capsPrefix);
        if (capsAt < 0) {
            stream.bytes = stream.bytes.right(idle.size() + capsPrefix.size() - 1);
            continue;
        }
        if (stream.bytes.size() < capsAt + 18) continue;
        const auto caps = stream.bytes.mid(capsAt + 4, 14);
        if (matchesTarget(caps, upgrade.target)) {
            return le16(caps, 7) == upgrade.version && capsAt >= idle.size() &&
                   stream.bytes.mid(capsAt - idle.size(), idle.size()) == idle;
        }
        stream.bytes.remove(0, capsAt + 1);
    }
    return false;
}

struct AssetIdentity {
    QByteArray digest;
    quint32 size;
};

// Old APPs ignore 0x2a. A later read-only capability reply tells us the command was
// consumed without an identity reply. A current APP can take much longer to hash SPI.
std::optional<AssetIdentity> readActiveAssetIdentity(Link &link, QString *failure = nullptr)
{
    const auto query = QByteArray::fromHex("b04f2a");
    const auto caps = QByteArray::fromHex("b04f20");
    appWrite(link, query);
    QDeadlineTimer deadline(90000);
    bool askedCaps = false;
    QByteArray stream;
    while (!deadline.hasExpired()) {
        // Control replies and display telemetry share one byte stream. A reply may
        // cross reports, or arrive in the same report as the capability barrier.
        stream += appPayload(link.read(120));
        while (!stream.isEmpty()) {
            const auto queryAt = stream.indexOf(query);
            const auto capsAt = askedCaps ? stream.indexOf(caps) : -1;
            if (queryAt < 0 && capsAt < 0) {
                stream = stream.right(2);
                break;
            }
            const bool identity = queryAt >= 0 && (capsAt < 0 || queryAt < capsAt);
            stream.remove(0, identity ? queryAt : capsAt);
            if (stream.size() < (identity ? 40 : 18)) break;
            if (identity && byte(stream, 3) == 0) {
                const auto size = le32(stream, 36);
                if (size && size <= AssetLimit) return AssetIdentity{stream.mid(4, 32), size};
            } else if (identity && byte(stream, 3) == 1) {
                if (failure) *failure = QStringLiteral("设备报告活动素材没有有效记录或读取校验失败");
                return std::nullopt;
            } else if (!identity && !byte(stream, 3) && byte(stream, 4) == 1 &&
                       le16(stream, 7) && le16(stream, 9) && le32(stream, 13) && byte(stream, 17) <= 1) {
                if (failure) *failure = QStringLiteral("设备仅响应了 0x20 能力查询，未返回 0x2A 素材指纹");
                return std::nullopt;
            }
            stream.remove(0, 1);
        }
        if (!askedCaps && deadline.remainingTime() < 89500) {
            appWrite(link, caps);
            askedCaps = true;
        }
    }
    if (failure) *failure = QStringLiteral("等待设备 0x2A 素材指纹超时");
    return std::nullopt;
}

QByteArray assetBinding(const Upgrade &upgrade, const QByteArray &hash, quint32 length)
{
    QByteArray args;
    append16(args, le16(upgrade.signedTicket, 8));
    append32(args, upgrade.layout);
    append32(args, length);
    append32(args, upgrade.app.size());
    append32(args, crc(upgrade.app));
    args += hash;
    return args;
}

int bindActiveAssets(Link &link, const QByteArray &binding)
{
    if (framedApp(link, 0x27, {}, 5, {}, true, 1, 1200) != QByteArray("ASET\x01", 5))
        fail(QStringLiteral("设备未确认素材核对能力"));
    return byte(framedApp(link, 0x28, binding, 1, {}, true, 1, 90000), 0);
}

bool supportsStandbyAssets(Link &link)
{
    // Older command parsers may interpret an unknown command's arguments as commands.
    return framedApp(link, 0x2c, {}, 4, {}, true, 1, 900, {}, true) == "ALT1";
}

int installAssets(Link &link, const Upgrade &upgrade, const Progress &progress, bool standbyProtocol)
{
    const auto caps = framedApp(link, 0x20, {}, 14);
    const auto product = byte(caps, 1);
    const auto ports = byte(caps, 2);
    const auto layout = le32(caps, 9);
    if (upgrade.target.product) {
        if (!matchesTarget(caps, upgrade.target))
            fail(QStringLiteral("设备型号、端口或屏幕规格与组合包不匹配"));
    } else if (byte(caps, 0) != 1 || le16(caps, 3) != 160 || le16(caps, 5) != 80 || byte(caps, 13) > 1 ||
               !((product == 2 && ports == 1 && layout == 0x20001) ||
                 (product == 3 && ports == 2 && layout == 0x30001))) {
        fail(QStringLiteral("当前设备与旧换屏板组合包不匹配"));
    }

    QByteArray args(1, char(product));
    append32(args, upgrade.layout);
    const auto size = static_cast<quint32>(upgrade.assets.size());
    append32(args, size);
    append32(args, crc(upgrade.assets));
    append32(args, upgrade.app.size());
    append32(args, crc(upgrade.app));
    if (standbyProtocol) {
        append16(args, upgrade.version);
        args += upgrade.signedTicket.mid(60, 32);
    }
    try {
        framedApp(link, standbyProtocol ? 0x2d : 0x21, args, 4, 0);
        int previous = -1;
        for (quint32 offset = 0; offset < size;) {
            const auto chunk = upgrade.assets.mid(offset, 48);
            QByteArray packet;
            append32(packet, offset);
            packet.append(char(chunk.size())).append(chunk);
            offset += chunk.size();
            framedApp(link, 0x22, packet, 4, offset);
            const auto percent = static_cast<int>(offset * 75 / size);
            if (percent != previous) {
                progress(percent, QStringLiteral("正在写入配套出厂素材"));
                previous = percent;
            }
        }
        if (standbyProtocol) {
            progress(75, QStringLiteral("设备正在回读完整素材并校验 SHA-256"));
            framedApp(link, 0x23, {}, 4, size, true, 2, 90000);
        } else {
            framedApp(link, 0x23, {}, 4, size);
        }
    } catch (...) {
        try { framedApp(link, 0x24, {}, 4); } catch (...) {}
        throw;
    }
    return byte(caps, 13) ^ 1;
}

} // namespace

QString bootTargetName(quint16 target)
{
    const QStringList products{QString(), QStringLiteral("TD009"), QStringLiteral("P7360A"), QStringLiteral("P7360B")};
    const int product = target >> 8;
    const int chip = target & 0xff;
    if (product > 0 && product < products.size() && (chip == 0x71 || chip == 0x72))
        return QStringLiteral("%1 · PY32F0%2").arg(products[product]).arg(chip, 2, 16, QLatin1Char('0'));
    return QStringLiteral("0x%1").arg(target, 4, 16, QLatin1Char('0'));
}

QString signedBootIssue(quint16 target, quint16 version, quint16 requiredTarget, quint16 minimumVersion)
{
    if (!target)
        return QStringLiteral("未读到设备 Boot 标识。此包要求 %1，最低 Boot %2。")
            .arg(bootTargetName(requiredTarget), versionText(minimumVersion));
    if (target != requiredTarget)
        return QStringLiteral("设备 Boot 型号为 %1，此包适用于 %2。").arg(bootTargetName(target), bootTargetName(requiredTarget));
    if (!version)
        return QStringLiteral("未读到 %1 的 Boot 版本。此包要求 Boot %2 或更高。")
            .arg(bootTargetName(target), versionText(minimumVersion));
    if (version < minimumVersion)
        return QStringLiteral("%1 当前 Boot %2，此包要求 Boot %3 或更高。")
            .arg(bootTargetName(target), versionText(version), versionText(minimumVersion));
    return {};
}

QByteArray appPayload(const QByteArray &report)
{
    if (report.isEmpty() || byte(report, 0) == 0 || byte(report, 0) >= Report ||
        report.size() <= byte(report, 0))
        return {};
    return report.mid(1, byte(report, 0));
}

#ifndef Q_OS_ANDROID
std::unique_ptr<Transport> usbTransport()
{
    struct HidRuntime {
        HidRuntime()
        {
            if (hid_init() != 0)
                fail(QStringLiteral("无法初始化 HIDAPI"));
        }
        ~HidRuntime() { hid_exit(); }
    };
    static const HidRuntime runtime;
    return std::make_unique<HidTransport>();
}

#endif

ProductInfo inspectProduct(Link &link)
{
    ProductInfo result;
    try {
        const auto boot = framedApp(link, 0x26, {}, 12, {}, true, 1, 350);
        if (boot.startsWith(QByteArray("BOOTTGT\x01", 8))) {
            result.bootTarget = le16(boot, 8);
            result.bootVersion = le16(boot, 10);
        }
    } catch (const std::exception &) {} // Older APPs have no Boot descriptor command.
    try {
        result.digest = framedApp(link, 0x25, {}, 36, {}, false, 2, 1500).left(32);
    } catch (const std::exception &) {}
    try {
        const auto caps = framedApp(link, 0x20, {}, 14, {}, true, 1, 450);
        const auto width = le16(caps, 3);
        const auto height = le16(caps, 5);
        if (byte(caps, 0) == 1 && byte(caps, 2) && byte(caps, 2) <= 32 &&
            width && height && width <= 4096 && height <= 4096)
            return {result.digest, le16(caps, 7), byte(caps, 1), byte(caps, 2), QSize(width, height), result.bootTarget, result.bootVersion};
    } catch (const std::exception &) {}
    appWrite(link, QByteArray::fromHex("b04f02"));
    const auto info = shortStatus(link, 5, 800, [](const QByteArray &reply) {
        return byte(reply, 3) <= 6 && byte(reply, 4) <= 3;
    });
    if (!info.isEmpty())
        result.version = le16(info, 1);
    return result;
}

void inspectActiveAssets(Link &link, ProductInfo &device)
{
    QString failure;
    const auto identity = readActiveAssetIdentity(link, &failure);
    if (!identity) fail(failure);
    device.assetDigest = identity->digest;
    device.assetSize = identity->size;
}

static std::unique_ptr<Link> openBackground(Transport &transport, QSize size)
{
    auto device = connect(transport, Mode::App, 2000);
    if (!device.link)
        fail(QStringLiteral("请连接处于 APP 模式的设备"));
    const auto caps = framedApp(*device.link, 0x20, {}, 14);
    const auto product = byte(caps, 1);
    if (byte(caps, 0) != 1 ||
        !((product == 1 && size == QSize(172, 320)) ||
          (product == 3 && size == QSize(160, 80))) ||
        QSize(le16(caps, 3), le16(caps, 5)) != size)
        fail(QStringLiteral("当前设备不支持该尺寸的背景写入"));
    return std::move(device.link);
}

static QByteArray backgroundReply(Link &link, int size)
{
    return shortStatus(link, size, 3000, [size](const QByteArray &reply) {
        return byte(reply, 1) <= 8 && (size == 2 || (byte(reply, 2) <= 1 && le32(reply, 3) <= 128 * 1024));
    });
}

static void writeBackgroundBlocks(Link &link, const QByteArray &wpg, const Progress &progress)
{
    const quint32 total = wpg.size();
    const quint32 checksum = crc(wpg);
    QByteArray begin;
    append32(begin, total);
    append32(begin, checksum);
    progress(0, QStringLiteral("正在准备背景槽"));
    quint32 offset = le32(framedApp(link, 0x16, begin, 8, {}, true, 3, 10000, checksum), 0);
    if (offset > total)
        fail(QStringLiteral("设备返回了无效的背景续传位置"));
    int previous = -1;
    if (offset)
        progress(offset * 97 / total, QStringLiteral("从设备已确认的 %1 字节继续传输").arg(offset));
    while (offset < total) {
        const auto count = qMin<quint32>(48, total - offset);
        QByteArray packet;
        append32(packet, checksum);
        append32(packet, offset);
        packet.append(char(count)).append(wpg.constData() + offset, count);
        packet.append(48 - count, char(0));
        try {
            framedApp(link, 0x17, packet, 8, offset + count, true, 3, 900, checksum);
        } catch (const std::exception &error) {
            fail(QStringLiteral("%1；上位机已确认 %2 / %3 字节，可重试同一张图")
                 .arg(QString::fromUtf8(error.what())).arg(offset).arg(total));
        }
        offset += count;
        const int percent = offset * 97 / total;
        if (percent != previous) {
            progress(percent, QStringLiteral("设备已接收背景数据"));
            previous = percent;
        }
    }
    progress(98, QStringLiteral("设备正在回读 Flash 并校验背景"));
    QByteArray commit;
    append32(commit, checksum);
    framedApp(link, 0x18, commit, 8, total, true, 3, 6000, checksum);
    progress(100, QStringLiteral("设备已校验并启用背景"));
}

void writeBackground(Transport &transport, const QByteArray &wpg, QSize size,
                     const Progress &progress, bool *legacyPending)
{
    if (legacyPending) *legacyPending = false;
    if (wpg.size() <= 10 || wpg.size() > 128 * 1024 - 16)
        fail(QStringLiteral("WPG 超出背景槽容量"));
    if (!wpg.startsWith("WYPG") || QSize(le16(wpg, 4), le16(wpg, 6)) != size)
        fail(QStringLiteral("WPG 图像尺寸与目标屏幕不一致"));
    auto link = openBackground(transport, size);
    const auto protocol = framedApp(*link, 0x15, {}, 3, {}, true, 2, 600, {}, true);
    if (!protocol.isEmpty()) {
        if (protocol != QByteArray("BG", 2) + char(1))
            fail(QStringLiteral("设备背景协议版本不受支持"));
        writeBackgroundBlocks(*link, wpg, progress);
        return;
    }

    if (legacyPending) *legacyPending = true;
    QByteArray begin = QByteArray::fromHex("b04f10");
    append32(begin, wpg.size());
    append32(begin, crc(wpg));
    appWrite(*link, begin);
    requireOk(backgroundReply(*link, 2), QStringLiteral("开始写入背景"));
    const int delayMs = size.width() == 160 ? 32 : 2;
    int previous = -1;
    for (qsizetype offset = 0; offset < wpg.size(); offset += 60) {
        const auto chunk = wpg.mid(offset, 60);
        appWrite(*link, chunk);
        QThread::msleep(delayMs);
        const int percent = (offset + chunk.size()) * 95 / wpg.size();
        if (percent != previous) {
            progress(percent, QStringLiteral("正在传输背景（旧版设备）"));
            previous = percent;
        }
    }
    QThread::msleep(500);
    const auto status = [&] {
        appWrite(*link, QByteArray::fromHex("b04f11"));
        return backgroundReply(*link, 7);
    };
    auto reply = status();
    if (!reply.isEmpty() && byte(reply, 1) == 2) {
        QThread::msleep(1000);
        reply = status();
    }
    if (!reply.isEmpty() && byte(reply, 1) > 2) {
        if (legacyPending) *legacyPending = false;
        fail(QStringLiteral("%1（旧版设备已收 %2 / %3 字节）")
             .arg(backgroundStatus(byte(reply, 1))).arg(le32(reply, 3)).arg(wpg.size()));
    }
    if (reply.isEmpty() || byte(reply, 1) != 1 || !byte(reply, 2) ||
        le32(reply, 3) != static_cast<quint32>(wpg.size()))
        fail(QStringLiteral("设备未确认背景写入成功，请等待设备退出接收状态"));
    if (legacyPending) *legacyPending = false;
    progress(100, QStringLiteral("背景已写入并由设备校验"));
}

void eraseBackground(Transport &transport, QSize size)
{
    auto link = openBackground(transport, size);
    appWrite(*link, QByteArray::fromHex("b04f12"));
    requireOk(backgroundReply(*link, 2), QStringLiteral("删除背景"));
    appWrite(*link, QByteArray::fromHex("b04f11"));
    const auto status = backgroundReply(*link, 7);
    if (status.isEmpty() || byte(status, 1) || byte(status, 2))
        fail(QStringLiteral("设备未确认背景已经删除"));
}

void install(Transport &transport, const Upgrade &upgrade, const Progress &progress)
{
    if (upgrade.signedTicket.size() != 124 || upgrade.signature.isEmpty())
        fail(QStringLiteral("升级包缺少签名记录"));
    validateApp(upgrade.app);
    if (!upgrade.version)
        fail(QStringLiteral("固件版本号无效"));
    const bool combined = !upgrade.assets.isEmpty();
    bool sentAssets = false;
    QString reusedSlot;
    const auto show = [&](int percent, const QString &message) {
        progress(sentAssets ? 75 + percent / 4 : percent, message);
    };

    const auto targetOffset = upgrade.archiveBound() ? -1 : productTargetOffset(upgrade.app);
    if (!upgrade.archiveBound() && (targetOffset < 0 || le16(upgrade.app, targetOffset + 4) != le16(upgrade.signedTicket, 8)))
        fail(QStringLiteral("签名记录与 APP 的 Boot 目标不匹配"));
    const quint16 imageTarget = le16(upgrade.signedTicket, 8);
    const auto devices = transport.devices();
    int assetSlot = -1;
    Connection connection{Mode::Any, {}};
    const bool reuseAssets = !upgrade.requiredAssetSha256.isEmpty();
    const bool bootRecovery = !combined && !reuseAssets && devices.size() == 1 &&
                              devices.first().mode == Mode::Boot;
    if (!bootRecovery) {
        auto device = connect(transport, Mode::App, 2000);
        if (!device.link)
            fail(QStringLiteral("EJC 验收包需要连接一块正在运行 APP 的目标设备"));
        const auto caps = framedApp(*device.link, 0x20, {}, 14);
        if (!matchesTarget(caps, upgrade.target))
            fail(QStringLiteral("设备型号、端口或屏幕规格与验收包不匹配"));
        const auto descriptor = framedApp(*device.link, 0x26, {}, 12);
        const bool valid = descriptor.startsWith(QByteArray("BOOTTGT\x01", 8));
        const auto issue = signedBootIssue(valid ? le16(descriptor, 8) : 0, valid ? le16(descriptor, 10) : 0,
                                           imageTarget, le16(upgrade.signedTicket, 10));
        if (!issue.isEmpty()) fail(issue);
        if (upgrade.requiresDeviceSignature && framedApp(*device.link, 0x29, {}, 4, {}, true, 1, 1500, {}, true) != "SIG1")
            fail(QStringLiteral("此旧包要求设备验签，请从 EJC 重新生成适用的 .otazip。"));
        bool tryReuse = reuseAssets;
        const auto expectedHash = combined ? upgrade.signedTicket.mid(60, 32) : upgrade.requiredAssetSha256;
        const auto expectedSize = combined ? le32(upgrade.signedTicket, 24) : upgrade.requiredAssetSize;
        const bool probeBothSlots = combined && upgrade.archiveBound() && le32(caps, 9) == upgrade.layout;
        auto binding = assetBinding(upgrade, expectedHash, expectedSize);
        const int activeSlot = byte(caps, 13);
        if (probeBothSlots) {
            progress(0, QStringLiteral("正在核对组合包和在用素材的 SHA-256、长度"));
            const auto identity = readActiveAssetIdentity(*device.link);
            // 0x28 can directly measure an unrecorded factory slot.
            tryReuse = !identity || (identity->size == expectedSize && identity->digest == expectedHash);
            if (!identity)
                progress(0, QStringLiteral("设备未报告素材指纹，正在按签名长度核验工厂槽原始字节"));
        }
        if (tryReuse) {
            if (le32(caps, 9) != upgrade.layout)
                fail(QStringLiteral("无法确认素材适用的 MCU 或布局，请使用配套组合包"));
            progress(0, QStringLiteral("正在核对并绑定当前素材槽"));
            try {
                assetSlot = bindActiveAssets(*device.link, binding);
            } catch (const std::exception &error) {
                if (!combined)
                    fail(QStringLiteral("无法确认设备在用素材，请使用 MCU＋素材组合包。%1").arg(QString::fromUtf8(error.what())));
            }
            if (assetSlot >= 0 && assetSlot != activeSlot)
                fail(QStringLiteral("核对期间设备的素材槽发生变化，请重试"));
            if (assetSlot >= 0) reusedSlot = QStringLiteral("当前槽 %1").arg(assetSlot);
        }
        bool standbyProtocol = false;
        if (combined && upgrade.archiveBound() && assetSlot < 0) {
            try {
                standbyProtocol = supportsStandbyAssets(*device.link);
                if (standbyProtocol && probeBothSlots) {
                    progress(0, QStringLiteral("正在核对备用素材槽 %1 的长度和 SHA-256").arg(activeSlot ^ 1));
                    append16(binding, upgrade.version);
                    assetSlot = byte(framedApp(*device.link, 0x2b, binding, 1, {}, true, 1, 90000), 0);
                }
            } catch (const std::exception &error) {
                progress(0, QStringLiteral("设备未确认备用素材。%1").arg(QString::fromUtf8(error.what())));
            }
            if (assetSlot >= 0 && assetSlot != (activeSlot ^ 1))
                fail(QStringLiteral("设备返回的备用槽与核对前的槽位不一致，请重新连接后重试"));
            if (assetSlot >= 0) reusedSlot = QStringLiteral("备用槽 %1").arg(assetSlot);
        }
        if (assetSlot >= 0) {
            progress(0, QStringLiteral("配套素材已实测匹配，复用%1，仅传 APP，素材发送 0 字节").arg(reusedSlot));
        } else if (combined) {
            progress(0, QStringLiteral("正在传输组合包内的配套素材（%1 字节）").arg(upgrade.assets.size()));
            assetSlot = installAssets(*device.link, upgrade, progress, standbyProtocol);
            sentAssets = true;
        }
        connection = std::move(device);
    }


    show(0, QStringLiteral("正在连接设备"));
    if (!connection.link) connection = connect(transport, Mode::Any, 2000);
    if (!connection.link)
        fail(QStringLiteral("未找到 USB HID 设备"));

    if (connection.mode == Mode::App) {
        const auto caps = framedApp(*connection.link, 0x20, {}, 14);
        if (!matchesTarget(caps, upgrade.target)) fail(QStringLiteral("进入 Boot 前目标设备核对失败"));
        show(3, QStringLiteral("等待 Boot 重新枚举"));
        appWrite(*connection.link, QByteArray::fromHex("b04f01"));
        // Boot re-enumeration and the subsequent handshake acknowledge the switch.
        connection.link.reset();
        connection = connect(transport, Mode::Boot, 15000);
        if (!connection.link)
            fail(QStringLiteral("设备未以 Boot 模式重新连接"));
    }

    auto &boot = *connection.link;
    boot.write(QByteArray(Report, '\x7f'));
    if (readUntil(boot, 1500, [](const QByteArray &r) { return byte(r, 0) == 0x79; }).isEmpty())
        fail(QStringLiteral("Boot 握手超时"));
    const auto status = bootCommand(boot, 0xa0);
    requireOk(status, QStringLiteral("读取 Boot 状态"));
    if (status.size() < 38 || le16(status, 28) == 0xffff || !le32(status, 34))
        fail(QStringLiteral("Boot 未识别可用的外挂 Flash 暂存区"));

    const auto descriptor = status.mid(50, 12);
    const bool productBoot = descriptor.size() == 12 && descriptor.startsWith(QByteArray("BOOTTGT\x01", 8));
    const auto issue = signedBootIssue(productBoot ? le16(descriptor, 8) : 0, productBoot ? le16(descriptor, 10) : 0,
                                       imageTarget, le16(upgrade.signedTicket, 10));
    if (!issue.isEmpty()) fail(issue);
    QByteArray ticketHash;
    if (upgrade.requiresDeviceSignature) {
        const auto capabilities = bootCommand(boot, 0xa8);
        requireOk(capabilities, QStringLiteral("查询 Boot 验签能力"));
        if (capabilities.mid(2,4) != "SIG1") fail(QStringLiteral("Boot 未确认签名安装协议"));
        ticketHash = QCryptographicHash::hash(upgrade.signedTicket, QCryptographicHash::Sha256);
        const auto proof = upgrade.signedTicket + upgrade.signature;
        for (int offset = 0; offset < proof.size(); ) {
            const auto chunk = proof.mid(offset, 56);
            QByteArray frame;
            append16(frame, offset);
            append16(frame, proof.size());
            frame.append(char(chunk.size())).append(chunk);
            const auto ack = bootCommand(boot, 0xa9, frame);
            requireOk(ack, QStringLiteral("传输签名记录"));
            offset += chunk.size();
            if (ack.size() < 4 || le16(ack, 2) != offset) fail(QStringLiteral("Boot 签名记录偏移不一致"));
        }
        const auto ack = bootCommand(boot, 0xaa, ticketHash, 60000);
        requireOk(ack, QStringLiteral("设备验证发布签名"));
        if (ack.mid(2,32) != ticketHash) fail(QStringLiteral("Boot 验签回执与本包不一致"));
    }
    const auto size = static_cast<quint32>(upgrade.app.size());
    QByteArray begin;
    if (upgrade.archiveBound()) {
        begin += "OTAZIP02";
        append16(begin, imageTarget);
        append16(begin, le16(upgrade.signedTicket, 10));
        append16(begin, upgrade.version);
        append32(begin, size);
        append32(begin, crc(upgrade.app));
        begin += upgrade.signedTicket.mid(28, 32);
    } else {
        append32(begin, size + ImageHeader);
        append32(begin, crc(upgrade.app));
        append16(begin, imageTarget);
        append16(begin, upgrade.version);
        append32(begin, size);
        append32(begin, QDateTime::currentSecsSinceEpoch());
        if (targetOffset >= 0) append32(begin, static_cast<quint32>(targetOffset));
    }
    show(5, QStringLiteral("正在擦除暂存区"));
    requireOk(bootCommand(boot, upgrade.archiveBound() ? 0xad : 0xa1, begin, 8000), QStringLiteral("开始下载"));

    int previous = -1;
    for (quint32 sent = 0, sequence = 0; sent < size; ++sequence) {
        const auto chunk = upgrade.app.mid(sent, 60);
        QByteArray packet;
        append16(packet, sequence);
        packet.append(char(chunk.size())).append(chunk);
        bool accepted = false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            const auto reply = bootCommand(boot, 0xa2, packet, 1200);
            if (reply.size() >= 4 && !byte(reply, 1) && le16(reply, 2) == sequence) {
                accepted = true;
                break;
            }
        }
        if (!accepted)
            fail(QStringLiteral("固件数据包 %1 重试失败，请重新连接后重试").arg(sequence));
        sent += chunk.size();
        const auto percent = static_cast<int>(5 + 75 * sent / size);
        if (percent != previous) {
            show(percent, QStringLiteral("正在传输 APP"));
            previous = percent;
        }
    }
    show(82, QStringLiteral("设备正在校验镜像"));
    const auto verified = bootCommand(boot, upgrade.requiresDeviceSignature ? 0xab : 0xa3, ticketHash, upgrade.requiresDeviceSignature ? 90000 : 10000);
    requireOk(verified, QStringLiteral("暂存镜像校验"));
    if (upgrade.requiresDeviceSignature && verified.mid(2,32) != ticketHash) fail(QStringLiteral("设备未确认签名组件摘要"));
    if (!upgrade.requiresDeviceSignature && (verified.size() < 6 || le32(verified, 2) != crc(upgrade.app)))
        fail(QStringLiteral("Boot 回读的暂存 CRC 与签名包中的 MCU 不一致"));
    show(90, QStringLiteral("设备正在安装固件"));
    requireOk(bootCommand(boot, upgrade.requiresDeviceSignature ? 0xac : 0xa4, ticketHash, upgrade.requiresDeviceSignature ? 90000 : 20000), QStringLiteral("安装固件"));
    connection.link.reset();

    verifyInstalled(transport, upgrade, assetSlot, show);
    progress(100, QStringLiteral("升级完成，设备已确认启动。APP 发送 %1 字节，素材发送 %2 字节%3")
        .arg(upgrade.app.size()).arg(sentAssets ? upgrade.assets.size() : 0)
        .arg(reusedSlot.isEmpty() ? QString() : QStringLiteral("（复用%1）").arg(reusedSlot)));
}

void verifyInstalled(Transport &transport, const Upgrade &upgrade, int assetSlot, const Progress &progress)
{
    progress(95, QStringLiteral("正在确认设备启动和安装序号"));
    // A schema 2 APP may hash the entire external slot before confirming installation.
    QDeadlineTimer deadline(upgrade.archiveBound() ? 100000 : 20000);
    while (!deadline.hasExpired()) {
        auto app = connect(transport, Mode::App, 1000);
        if (app.link) {
            bool confirmed = false;
            try {
                // Let one request wait through the APP's synchronous whole-slot SHA.
                // Only a completed status pair, disconnect, or bounded timeout causes another query.
                confirmed = installedStatus(*app.link, upgrade, static_cast<int>(qMin<qint64>(
                    deadline.remainingTime(), upgrade.archiveBound() ? 80000 : 4000)));
            } catch (const std::exception &) {}
            if (confirmed) {
                if (!upgrade.assets.isEmpty() || !upgrade.keilTarget.isEmpty()) {
                    const auto digest = framedApp(*app.link, 0x25, {}, 36, {}, false).left(32);
                    if (digest != QCryptographicHash::hash(upgrade.app, QCryptographicHash::Sha256))
                        fail(QStringLiteral("重启后的固件号与升级包不匹配"));
                    if (assetSlot >= 0 && upgrade.target.product) {
                        const auto caps = framedApp(*app.link, 0x20, {}, 14);
                        if (!matchesTarget(caps, upgrade.target) || le32(caps, 9) != upgrade.layout ||
                            byte(caps, 13) != assetSlot)
                            fail(QStringLiteral("重启后的素材槽与升级时核对的槽不一致"));
                    }
                }
                if (upgrade.archiveBound()) {
                    progress(98, QStringLiteral("正在回读活动素材并核对归档 SHA-256 和长度"));
                    ProductInfo running;
                    inspectActiveAssets(*app.link, running);
                    if (running.assetDigest != upgrade.signedTicket.mid(60, 32) ||
                        running.assetSize != le32(upgrade.signedTicket, 24))
                        fail(QStringLiteral("重启后的在用素材与归档不一致"));
                }
                return;
            }
        }
        QThread::msleep(200);
    }
    fail(QStringLiteral("设备未确认目标版本 %1，请查看设备是否已回滚").arg(upgrade.displayVersion()));
}

} // namespace ota
