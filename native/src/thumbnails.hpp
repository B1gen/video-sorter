#pragma once

#include "library.hpp"

struct ThumbnailMigration {
    qsizetype changed = 0;
    qint64 savedBytes = 0;
};

QString saveThumbnail(const QString &stem, const QImage &image);
QString alternateThumbnailPath(const QString &path);
bool thumbnailMigrationNeeded(const QString &cacheDir);
ThumbnailMigration migrateThumbnails(const QString &cacheDir, const Cancellation &cancel);
