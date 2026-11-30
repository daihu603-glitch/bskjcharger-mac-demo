#include "transport.h"
#include "image.h"
#include "online_release.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QThread>
#include <QSslCertificate>
#include <QSslConfiguration>

#include <iostream>

namespace {


void check(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error(description);
}

void save(const QString &path, const QByteArray &data)
{
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "Unable to save fixture");
}

void checkFragmentedAssetIdentity()
{
    class Link final : public ota::Link {
    public:
        const QByteArray digest = QCryptographicHash::hash("asset", QCryptographicHash::Sha256);
        QList<QByteArray> chunks;
        bool legacy = false;

        void write(const QByteArray &request) override
        {
            if (request == QByteArray::fromHex("03b04f2a")) return;
            check(request == QByteArray::fromHex("03b04f20"), "Unexpected command during delayed asset read");
            const auto caps = QByteArray::fromHex("b04f2000010104ac00400108000100010000");
            if (legacy) {
                chunks << QByteArray::fromHex("8502b0") << caps.mid(1, 6) << (caps.mid(7) + "tail");
                return;
            }
            QByteArray identity = QByteArray::fromHex("b04f2a00") + digest;
            ota::append32(identity, 3607079);
            // The last report contains the remaining SHA bytes, size, following caps reply, and telemetry.
            chunks << (QByteArray("telemetry") + identity.left(2)) << identity.mid(2, 11)
                   << (identity.mid(13) + caps + "tail");
        }

        QByteArray read(int timeoutMs) override
        {
            if (chunks.isEmpty()) {
                QThread::msleep(timeoutMs);
                return {};
            }
            const auto bytes = chunks.takeFirst();
            return (QByteArray(1, char(bytes.size())) + bytes).leftJustified(64, 0);
        }
    };
    Link link;
    ota::ProductInfo device;
    ota::inspectActiveAssets(link, device);
    check(device.assetDigest == link.digest && device.assetSize == 3607079, "Fragmented or coalesced asset identity was lost");
    Link old;
    old.legacy = true;
    QElapsedTimer elapsed;
    elapsed.start();
    bool rejected = false;
    try { ota::inspectActiveAssets(old, device); }
    catch (const std::exception &error) { rejected = QString::fromUtf8(error.what()).contains("0x20"); }
    check(rejected && elapsed.elapsed() < 4000, "Fragmented legacy capability barrier was lost");
}

void checkOfflineCatalog()
{
    QTemporaryDir dir;
    check(dir.isValid(), "Cannot create offline catalog fixture");
    const QString path = dir.filePath("archive-catalog.json");
    check(release::readArchiveCatalog(path).isEmpty(), "Offline catalog should be optional");
    QByteArray catalog = R"({"schema":1,"releases":[{"schema":2,"verification":"host","release_version":"2.0.0","release_tag":"device/v2.0.0","target":{"product_id":1,"ports":4,"width":172,"height":320,"boot_target":369},"version":8,"min_boot":6,"size":96,"file":"firmware.otazip","url":"file:///ignored.otazip","components":["mcu_app"],"app_sha256":"APP","asset_sha256":"ASSET","asset_size":20,"sha256":"PACKAGE"}]})";
    catalog.replace("APP", QByteArray(64, 'a')).replace("ASSET", QByteArray(64, 'b')).replace("PACKAGE", QByteArray(64, 'c'));
    save(path, catalog);
    const auto offline = release::readArchiveCatalog(path);
    check(offline.size() == 1 && offline[0].url.isEmpty(), "Imported a download URL from an offline catalog");
    auto entry = offline[0];
    ota::ProductInfo board{entry.appDigest, 0, 1, 4, QSize(172,320), 369, 6, entry.assetDigest, entry.assetSize};
    check(release::identifyRelease(offline, board) == "2.0.0", "Full offline asset and APP identity did not resolve");
    check(release::availableFor({}, board, true, offline).isEmpty(), "Offline catalog supplied a download candidate");
    QByteArray identities = R"({"schema":1,"identities":[{"release_version":"2.0.0","release_tag":"device/v2.0.0","target":{"product_id":1,"ports":4,"width":172,"height":320,"boot_target":369},"app_sha256":"APP","asset_sha256":"ASSET","asset_size":20}]})";
    identities.replace("APP", board.digest.toHex()).replace("ASSET", board.assetDigest.toHex());
    save(path, identities);
    const auto archived = release::readArchiveCatalog(path);
    check(archived.size() == 1 && archived[0].url.isEmpty() && archived[0].components.isEmpty() &&
          release::identifyRelease(archived, board) == "2.0.0", "An unsigned internal archive could not be identified offline");
    check(release::identifyRelease(archived + offline, board) == "2.0.0", "Public and private copies of one identity disagreed");
    auto combined = entry;
    combined.components.append("spi_assets");
    combined.size += combined.assetSize;
    combined.url = QUrl("https://updates.example/combined.otazip");
    auto single = entry;
    single.url = QUrl("https://updates.example/mcu.otazip");
    auto preferred = [&](const release::Entry &other) {
        return release::downloadForInstall(combined, {combined, other}, board).url;
    };
    check(preferred(single) == single.url, "Matching assets should select the smaller signed download");
    check(preferred(entry) == combined.url, "Offline record was used as a download");
    single.releaseTag += "-other";
    check(preferred(single) == combined.url, "Selected an MCU package from another archive");
    single.releaseTag = combined.releaseTag;
    board.assetSize++;
    check(preferred(single) == combined.url, "Ignored a different active asset length");
    board.assetSize--;
    board.assetDigest[0] ^= 1;
    check(preferred(single) == combined.url, "Ignored a different measured active asset digest");
    board.assetDigest = combined.assetDigest;
    entry.releaseTag = "other/v2.0.0";
    check(release::identifyRelease(QList<release::Entry>{entry} + offline, board).isEmpty(), "Conflicting catalog tags resolved");
    board.assetDigest.clear();
    check(release::identifyRelease(offline, board).isEmpty(), "Resolved with only one measured fingerprint");
}

