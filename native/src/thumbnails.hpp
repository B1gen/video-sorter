#pragma once

#include "library.hpp"

struct ThumbnailCompression {
    qsizetype changed = 0;
    qsizetype failed = 0;
    qint64 savedBytes = 0;
};

bool saveThumbnail(const QString &path, const QImage &image);
ThumbnailCompression compactThumbnails(const QString &cacheDir, const Cancellation &cancel);
