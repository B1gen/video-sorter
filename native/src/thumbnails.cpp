#include "thumbnails.hpp"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>

namespace {
constexpr int jpegQuality = 70;
constexpr int webpQuality = 75;
const QString encodingKey = QStringLiteral("VideoSorterThumbnail");
const QString encodingVersion = QStringLiteral("webp-or-jpeg-v1");

bool webpAvailable() {
    static const bool available = QImageWriter::supportedImageFormats().contains("webp") &&
        QImageReader::supportedImageFormats().contains("webp");
    return available;
}

QByteArray encode(const QImage &image, const QByteArray &format) {
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    QImageWriter writer(&buffer, format);
    if (format == "jpeg") {
        writer.setQuality(jpegQuality);
        writer.setOptimizedWrite(true);
        if (webpAvailable())
            writer.setText(encodingKey, encodingVersion);
    } else {
        writer.setQuality(webpQuality);
    }
    return writer.write(image) ? data : QByteArray{};
}

bool writeAtomically(const QString &path, const QByteArray &data) {
    QSaveFile output(path);
    return !data.isEmpty() && output.open(QIODevice::WriteOnly) &&
        output.write(data) == data.size() && output.commit();
}

QString thumbnailDirectory(const QString &cacheDir) {
    return QDir(cacheDir).filePath("thumbs");
}

QString migrationMarker(const QString &directory) {
    return QDir(directory).filePath(".webp-migration-v1");
}

QImage readLegacyThumbnail(const QString &path) {
    QImageReader reader(path, "jpeg");
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > 352 || size.height() > 352 ||
        reader.text(encodingKey) == encodingVersion)
        return {};
    return reader.read();
}
}

QString saveThumbnail(const QString &stem, const QImage &image) {
    const QByteArray jpeg = encode(image, "jpeg");
    const QByteArray webp = webpAvailable() ? encode(image, "webp") : QByteArray{};
    if (!webp.isEmpty() && (jpeg.isEmpty() || webp.size() < jpeg.size())) {
        const QString path = stem + ".webp";
        if (writeAtomically(path, webp))
            return path;
    }
    const QString path = stem + ".jpg";
    return writeAtomically(path, jpeg) ? path : QString{};
}

QString alternateThumbnailPath(const QString &path) {
    return path.endsWith(".jpg") ? path.chopped(4) + ".webp" : QString{};
}

QString thumbnailMaintenanceLock(const QString &cacheDir) {
    return QDir(thumbnailDirectory(cacheDir)).filePath(".webp-migration.lock");
}

bool removeCachedThumbnail(const QString &cacheDir, const QString &indexedPath) {
    const QFileInfo directory(thumbnailDirectory(cacheDir));
    const QFileInfo indexed(indexedPath);
    static const QRegularExpression cacheFilename(QStringLiteral("^[a-f0-9]{64}\\.(jpg|webp)$"));
    if (directory.isSymLink() || pathKey(indexed.absolutePath()) != pathKey(directory.absoluteFilePath()) ||
        !cacheFilename.match(indexed.fileName()).hasMatch())
        return true;

    bool removed = true;
    for (const QString &extension : {QStringLiteral(".jpg"), QStringLiteral(".webp")}) {
        QFile file(QDir(directory.absoluteFilePath()).filePath(indexed.completeBaseName() + extension));
        const QFileInfo info(file);
        if (info.isFile() || info.isSymLink())
            removed = (file.remove() || !QFileInfo::exists(file.fileName())) && removed;
    }
    return removed;
}

bool thumbnailMigrationNeeded(const QString &cacheDir) {
    const QString directory = thumbnailDirectory(cacheDir);
    const QFileInfo info(directory);
    return webpAvailable() && info.isDir() && !info.isSymLink() &&
        !QFileInfo::exists(migrationMarker(directory));
}

ThumbnailMigration migrateThumbnails(const QString &cacheDir, const Cancellation &cancel) {
    ThumbnailMigration result;
    if (cancel || !thumbnailMigrationNeeded(cacheDir))
        return result;
    const QString directory = thumbnailDirectory(cacheDir);
    QLockFile lock(thumbnailMaintenanceLock(cacheDir));
    if (!lock.tryLock(0) || QFileInfo::exists(migrationMarker(directory)))
        return result;

    bool finished = true;
    const QRegularExpression cacheFilename(QStringLiteral("^[a-f0-9]{64}\\.jpg$"));
    QDirIterator files(directory, {"*.jpg"}, QDir::Files | QDir::NoSymLinks);
    while (!cancel && files.hasNext()) {
        const QFileInfo file = files.nextFileInfo();
        if (!cacheFilename.match(file.fileName()).hasMatch())
            continue;
        const QString original = file.absoluteFilePath();
        const qint64 originalSize = file.size();
        const QDateTime modified = file.lastModified();
        const QImage image = readLegacyThumbnail(original);
        if (image.isNull())
            continue;
        const QString target = alternateThumbnailPath(original);
        const QByteArray encoded = encode(image, "webp");
        if (encoded.isEmpty()) {
            finished = false;
            continue;
        }
        if (encoded.size() >= originalSize || cancel)
            continue;
        const QFileInfo current(original);
        if (current.isSymLink() || current.size() != originalSize || current.lastModified() != modified) {
            finished = false;
            continue;
        }
        // Existing index entries still point at the old extension. Save the
        // alternate first, so viewers can find it before removing the JPEG.
        if (!writeAtomically(target, encoded) || !QFile::remove(original)) {
            finished = false;
            continue;
        }
        ++result.changed;
        result.savedBytes += originalSize - encoded.size();
    }
    if (finished && !cancel)
        writeAtomically(migrationMarker(directory), "done\n");
    return result;
}
