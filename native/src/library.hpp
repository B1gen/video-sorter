#pragma once

#include <QDateTime>
#include <QImage>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>

struct Video {
    QString path;
    QString name;
    QString codec;
    QString error;
    QString thumbnail;
    qint64 bytes = 0;
    qint64 stamp = 0;
    QDateTime modified;
    double duration = 0;
    double fps = 0;
    int width = 0;
    int height = 0;
    enum Audio { Unknown, None, Untested, Silent, Audible } audio = Unknown;

    bool operator==(const Video &) const = default;
};

using Videos = QVector<Video>;
using Cancellation = std::atomic_bool;
struct ScanResult {
    Videos videos;
    qsizetype decoded = 0;
    bool cancelled = false;
    QStringList warnings;
};
using SnapshotCallback = std::function<void(Videos)>;
using ProgressCallback = std::function<void(qsizetype, qsizetype)>;

QString pathKey(const QString &path);
bool isVideo(const QString &path);
QString formatTime(double seconds);
QString formatBytes(qint64 bytes);
QStringList groupModes();
QStringList groupFor(const Video &video, int mode);
Video probeVideo(Video video, const QString &cacheDir, const Cancellation &cancel);
ScanResult scanLibrary(const QStringList &roots, bool recursive, const QString &cacheDir,
                       const Cancellation &cancel, SnapshotCallback snapshot = {},
                       ProgressCallback progress = {}, SnapshotCallback batch = {});
