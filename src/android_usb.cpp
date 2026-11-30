#include "android_usb.h"

#include <QCoreApplication>
#include <QJniArray>
#include <QJniObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace ota {
namespace {

constexpr auto UsbHost = "org/chargestudio/UsbHost";
constexpr int ReportSize = 64;

class AndroidLink final : public Link {
public:
    explicit AndroidLink(QJniObject session) : session_(std::move(session)) {}
    ~AndroidLink() override { session_.callMethod<void>("close"); }

    void write(const QByteArray &payload) override
    {
        if (payload.size() > ReportSize)
            fail(QStringLiteral("HID 报告过长"));
        QByteArray report(ReportSize, '\0');
        std::copy(payload.cbegin(), payload.cend(), report.begin());
        const auto data = QJniArray<jbyte>::fromContainer(report);
        if (!session_.callMethod<jboolean>("write", "([B)Z", data.object()))
            fail(QStringLiteral("USB 写入失败，请检查设备连接"));
    }

    QByteArray read(int timeoutMs) override
    {
        const auto data = session_.callObjectMethod("read", "(I)[B", timeoutMs);
        if (!data.isValid())
            fail(QStringLiteral("USB 连接已中断"));
        return QJniArray<jbyte>(data).toContainer<QByteArray>();
    }

private:
    QJniObject session_;
};

class AndroidTransport final : public Transport {
public:
    QList<DeviceInfo> devices() override
    {
        const auto context = QNativeInterface::QAndroidApplication::context();
        const auto json = QJniObject::callStaticObjectMethod(UsbHost, "devices",
            "(Landroid/content/Context;)Ljava/lang/String;", context.object());
        QList<DeviceInfo> result;
        const auto entries = QJsonDocument::fromJson(json.toString().toUtf8()).array();
        for (const auto &entry : entries) {
            const auto item = entry.toObject();
            result.append(DeviceInfo{item.value("boot").toBool() ? Mode::Boot : Mode::App,
                item.value("path").toString().toUtf8(), item.value("serial").toString()});
        }
        return result;
    }

    std::unique_ptr<Link> open(const DeviceInfo &device) override
    {
        const auto context = QNativeInterface::QAndroidApplication::context();
        const auto path = QJniObject::fromString(QString::fromUtf8(device.path));
        const auto session = QJniObject::callStaticObjectMethod(UsbHost, "open",
            "(Landroid/content/Context;Ljava/lang/String;)Lorg/chargestudio/UsbHost$Session;",
            context.object(), path.object());
        if (session.isValid())
            return std::make_unique<AndroidLink>(session);
        return {};
    }
};

} // namespace

std::unique_ptr<Transport> usbTransport()
{
    return std::make_unique<AndroidTransport>();
}

bool usbPermissionPending()
{
    return QJniObject::callStaticMethod<jboolean>(UsbHost, "permissionPending", "()Z");
}

void retryUsbPermission()
{
    QJniObject::callStaticMethod<void>(UsbHost, "allowRetry", "()V");
}

} // namespace ota