std::pair<QByteArray, QString> fetch(QNetworkAccessManager &network, const QUrl &url,
                                     qsizetype limit)
{
    std::pair<QByteArray, QString> result;
    QEventLoop wait;
    bool finished = false;
    release::getHttps(network, url, limit, 5000, [&](QByteArray bytes, QString error) {
        result = {std::move(bytes), std::move(error)};
        finished = true;
        wait.quit();
    });
    if (!finished)
        wait.exec();
    return result;
}

void checkOnline(const QUrl &url, const QString &certificate)
{
    QNetworkAccessManager network;
    auto http = url;
    http.setScheme(QStringLiteral("http"));
    check(!fetch(network, http, 1024).second.isEmpty(), "HTTP was accepted");
    check(!fetch(network, url, release::CatalogLimit).second.isEmpty(), "Untrusted HTTPS certificate was accepted");
    QFile certificateFile(certificate);
    check(certificateFile.open(QIODevice::ReadOnly), "Cannot read test CA");
    const auto roots = QSslCertificate::fromData(certificateFile.readAll());
    check(roots.size() == 1, "Invalid test CA");
    auto tls = QSslConfiguration::defaultConfiguration();
    tls.addCaCertificates(roots);
    QSslConfiguration::setDefaultConfiguration(tls);
    QNetworkAccessManager trusted;
    const auto [body, catalogError] = fetch(trusted, url, release::CatalogLimit);
    if (!catalogError.isEmpty())
        ota::fail(catalogError);
    const auto entries = release::parseCatalog(body, url);
    const ota::ProductInfo device{{}, 6, 1, 4, QSize(172, 320), 0x171, 4};
    const auto matches = release::availableFor(entries, device);
    check(matches.size() == 2 && matches[0].version == 8 && matches[1].version == 7, "Wrong release filtering");
    const auto [package, packageError] = fetch(trusted, matches[0].url, matches[0].size);
    if (!packageError.isEmpty())
        ota::fail(packageError);
    bool rejected = false;
    try { release::verifyPackage(matches[0], package); }
    catch (const std::exception &) { rejected = true; }
    check(rejected, "Unsigned online archive was accepted even though its catalog hash matches");
    rejected = false;
    try { release::verifyPackage(matches[0], QByteArray(package.size(), 'x')); }
    catch (const std::exception &) { rejected = true; }
    check(rejected, "Tampered package was accepted");
    check(!fetch(trusted, matches[0].url, matches[0].size - 1).second.isEmpty(), "Oversized response accepted");
    auto badCatalog = body;
    badCatalog.replace("files/fw.otazip", "https://example.invalid/fw.otazip");
    rejected = false;
    try { release::parseCatalog(badCatalog, url); }
    catch (const std::exception &) { rejected = true; }
    check(rejected, "Cross-origin package URL was accepted");
    check(!fetch(trusted, url.resolved(QUrl(QStringLiteral("redirect"))), 1024).second.isEmpty(),
          "Cross-origin redirect was accepted");
    std::cout << "HTTPS, certificate checks, model/version filter, length, hash and redirects passed\n";
}

class Board final : public ota::Transport {
public:
    ota::Mode mode = ota::Mode::App;
    QByteArray firmware;
    QByteArray assets;
    ota::BundleTarget target{1, 4, 172, 320};
    quint32 layout = 0x10001;
    quint16 bootTarget = 0, bootVersion = 4;
    QByteArray expectedProof, receivedProof, verifiedTicket;
    bool secureEnd = false;
    QByteArray descriptor() const {
        if (!bootTarget) return QByteArray(12, '\0');
        QByteArray data("BOOTTGT\x01", 8);
        ota::append16(data, bootTarget);
        ota::append16(data, bootVersion);
        return data;
    }
    quint32 assetLength = 0, assetCrc = 0;
    quint32 pairedSize = 0, pairedCrc = 0;
    bool assetsFinished = false;
    QByteArray activeAssetHash, archiveHash;
    quint32 activeAssetSize = 0;
    bool noLegacyAssetIdentity = false, rejectAssetBinding = false, wrongFinalIdentity = false;
    int bindingRequests = 0;
    QByteArray standbyAssetHash, requestedAssetHash;
    quint32 standbyAssetSize = 0;
    quint16 assetSequence = 0;
    bool supportsStandby = false, advertisedStandby = false, rejectStandby = false;
    bool slowArchiveFinish = false;
    bool pendingFirstStatus = false;
    int pairedStatusQueries = 0;
    bool standbyBound = false, wrongStandbyReply = false, wrongFinalSlot = false;
    int standbyRequests = 0;
    int activeSlot = 0;
    quint32 expectedSize = 0;
    quint32 expectedCrc = 0;
    quint16 version = 0;
    QByteArray background;
    quint32 backgroundCrc = 0;
    bool dropBlockAck = false;
    bool blockRetried = false;
    bool rejectBackground = false;
    bool rejectErase = false, stillActiveAfterErase = false;
    bool oldAckSent = false;
    bool installed = false;

    QByteArray capabilities() const {
        QByteArray data = QByteArray::fromHex("b04f200001");
        data.append(char(target.product)).append(char(target.ports));
        ota::append16(data, target.width);
        ota::append16(data, target.height);
        ota::append16(data, version);
        ota::append32(data, layout);
        data.append(char(activeSlot));
        return data;
    }

    QList<ota::DeviceInfo> devices() override { return {{mode, {}, {}}}; }

