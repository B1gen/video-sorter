#include "thumbnails.hpp"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QRegularExpression>
#include <QSaveFile>

namespace {
constexpr int jpegQuality = 70;
const QString encodingKey = QStringLiteral("VideoSorterThumbnail");
const QString encodingVersion = QStringLiteral("jpeg-70-v1");

bool writeJpeg(QIODevice &destination, const QImage &image) {
    QImageWriter writer(&destination, "jpeg");
    writer.setQuality(jpegQuality);
    writer.setOptimizedWrite(true);
    writer.setText(encodingKey, encodingVersion);
    return writer.write(image);
}
}

bool saveThumbnail(const QString &path, const QImage &image) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && writeJpeg(file, image) && file.commit();
}

ThumbnailCompression compactThumbnails(const QString &cacheDir, const Cancellation &cancel) {
    const QString directory = QDir(cacheDir).filePath("thumbs");
    if (QFileInfo(directory).isSymLink())
        return {};
    const QRegularExpression cacheFilename(QStringLiteral("^[a-f0-9]{64}\\.jpg$"));
    QDirIterator files(directory, {"*.jpg"}, QDir::Files | QDir::NoSymLinks);
    ThumbnailCompression result;
    while (!cancel && files.hasNext()) {
        const QFileInfo file = files.nextFileInfo();
        if (!cacheFilename.match(file.fileName()).hasMatch())
            continue;
        QImage image;
        {
            QImageReader reader(file.absoluteFilePath(), "jpeg");
            if (reader.text(encodingKey) == encodingVersion)
                continue;
            const QSize size = reader.size();
            if (!size.isValid() || size.width() > 352 || size.height() > 352) {
                ++result.failed;
                continue;
            }
            image = reader.read();
        }

        QByteArray encoded;
        QBuffer buffer(&encoded);
        if (image.isNull() || !buffer.open(QIODevice::WriteOnly) || !writeJpeg(buffer, image)) {
            ++result.failed;
            continue;
        }
        const qint64 originalSize = file.size();
        if (encoded.size() >= originalSize || cancel)
            continue;
        const QFileInfo current(file.absoluteFilePath());
        if (current.isSymLink() || current.size() != originalSize ||
            current.lastModified() != file.lastModified())
            continue;
        QSaveFile output(file.absoluteFilePath());
        if (!output.open(QIODevice::WriteOnly) || output.write(encoded) != encoded.size() || !output.commit()) {
            ++result.failed;
            continue;
        }
        ++result.changed;
        result.savedBytes += originalSize - encoded.size();
    }
    return result;
}
