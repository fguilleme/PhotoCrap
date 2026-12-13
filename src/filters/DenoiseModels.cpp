#include "DenoiseModels.h"
#ifdef PHOTOCRAP_LOCAL_SURFACE
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <span>
#include <stdexcept>
#include <unzip.h>
#ifdef Q_OS_WIN
#include <iowin32.h>
#endif

namespace PhotoCrap::Denoise
{
namespace
{
struct Graph {
    const char *name, *sha256;
    qint64      size;
};
constexpr Graph raw[] = {
    {"model_bayer.onnx", "da27509dab6a2915da67e988acd86cf71f9d5bbc8d1aa0ed32933578a887b901",
     31056425},
    {"model_linear.onnx", "df957efadcc152c007d5d3b0917bdff9e41c0d4a0efe56584ef30b36393cd181",
     31053823}};
constexpr Graph rgb[] = {
    {"model.onnx", "8b437280db2f9f0ef5c733fa0fec70fc10012a62d19dac24a25b80ec8c529230", 117341957}};
struct Package {
    const char            *name, *sha256;
    qint64                 bytes;
    std::span<const Graph> graphs;
};
const Package rawPackage{"rawdenoise-nind",
                         "d71b5f1e727c85a359e6f74dca9e2016c9d8fc3e2f7ac3e9b347d80ceca969af",
                         57700134, raw};
const Package rgbPackage{"denoise-nafnet",
                         "4b5c0b9c2650956eaab9a3fc6ffe3e11d4dc4f55b246b7f3a0d2d72161b6980c",
                         108413592, rgb};

void checkCancelled(const Cancel &cancel)
{
    if (cancel && cancel->load())
        throw std::runtime_error("Cancelled");
}

void fail(const QString &reason)
{
    throw std::runtime_error(
        QCoreApplication::translate("DenoiseModels",
                                    "Impossible de préparer le modèle de débruitage. %1")
            .arg(reason)
            .toStdString());
}

bool validGraph(const QString &path, const Graph &graph)
{
    QFile              file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && file.size() == graph.size && hash.addData(&file) &&
           hash.result().toHex() == graph.sha256;
}

void download(QFile &file, const QUrl &url, const Package &pkg, const Cancel &cancel)
{
    QNetworkAccessManager manager;
    QNetworkRequest       request(url);
    request.setTransferTimeout(60000);
    auto *reply = manager.get(request);
    reply->setReadBufferSize(1024 * 1024);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QString            error;
    auto               read = [&] {
        const auto chunk = reply->readAll();
        if (file.pos() + chunk.size() > pkg.bytes || file.write(chunk) != chunk.size()) {
            error = file.error() == QFileDevice::NoError ? QStringLiteral("Invalid package size")
                                                                       : file.errorString();
            reply->abort();
        } else {
            hash.addData(chunk);
        }
    };
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, read);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer poll;
    if (cancel) {
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (cancel->load())
                reply->abort();
        });
        poll.start(100);
    }
    if (!reply->isFinished())
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    checkCancelled(cancel);
    if (!error.isEmpty())
        fail(error);
    if (reply->error() != QNetworkReply::NoError)
        fail(reply->errorString());
    read();
    if (!error.isEmpty() || file.pos() != pkg.bytes || hash.result().toHex() != pkg.sha256)
        fail(QStringLiteral("SHA-256: %1").arg(pkg.name));
    if (!file.flush())
        fail(file.errorString());
    file.close();
}

void extract(const QString &path, const QDir &dir, const Package &pkg, const Cancel &cancel)
{
#ifdef Q_OS_WIN
    zlib_filefunc64_def io{};
    fill_win32_filefunc64W(&io);
    const auto zip = unzOpen2_64(QDir::toNativeSeparators(path).toStdWString().c_str(), &io);
#else
    const auto zip = unzOpen64(QFile::encodeName(path).constData());
#endif
    if (!zip)
        fail(QStringLiteral("Invalid .dtmodel archive"));
    const auto close = qScopeGuard([&] { unzClose(zip); });
    for (const Graph &graph : pkg.graphs) {
        const auto entry = QByteArray(pkg.name) + '/' + graph.name;
        if (unzLocateFile(zip, entry.constData(), 1) != UNZ_OK || unzOpenCurrentFile(zip) != UNZ_OK)
            fail(QString::fromLatin1(entry));
        QSaveFile output(dir.filePath(QString::fromLatin1(graph.name)));
        if (!output.open(QIODevice::WriteOnly))
            fail(output.errorString());
        char chunk[65536];
        int  n;
        while ((n = unzReadCurrentFile(zip, chunk, sizeof(chunk))) > 0) {
            checkCancelled(cancel);
            if (output.write(chunk, n) != n)
                fail(output.errorString());
        }
        if (unzCloseCurrentFile(zip) != UNZ_OK || n < 0 || output.pos() != graph.size)
            fail(QString::fromLatin1(entry));
        if (!output.commit())
            fail(output.errorString());
    }
}
} // namespace

QString modelPath(Domain domain, const Cancel &cancel)
{
    checkCancelled(cancel);
    const Package &pkg   = domain == Domain::DisplayRgb ? rgbPackage : rawPackage;
    const Graph   &graph = pkg.graphs[domain == Domain::Linear ? 1 : 0];
    QString        root  = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const QString  name  = QString::fromLatin1(pkg.name);
    QUrl url(QStringLiteral("https://github.com/darktable-org/darktable-ai/releases/download/"
                            "release-5.6.0/%1.dtmodel")
                 .arg(name));
#ifdef PHOTOCRAP_DENOISE_TEST_FIXTURES
    const QString fixtures = qEnvironmentVariable("PHOTOCRAP_TEST_DENOISE_DIR");
    if (!fixtures.isEmpty()) {
        root = QDir(fixtures).filePath("cache");
        url  = QUrl::fromLocalFile(QDir(fixtures).filePath(name + ".dtmodel"));
    }
#endif
    if (root.isEmpty())
        fail(QStringLiteral("Missing application data directory"));
    const QDir    dir(QDir(root).filePath("models/denoise/5.6.0/" + name));
    const QString path = dir.filePath(QString::fromLatin1(graph.name));
    if (validGraph(path, graph))
        return path;
    if (!dir.mkpath("."))
        fail(dir.absolutePath());
    QLockFile lock(dir.filePath("install.lock"));
    lock.setStaleLockTime(0);
    while (!lock.tryLock(150)) {
        checkCancelled(cancel);
        if (lock.error() != QLockFile::LockFailedError)
            fail(dir.absolutePath());
    }
    if (!validGraph(path, graph)) {
        // QTemporaryFile can retain its native handle after close(), preventing
        // the ZIP reader from reopening it on Windows. A plain QFile really
        // closes before extraction, while the temporary directory owns cleanup.
        QTemporaryDir downloadDir(dir.filePath("download-XXXXXX"));
        if (!downloadDir.isValid())
            fail(downloadDir.errorString());
        QFile archive(downloadDir.filePath("package.dtmodel"));
        if (!archive.open(QIODevice::WriteOnly))
            fail(archive.errorString());
        download(archive, url, pkg, cancel);
        extract(archive.fileName(), dir, pkg, cancel);
    }
    return path;
}
} // namespace PhotoCrap::Denoise
#endif