    std::unique_ptr<ota::Link> open(const ota::DeviceInfo &) override
    {
        class Connection final : public ota::Link {
        public:
            Connection(Board &board) : board_(board) {}

            void write(const QByteArray &report) override
            {
                using namespace ota;
                if (board_.mode == Mode::App) {
                    check(report.at(1) == char(0xb0) && report.at(2) == char(0x4f), "Bad APP command");
                    const int command = byte(report, 3);
                    if (command == 2) {
                        QByteArray status(1, char(0xb0));
                        append16(status, board_.version);
                        status.append(2, '\0');
                        append16(status, board_.version);
                        if (report.mid(4) == QByteArray::fromHex("b04f20")) {
                            ++board_.pairedStatusQueries;
                            const auto caps = board_.capabilities();
                            if (board_.pendingFirstStatus && board_.pairedStatusQueries == 1) {
                                // An exact, misleading IDLE status and matching 0x20 inside telemetry.
                                auto telemetry = (QByteArray::fromHex("55b324") + status + caps).leftJustified(36, 0);
                                status[3] = 5; status[4] = 1;
                                status = telemetry + status;
                                statusDelay_.start();
                            }
                            // Physical TD009 raw8 trace: INFO and first 11 bytes of CAPS
                            // in one report, the remaining 7 bytes in the next.
                            status += caps.left(11);
                            pendingReport_ = QByteArray(1, char(7)) + caps.mid(11);
                        }
                        response_ = QByteArray(1, char(status.size())) + status;
                    } else if (command == 1) {
                        board_.mode = Mode::Boot;
                        response_ = QByteArray::fromHex("02b000");
                    } else {
                        QByteArray payload = QByteArray::fromHex("b04f") + char(command);
                        if (command != 0x25)
                            payload.append('\0');
                        switch (command) {
                        case 0x12: {
                            // A fake two-byte OK in telemetry, then the real reply split at B0.
                            const auto bytes = QByteArray::fromHex("55b324b000").leftJustified(36, 0) + char(0xb0);
                            response_ = QByteArray(1, char(bytes.size())) + bytes;
                            pendingReport_ = QByteArray(1, char(1)) + char(board_.rejectErase ? 7 : 0);
                            return;
                        }
                        case 0x11:
                            payload = QByteArray::fromHex("b000");
                            payload.append(char(board_.stillActiveAfterErase));
                            append32(payload, 0);
                            break;
                        case 0x15: payload += QByteArray("BG", 2) + char(1); break;
                        case 0x16:
                            board_.backgroundCrc = le32(report, 8);
                            append32(payload, board_.background.size());
                            append32(payload, board_.backgroundCrc);
                            break;
                        case 0x17: {
                            const auto offset = le32(report, 8);
                            const auto count = byte(report, 12);
                            check(count > 0 && count <= 48 && report.size() == 61 &&
                                  le32(report, 4) == board_.backgroundCrc, "Malformed background data");
                            const auto block = report.mid(13, count);
                            if (offset == board_.background.size())
                                board_.background += block;
                            else {
                                check(board_.background.mid(offset) == block, "Incorrect background retry");
                                board_.blockRetried = true;
                            }
                            if (board_.dropBlockAck) {
                                board_.dropBlockAck = false;
                                return;
                            }
                            append32(payload, board_.background.size());
                            append32(payload, board_.backgroundCrc);
                            break;
                        }
                        case 0x18:
                            check(crc(board_.background) == board_.backgroundCrc, "Incorrect background CRC");
                            if (board_.rejectBackground) payload[3] = 6;
                            append32(payload, board_.background.size());
                            append32(payload, board_.backgroundCrc);
                            break;
                        case 0x20:
                            payload = board_.capabilities();
                            break;
                        case 0x2d:
                            check(board_.advertisedStandby && report.size() == 59, "Unsigned or incomplete extended asset BEGIN");
                            board_.assetSequence = le16(report, 25);
                            board_.requestedAssetHash = report.mid(27, 32);
                            [[fallthrough]];
                        case 0x21:
                            check(command != 0x21 || !board_.advertisedStandby, "ALT1 full transfer used legacy BEGIN");
                            check(byte(report, 4) == board_.target.product, "Wrong asset product");
                            board_.layout = le32(report, 5);
                            board_.assetLength = le32(report, 9);
                            board_.assetCrc = le32(report, 13);
                            board_.pairedSize = le32(report, 17);
                            board_.pairedCrc = le32(report, 21);
                            append32(payload, 0);
                            break;
                        case 0x22:
                            check(le32(report, 4) == board_.assets.size(), "Wrong asset offset");
                            board_.assets.append(report.mid(9, byte(report, 8)));
                            append32(payload, board_.assets.size());
                            break;
                        case 0x23:
                            if (board_.slowArchiveFinish) {
                                check(!finishDelay_.isValid(), "Full commit retried while the board was still hashing");
                                finishDelay_.start();
                            }
                            check(board_.assetLength == board_.assets.size() && crc(board_.assets) == board_.assetCrc,
                                  "Asset length or CRC mismatch");
                            check(board_.requestedAssetHash.isEmpty() || board_.requestedAssetHash ==
                                  QCryptographicHash::hash(board_.assets, QCryptographicHash::Sha256), "Full asset SHA mismatch");
                            board_.assetsFinished = true;
                            append32(payload, board_.assets.size());
                            break;
                        case 0x27: payload += QByteArray("ASET\x01", 5); break;
                        case 0x28:
                            ++board_.bindingRequests;
                            if (board_.rejectAssetBinding || (le32(report,10) && le32(report,10) != board_.activeAssetSize) || le16(report, 4) != board_.bootTarget || le32(report, 6) != board_.layout ||
                                report.mid(22, 32) != board_.activeAssetHash) payload[3] = 1;
                            board_.pairedSize = le32(report, 14);
                            board_.pairedCrc = le32(report, 18);
                            payload.append(char(board_.activeSlot));
                            break;
                        case 0x2a:
                            if (board_.noLegacyAssetIdentity && !board_.installed) return;
                            if (board_.activeAssetHash.isEmpty()) payload[3] = 1;
                            payload += board_.wrongFinalIdentity && board_.installed ? QByteArray(32,7) :
                                board_.activeAssetHash.leftJustified(32,0);
                            append32(payload, board_.activeAssetSize);
                            break;
                        case 0x2c:
                            check(report.size() == 4, "Capability probe must not contain arguments");
                            if (!board_.supportsStandby) return;
                            board_.advertisedStandby = true;
                            payload += "ALT1";
                            break;
                        case 0x2b:
                            ++board_.standbyRequests;
                            check(board_.advertisedStandby && report.size() == 56, "Standby request before capability or wrong length");
                            if (board_.rejectStandby || le16(report, 4) != board_.bootTarget || le32(report, 6) != board_.layout ||
                                le32(report, 10) != board_.standbyAssetSize || report.mid(22, 32) != board_.standbyAssetHash) {
                                payload[3] = 1;
                            } else {
                                board_.standbyBound = true;
                                board_.pairedSize = le32(report, 14);
                                board_.pairedCrc = le32(report, 18);
                                board_.assetSequence = le16(report, 54);
                            }
                            payload.append(char(board_.activeSlot ^ !board_.wrongStandbyReply));
                            break;
                        case 0x29: payload += board_.expectedProof.isEmpty() ? "NONE" : "SIG1"; break;
                        case 0x26: payload += board_.descriptor(); break;
                        case 0x25: {
                            const auto digest = QCryptographicHash::hash(board_.firmware, QCryptographicHash::Sha256);
                            payload.append(digest);
                            append32(payload, crc(digest));
                            break;
                        }
                        default:
                            check(false, "Unexpected APP command");
                        }
                        response_ = QByteArray(1, char(payload.size())) + payload;
                    }
                    return;
                }
                const int command = byte(report, 0);
                response_ = QByteArray(1, char(command | 0x40)) + '\0';
                switch (command) {
                case 0x7f:
                    check(report == QByteArray(64, '\x7f'), "Bad handshake");
                    response_ = QByteArray(1, '\x79');
                    break;
                case 0xa0:
                    response_.append(QByteArray(32, '\0'));
                    append32(response_, 0x7e0000);
                    response_.resize(50, char(0));
                    response_ += board_.descriptor();
                    break;
                case 0xa8: response_ += "SIG1"; break;
                case 0xa9:
                    check(le16(report,1) == board_.receivedProof.size() &&
                          le16(report,3) == board_.expectedProof.size(), "Bad signature fragment");
                    board_.receivedProof += report.mid(6,byte(report,5));
                    append16(response_,board_.receivedProof.size());
                    break;
                case 0xaa:
                    check(board_.receivedProof == board_.expectedProof, "Wrong proof submitted to Boot");
                    board_.verifiedTicket = QCryptographicHash::hash(board_.receivedProof.left(124), QCryptographicHash::Sha256);
                    check(report.mid(1) == board_.verifiedTicket, "Wrong ticket digest");
                    response_ += board_.verifiedTicket;
                    break;
                case 0xad:
                    check(report.mid(1,8) == "OTAZIP02" && report.size() == 55, "Invalid archive BEGIN");
                    check(le16(report,9) == board_.bootTarget && le16(report,11) <= board_.bootVersion, "Archive Boot target mismatch");
                    board_.version = le16(report,13);
                    if (board_.standbyBound || !board_.requestedAssetHash.isEmpty())
                        check(board_.assetSequence == board_.version, "Asset sequence differs from archive BEGIN");
                    board_.expectedSize = le32(report,15);
                    board_.expectedCrc = le32(report,19);
                    board_.archiveHash = report.mid(23,32);
                    board_.firmware.clear();
                    check(board_.pairedSize == board_.expectedSize && board_.pairedCrc == board_.expectedCrc, "Missing asset pairing");
                    break;
                case 0xa1:
                    check(board_.expectedProof.isEmpty() || !board_.verifiedTicket.isEmpty(), "Write before signature verification");
                    board_.expectedSize = le32(report, 13);
                    board_.expectedCrc = le32(report, 5);
                    check(le32(report, 1) == board_.expectedSize + ImageHeader, "Bad BEGIN length");
                    check(le16(report, 9) == (board_.bootTarget ? board_.bootTarget : HardwareId), "Bad hardware ID");
                    if (board_.assetLength)
                        check(board_.assetsFinished && board_.pairedSize == board_.expectedSize &&
                              board_.pairedCrc == board_.expectedCrc, "Asset/APP binding or ordering mismatch");
                    board_.version = le16(report, 11);
                    break;
                case 0xa2: {
                    const auto sequence = le16(report, 1);
                    if (sequence == 1 && !board_.oldAckSent) {
                        board_.oldAckSent = true;
                        append16(response_, 0);
                        break;
                    }
                    check(sequence * 60 == board_.firmware.size(), "Wrong DATA offset");
                    board_.firmware.append(report.mid(4, byte(report, 3)));
                    append16(response_, sequence);
                    break;
                }
                case 0xab: {
                    const auto appHash = QCryptographicHash::hash(board_.firmware,QCryptographicHash::Sha256);
                    const auto assetHash = board_.assets.isEmpty() ? board_.activeAssetHash :
                        QCryptographicHash::hash(board_.assets,QCryptographicHash::Sha256);
                    check(report.mid(1) == board_.verifiedTicket && appHash == board_.receivedProof.mid(28,32) &&
                          (assetHash.isEmpty() || assetHash == board_.receivedProof.mid(60,32)), "Staged digest mismatch");
                    board_.secureEnd = true;
                    response_ += board_.verifiedTicket;
                    break;
                }
                case 0xa3:
                    check(board_.archiveHash.isEmpty() || board_.archiveHash == QCryptographicHash::hash(board_.firmware, QCryptographicHash::Sha256),
                          "Archive Boot SHA mismatch");
                    check(board_.expectedProof.isEmpty(), "Signed package used legacy END");
                    check(board_.firmware.size() == board_.expectedSize &&
                          crc(board_.firmware) == board_.expectedCrc, "END CRC mismatch");
                    append32(response_, crc(board_.firmware));
                    break;
                case 0xac:
                    check(board_.secureEnd && report.mid(1) == board_.verifiedTicket, "Unverified install");
                    [[fallthrough]];
                case 0xa4:
                    check(command == 0xac || board_.expectedProof.isEmpty(), "Signed package used legacy INSTALL");
                    if (board_.assetsFinished) {
                        board_.standbyAssetHash = QCryptographicHash::hash(board_.assets, QCryptographicHash::Sha256);
                        board_.standbyAssetSize = board_.assets.size();
                    }
                    if ((board_.assetsFinished || board_.standbyBound) && !board_.wrongFinalSlot) {
                        board_.activeSlot ^= 1;
                        board_.standbyAssetHash.swap(board_.activeAssetHash);
                        std::swap(board_.standbyAssetSize, board_.activeAssetSize);
                    }
                    board_.assetsFinished = board_.standbyBound = false;
                    board_.mode = Mode::App;
                    board_.installed = true;
                    break;
                default:
                    check(false, "Unexpected Boot command");
                }
            }

            QByteArray read(int timeout) override {
                if ((finishDelay_.isValid() && finishDelay_.elapsed() < 1800) ||
                    (statusDelay_.isValid() && statusDelay_.elapsed() < 1800)) {
                    QThread::msleep(timeout);
                    return {};
                }
                return std::exchange(response_, std::exchange(pendingReport_, {}));
            }

        private:
            Board &board_;
            QByteArray response_, pendingReport_;
            QElapsedTimer finishDelay_, statusDelay_;
        };
        return std::make_unique<Connection>(*this);
    }
};

// Hardware QA runs through the same signed package parser and installer as the desktop application.
class BenchUsb final : public ota::Transport {
public:
    BenchUsb(QString app, QString boot) : appId_(std::move(app)), bootId_(std::move(boot)) {}

    QList<ota::DeviceInfo> devices() override {
        auto list = usb_->devices();
        check(list.size() <= 1, "Multiple matching USB devices; bench install stopped");
        if (!list.isEmpty()) {
            const auto &device = list.first();
            const auto &expected = device.mode == ota::Mode::App ? appId_ : bootId_;
            if (!expected.isEmpty() && expected != QStringLiteral("path:") + QString::fromUtf8(device.path) &&
                (device.serial.isEmpty() || expected != QStringLiteral("serial:") + device.serial))
                ota::fail(QStringLiteral("USB identity changed during installation"));
            auto &seen = device.mode == ota::Mode::App ? appPath_ : bootPath_;
            if (!seen.isEmpty() && seen != device.path) ota::fail(QStringLiteral("USB path changed for the same mode"));
            seen = device.path;
        }
        return list;
    }

    std::unique_ptr<ota::Link> open(const ota::DeviceInfo &device) override {
        const auto current = devices();
        check(current.size() == 1 && current.first().path == device.path && current.first().mode == device.mode,
              "Selected USB device disappeared");
        return usb_->open(device);
    }
private:
    std::unique_ptr<ota::Transport> usb_ = ota::usbTransport();
    QString appId_, bootId_;
    QByteArray appPath_, bootPath_;
};

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    try {
        if (args.size() == 3 && args[1] == QStringLiteral("verify-archive-entry")) {
            const auto data = ota::readLimited(args[2], release::PackageLimit);
            const auto image = ota::readSignedBundle(data);
            check(image.archiveBound(), "Expected archive-bound firmware");
            release::Entry entry;
            entry.target = image.target;
            entry.bootTarget = ota::le16(image.signedTicket, 8);
            entry.minimumBoot = ota::le16(image.signedTicket, 10);
            entry.version = image.version;
            entry.releaseVersion = image.releaseVersion;
            entry.releaseTag = image.releaseTag;
            entry.requiresDeviceSignature = false;
            entry.components = {QStringLiteral("mcu_app")};
            if (!image.assets.isEmpty()) entry.components.append(QStringLiteral("spi_assets"));
            entry.appDigest = image.signedTicket.mid(28,32);
            entry.assetDigest = image.signedTicket.mid(60,32);
            entry.assetSize = ota::le32(image.signedTicket,24);
            entry.digest = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
            entry.size = data.size();
            entry.name = QStringLiteral("test.otazip");
            release::verifyPackage(entry, data);
            ota::ProductInfo board{entry.appDigest, 0, entry.target.product, entry.target.ports,
                QSize(entry.target.width, entry.target.height), entry.bootTarget, entry.minimumBoot, entry.assetDigest, entry.assetSize};
            check(release::identifyRelease({entry,entry}, board) == entry.releaseVersion, "Same archive with two modes is ambiguous");
            auto other = entry;
            other.releaseTag += "-other";
            check(release::identifyRelease({entry,other}, board).isEmpty(), "Duplicate bytes across tags resolved as a release");
            // Raw counters can move in either direction independently of the archive's SemVer.
            entry.releaseVersion = "1.2.3-rc.9+first";
            QList<release::Entry> releases{entry};
            for (const auto &version : {"1.2.3-rc.10", "1.2.3", "1.2.3-rc.9+other", "1.2.3-rc.2", "0.9.0"}) {
                auto candidate = entry;
                candidate.assetDigest = QByteArray(32, 1);
                candidate.releaseVersion = version;
                releases.append(candidate);
            }
            const auto updates = release::availableFor(releases, board);
            check(updates.size() == 2 && updates[0].releaseVersion == "1.2.3" && updates[1].releaseVersion == "1.2.3-rc.10",
                  "SemVer filtering must ignore build metadata, compare numeric prerelease identifiers and suppress downgrades");
            check(release::availableFor(releases, board, true).size() == releases.size(), "Acceptance catalog lost compatible archives");
            board.assetDigest = QByteArray(32,1);
            check(release::identifyRelease({entry}, board).isEmpty() && !release::availableFor({entry}, board).isEmpty(),
                  "Unknown combination or zero legacy version blocked a new release");
            bool rejected = false;
            try { release::verifyPackage(other, data); } catch (const std::exception &) { rejected = true; }
            check(rejected, "Mismatched catalog/archive tag accepted");
            return 0;
        }
        if (args.size() == 3 && args[1] == QStringLiteral("signed-package")) {
            const auto result = ota::readUpgrade(args[2]);
            check(result.signedTicket.size() == 124 && !result.signature.isEmpty(), "Expected signed OTAZIP");
            std::cout << result.keilTarget.toStdString() << " app=" << result.app.size() << " assets=" << result.assets.size() << "\n";
            return 0;
        }
        if (args.size() == 2 && args[1] == QStringLiteral("local-catalog")) {
            QNetworkAccessManager network;
            const QUrl url(release::defaultCatalogUrl());
            const auto [body, error] = fetch(network, url, release::CatalogLimit);
            if (!error.isEmpty()) ota::fail(error);
            const auto entries = release::parseCatalog(body, url);
            for (const auto &entry : entries) {
                const auto [data, failure] = fetch(network, entry.url, entry.size);
                if (!failure.isEmpty()) ota::fail(failure);
                release::verifyPackage(entry, data);
                std::cout << entry.name.toStdString() << " " << entry.digest.toHex().constData() << "\n";
            }
            std::cout << "EJC HTTPS releases=" << entries.size() << "\n";
            return 0;
        }
        if (args.size() == 4 && args[1] == QStringLiteral("online")) {
            checkOnline(QUrl(args[2]), args[3]);
            return 0;
        }
        if (args.size() == 7 && args[1] == "verify-usb" && args[3] == "--single-device" &&
            !args[4].isEmpty() && args[5] == "--slot" && (args[6] == "0" || args[6] == "1")) {
            const auto upgrade = ota::readUpgrade(args[2]);
            check(upgrade.archiveBound(), "Read-only verification expects a signed archive bundle");
            BenchUsb usb(args[4], {});
            const auto devices = usb.devices();
            check(devices.size() == 1 && devices.first().mode == ota::Mode::App, "Expected one selected APP-mode device");
            ota::verifyInstalled(usb, upgrade, args[6].toInt(), [](int percent, const QString &message) {
                std::cout << percent << "% " << message.toStdString() << std::endl;
            });
            std::cout << "Read-only verification passed: IDLE, tries=0, sequence=" << upgrade.version
                      << ", slot=" << args[6].toStdString() << ", APP SHA256=" << upgrade.signedTicket.mid(28, 32).toHex().constData()
                      << ", assets SHA256=" << upgrade.signedTicket.mid(60, 32).toHex().constData()
                      << ", size=" << ota::le32(upgrade.signedTicket, 24) << std::endl;
            return 0;
        }
        if (args.size() == 4 && args[1] == QStringLiteral("inspect-usb-assets")
                && args[2] == QStringLiteral("--single-device") && !args[3].isEmpty()) {
            BenchUsb usb(args[3], {});
            const auto devices = usb.devices();
            check(devices.size() == 1 && devices.first().mode == ota::Mode::App, "Expected one selected APP-mode device");
            auto link = usb.open(devices.first());
            check(bool(link), "Unable to open selected USB device");
            auto device = ota::inspectProduct(*link);
            QElapsedTimer elapsed;
            elapsed.start();
            ota::inspectActiveAssets(*link, device);
            std::cout << "APP SHA256=" << device.digest.toHex().constData() << " assets SHA256="
                      << device.assetDigest.toHex().constData() << " size=" << device.assetSize
                      << " read_ms=" << elapsed.elapsed() << std::endl;
            return 0;
        }
        if ((args.size() == 4 || args.size() == 6) && args[1] == QStringLiteral("install-usb")
                && args[3] == QStringLiteral("--single-device")) {
            const auto upgrade = ota::readUpgrade(args[2]);
            BenchUsb usb(args.value(4), args.value(5));
            const auto devices = usb.devices();
            check(devices.size() == 1 && devices.first().mode == ota::Mode::App,
                  "Connect exactly one intended APP-mode board to start the signed bench installation");
            std::cout << "Installing " << upgrade.displayVersion().toStdString() << " for " << upgrade.keilTarget.toStdString()
                      << " on APP path " << devices.first().path.constData() << std::endl;
            ota::install(usb, upgrade, [](int percent, const QString &message) {
                std::cout << percent << "% " << message.toStdString() << std::endl;
            });
            return 0;
        }
        if (args.size() == 2 && args[1] == QStringLiteral("probe")) {
            const auto usb = ota::usbTransport();
            const auto devices = usb->devices();
            check(devices.size() == 1, "Expected one TD009 device for read-only probe");
            const auto link = usb->open(devices.first());
            check(bool(link), "Unable to open TD009 HID");
            std::cout << (devices.first().mode == ota::Mode::App ? "APP" : "Boot")
                      << " path:" << devices.first().path.constData() << " serial:" << devices.first().serial.toStdString()
                      << " (opened without writing reports)\n";
            return 0;
        }
        if (args.size() == 4 && args[1] == QStringLiteral("wpg")) {
            const QImage image(args[2]);
            save(args[3], makeWpg(image, image.size(), true, 100).data);
            return 0;
        }
        if (args.size() == 4 && args[1] == QStringLiteral("unpack")) {
            const auto image = ota::readUpgrade(args[2]);
            check(image.version == 6, "Unexpected version");
            save(args[3], image.app);
            return 0;
        }
        if (args.size() == 3 && (args[1] == QStringLiteral("simulate-bundle") ||
                                args[1] == QStringLiteral("simulate-internal"))) {
            const bool internal = args[1] == QStringLiteral("simulate-internal");
            const auto bundle = ota::readUpgrade(args[2]);
            check(internal ? !bundle.keilTarget.isEmpty() : bundle.target.product == 1 && !bundle.assets.isEmpty(),
                  "Expected an EJC package or a 3C1A manifest bundle");
            Board other;
            other.target = bundle.target.product == 3 ? ota::BundleTarget{1, 4, 172, 320}
                                                     : ota::BundleTarget{3, 2, 160, 80};
            bool rejected = false;
            try {
                ota::install(other, bundle, [](int, const QString &) {});
            } catch (const std::exception &) { rejected = true; }
            check(rejected && other.mode == ota::Mode::App && other.assetLength == 0 && !other.installed,
                  "Wrong model was not rejected before writes");
            Board board;
            const auto offset = ota::productTargetOffset(bundle.app);
            if (offset >= 0) {
                Board wrongChip;
                wrongChip.target = bundle.target;
                wrongChip.bootTarget = ota::le16(bundle.app, offset + 4) ^ 3;
                rejected = false;
                try { ota::install(wrongChip, bundle, [](int, const QString &) {}); }
                catch (const std::exception &) { rejected = true; }
                check(rejected && wrongChip.expectedSize == 0 && wrongChip.assetLength == 0,
                      "Wrong MCU accepted a write");
                board.bootTarget = ota::le16(bundle.app, offset + 4);
            }
            if (bundle.archiveBound()) board.bootTarget = ota::le16(bundle.signedTicket, 8);
            board.target = bundle.target;
            board.layout = bundle.layout;
            if (!bundle.signedTicket.isEmpty()) {
                board.bootVersion = ota::le16(bundle.signedTicket, 10) - 1;
                rejected = false;
                try { ota::install(board, bundle, [](int, const QString &) {}); }
                catch (const std::exception &e) {
                    const auto reason = QString::fromUtf8(e.what());
                    rejected = reason.contains(ota::versionText(board.bootVersion)) && reason.contains(ota::versionText(ota::le16(bundle.signedTicket, 10)));
                }
                check(rejected && !board.assetLength && !board.expectedSize && board.mode == ota::Mode::App,
                      "Legacy Boot accepted signed package before device verification");
                board.bootVersion = ota::le16(bundle.signedTicket, 10);
                if (bundle.requiresDeviceSignature) board.expectedProof = bundle.signedTicket + bundle.signature;
            }
            if (!bundle.requiredAssetSha256.isEmpty()) {
                board.activeSlot = 1;
                board.supportsStandby = true;
                board.standbyAssetHash = bundle.requiredAssetSha256;
                board.standbyAssetSize = bundle.requiredAssetSize;
                rejected = false;
                try { ota::install(board, bundle, [](int, const QString &) {}); }
                catch (const std::exception &) { rejected = true; }
                check(rejected && board.mode == ota::Mode::App && !board.expectedSize && !board.advertisedStandby,
                      "Incompatible assets must block MCU-only before entering Boot");
                board.activeAssetHash = bundle.requiredAssetSha256;
                board.activeAssetSize = bundle.requiredAssetSize;
            }
            if (bundle.archiveBound() && !bundle.assets.isEmpty()) {
                enum Scenario { BothMatch, FactoryActive, ActiveBindRefused, ActiveSizeMismatch, StandbyMatch,
                                BothMiss, StandbyBindRefused, BadStandbyReceipt, WrongFinalSlot, WrongFinalDigest };
                for (const auto scenario : {BothMatch, FactoryActive, ActiveBindRefused, ActiveSizeMismatch, StandbyMatch,
                                            BothMiss, StandbyBindRefused, BadStandbyReceipt, WrongFinalSlot, WrongFinalDigest}) {
                    Board active;
                    active.target = board.target; active.bootTarget = board.bootTarget;
                    active.bootVersion = board.bootVersion; active.layout = board.layout;
                    active.activeSlot = 1;
                    active.activeAssetHash = bundle.signedTicket.mid(60, 32);
                    active.activeAssetSize = bundle.assets.size();
                    active.noLegacyAssetIdentity = scenario == FactoryActive;
                    active.rejectAssetBinding = scenario == ActiveBindRefused;
                    if (scenario == ActiveSizeMismatch) --active.activeAssetSize;
                    active.supportsStandby = scenario == BothMatch || scenario >= StandbyMatch;
                    active.standbyAssetHash = scenario == BothMiss ? QByteArray(32, 1) : active.activeAssetHash;
                    active.standbyAssetSize = active.activeAssetSize;
                    if (scenario >= StandbyMatch) active.activeAssetHash = QByteArray(32, 2);
                    active.rejectStandby = scenario == StandbyBindRefused;
                    active.slowArchiveFinish = scenario == BothMiss;
                    active.pendingFirstStatus = scenario == BothMiss;
                    active.wrongStandbyReply = scenario == BadStandbyReceipt;
                    active.wrongFinalSlot = scenario == WrongFinalSlot;
                    active.wrongFinalIdentity = scenario == WrongFinalDigest;
                    bool failed = false;
                    QString final;
                    try { ota::install(active, bundle, [&](int percent, const QString &phase) { if (percent == 100) final = phase; }); }
                    catch (const std::exception &) { failed = true; }
                    check(failed == (scenario >= BadStandbyReceipt), "Incorrect standby receipt or post-install identity result");
                    check(active.bindingRequests == (scenario <= ActiveBindRefused ? 1 : 0), "Missing or unexpected active-slot measurement");
                    check(active.standbyRequests == (scenario >= StandbyMatch ? 1 : 0), "Missing or unexpected standby binding request");
                    if (scenario == BadStandbyReceipt) {
                        check(!active.installed && !active.assetLength && active.firmware.isEmpty(), "Bad standby receipt accepted before Boot");
                        continue;
                    }
                    const bool fullTransfer = scenario == ActiveBindRefused || scenario == ActiveSizeMismatch ||
                                              scenario == BothMiss || scenario == StandbyBindRefused;
                    const auto expectedSent = fullTransfer ? bundle.assets.size() : 0;
                    check(active.installed && active.assets.size() == expectedSent && active.firmware == bundle.app,
                          "Combined archive sent an incorrect number of asset bytes");
                    if (!failed) check(final.contains(QStringLiteral("素材发送 %1 字节").arg(expectedSent)), "Incorrect transfer summary");
                    if (scenario == BothMiss) check(active.pairedStatusQueries == 2, "Telemetry impersonated a confirmed install");
                    if (scenario == StandbyMatch) {
                        check(final.contains(QStringLiteral("复用备用槽 0")), "Missing physical standby slot");
                        ota::install(active, bundle, [&](int percent, const QString &phase) { if (percent == 100) final = phase; });
                        check(final.contains(QStringLiteral("复用当前槽 0")) && active.standbyRequests == 1 &&
                              active.bindingRequests == 1 && active.assets.isEmpty(), "Reinstall did not reuse the newly active slot");
                    }
                    if (scenario == BothMatch) check(final.contains(QStringLiteral("复用当前槽 1")), "Missing physical active slot");
                }
                std::cout << "Simulated combined transfer: active hit 0 asset bytes; standby hit 0 asset bytes; "
                          << "both miss or standby refused " << bundle.assets.size()
                          << " asset bytes; bad receipt, post-boot slot or SHA rejected; reinstall used the new active slot\n";
            }
            int progress = 0;
            ota::install(board, bundle, [&](int percent, const QString &) {
                check(percent >= progress, "Bundle progress regressed");
                progress = percent;
            });
            check(board.installed && board.firmware == bundle.app && board.assets == bundle.assets && progress == 100,
                  "Simulated bundle did not finish");
            std::cout << (internal ? "EJC package passed: " : "3C1A bundle passed: ") << board.firmware.size() << " MCU bytes, "
                      << board.assets.size() << " asset bytes; wrong model rejected before writes\n";
            return 0;
        }
        {
            Board background;
            ota::eraseBackground(background, {172, 320});
            background.stillActiveAfterErase = true;
            bool rejected = false;
            try { ota::eraseBackground(background, {172, 320}); } catch (const std::exception &) { rejected = true; }
            check(rejected, "Erasure accepted without read-back confirmation");
            background.stillActiveAfterErase = false;
            background.rejectErase = true;
            rejected = false;
            try { ota::eraseBackground(background, {172, 320}); } catch (const std::exception &) { rejected = true; }
            check(rejected, "Telemetry bytes acknowledged a refused erase");
            checkFragmentedAssetIdentity();
            Board oldApp;
            oldApp.noLegacyAssetIdentity = true;
            auto link = oldApp.open(oldApp.devices().first());
            ota::ProductInfo observed;
            QElapsedTimer elapsed;
            elapsed.start();
            bool missing = false;
            try { ota::inspectActiveAssets(*link, observed); }
            catch (const std::exception &) { missing = true; }
            check(missing && elapsed.elapsed() < 4000 && observed.assetDigest.isEmpty() &&
                  oldApp.bindingRequests == 0 && !oldApp.assetLength, "Legacy device identity probe stalled or wrote to the board");
        }
        {
            check(ota::signedBootIssue(0x171, 5, 0x171, 5).isEmpty(), "Matching Boot descriptor rejected");
            const auto wrongMcu = ota::signedBootIssue(0x172, 5, 0x171, 5);
            check(wrongMcu.contains("F072") && wrongMcu.contains("F071"), "Missing Boot model mismatch details");
            const auto unknown = ota::signedBootIssue(0, 0, 0x171, 5);
            check(unknown.contains("F071") && unknown.contains("v0.05") && !unknown.contains("v0.00"),
                  "Unknown Boot reported as a measured version");
        }
        {
            Board device;
            const auto image = QByteArray::fromHex("57595047ac0040011004") + QByteArray(170, char(0xa9));
            device.background = image.left(48); // Simulate reopening an interrupted transfer.
            device.dropBlockAck = true;
            int last = -1;
            bool waitForLegacy = true;
            const auto progress = [&](int n, const QString &) {
                check(n >= last, "Background progress regressed");
                last = n;
            };
            ota::writeBackground(device, image, {172,320}, progress, &waitForLegacy);
            check(last == 100 && !waitForLegacy && device.background == image && device.blockRetried,
                  "Resumed background or retried block differs from the original");
            device.rejectBackground = true;
            last = -1;
            bool rejected = false;
            try { ota::writeBackground(device, image, {172,320}, progress, &waitForLegacy); }
            catch (const std::exception &e) { rejected = QString::fromUtf8(e.what()).contains("Flash"); }
            check(rejected && last < 100 && !waitForLegacy, "Flash failure reported as success");
        }
        checkOfflineCatalog();
        QByteArray firmware;
        ota::append32(firmware, 0x20002000);
        ota::append32(firmware, 0x08004009);
        firmware += QByteArray(160, '\x89');
        const ota::Upgrade image{firmware, 6, {}, 0};
        Board board;
        bool unsignedRejected = false;
        try { ota::install(board, image, [](int, const QString &) {}); }
        catch (const std::exception &) { unsignedRejected = true; }
        check(unsignedRejected && !board.installed && !board.expectedSize, "Unsigned upgrade accepted");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
