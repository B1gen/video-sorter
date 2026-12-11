#include "library.hpp"
#include "thumbnails.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFile>
#include <QHash>
#include <QLockFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QThread>
#include <QThreadPool>
#include <QUuid>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>
#include <mutex>
#include <optional>

namespace {
const QString fileColumns = QStringLiteral(
    "path,filename,bytes,stamp,mtime,duration,fps,width,height,codec,audio,error,thumbnail");
const QString schema = QStringLiteral(
    "CREATE TABLE IF NOT EXISTS video (path TEXT PRIMARY KEY, filename TEXT, bytes INTEGER, stamp INTEGER, "
    "mtime INTEGER, duration REAL, fps REAL, width INTEGER, height INTEGER, codec TEXT, audio INTEGER, "
    "error TEXT, thumbnail TEXT)");

std::filesystem::path fileSystemPath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(QFile::encodeName(path).constData());
#endif
}

bool fileMissing(const QString &path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(fileSystemPath(path), error);
    return status.type() == std::filesystem::file_type::not_found &&
        (!error || error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory);
}

class Index {
public:
    explicit Index(const QString &directory)
        : connection(QUuid::createUuid().toString()),
          db(QSqlDatabase::addDatabase("QSQLITE", connection)) {
        if (!QDir().mkpath(directory))
            return;
        db.setDatabaseName(QDir(directory).filePath("catalog-v1.sqlite"));
        if (!db.open())
            return;
        QSqlQuery query(db);
        query.exec("PRAGMA busy_timeout=5000");
        query.exec("PRAGMA journal_mode=WAL");
        query.exec("PRAGMA synchronous=NORMAL");
        ready = query.exec(schema) && query.exec(
            "CREATE TABLE IF NOT EXISTS catalog (scope TEXT, path TEXT, PRIMARY KEY(scope,path))") &&
            query.exec("CREATE INDEX IF NOT EXISTS catalog_path ON catalog(path)") &&
            query.exec("CREATE TABLE IF NOT EXISTS thumbnail_cleanup (thumbnail TEXT PRIMARY KEY, filename TEXT)");
    }

    ~Index() {
        find.reset();
        db.close();
        db = {};
        QSqlDatabase::removeDatabase(connection);
    }

    Videos snapshot(const QString &scope) {
        Videos result;
        if (!ready)
            return result;
        QSqlQuery query(db);
        query.prepare("SELECT " + fileColumns + " FROM video WHERE path IN "
                      "(SELECT path FROM catalog WHERE scope=?)");
        query.addBindValue(scope);
        if (query.exec())
            while (query.next())
                result.append(read(query));
        return result;
    }

    std::optional<Video> cached(const QString &key, qint64 bytes, qint64 stamp) {
        if (!ready)
            return std::nullopt;
        if (!find) {
            find.emplace(db);
            find->prepare("SELECT " + fileColumns + " FROM video WHERE path=? AND bytes=? AND stamp=?");
        }
        find->bindValue(0, key);
        find->bindValue(1, bytes);
        find->bindValue(2, stamp);
        if (!find->exec() || !find->next())
            return std::nullopt;
        Video video = read(*find);
        find->finish();
        return video;
    }

    bool save(const QString &scope, const Videos &videos, const QVector<qsizetype> &changed,
              const QStringList &missing) {
        if (!ready || !db.transaction())
            return false;
        QSqlQuery update(db);
        update.prepare("INSERT OR REPLACE INTO video (" + fileColumns + ") VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
        for (qsizetype row : changed) {
            const Video &video = videos[row];
            update.bindValue(0, pathKey(video.path));
            update.bindValue(1, video.path);
            update.bindValue(2, video.bytes);
            update.bindValue(3, video.stamp);
            update.bindValue(4, video.modified.toMSecsSinceEpoch());
            update.bindValue(5, video.duration);
            update.bindValue(6, video.fps);
            update.bindValue(7, video.width);
            update.bindValue(8, video.height);
            update.bindValue(9, video.codec);
            update.bindValue(10, int(video.audio));
            update.bindValue(11, video.error);
            update.bindValue(12, video.thumbnail);
            if (!update.exec()) {
                db.rollback();
                return false;
            }
        }
        QSqlQuery remove(db);
        remove.prepare("DELETE FROM catalog WHERE scope=?");
        remove.addBindValue(scope);
        if (!remove.exec()) {
            db.rollback();
            return false;
        }
        QSqlQuery insert(db);
        insert.prepare("INSERT INTO catalog(scope,path) VALUES(?,?)");
        for (const Video &video : videos) {
            insert.bindValue(0, scope);
            insert.bindValue(1, pathKey(video.path));
            if (!insert.exec()) {
                db.rollback();
                return false;
            }
        }
        if (!recordRemovedVideos(missing)) {
            db.rollback();
            return false;
        }
        if (db.commit())
            return true;
        db.rollback();
        return false;
    }

    void cleanRemovedThumbnails(const QString &cacheDir, const Cancellation &cancel) {
        if (!ready || cancel)
            return;
        QSqlQuery pending(db);
        if (!pending.exec("SELECT thumbnail,filename FROM thumbnail_cleanup") || !pending.next())
            return;
        QList<QPair<QString, QString>> jobs;
        do {
            jobs.append({pending.value(0).toString(), pending.value(1).toString()});
        } while (!cancel && pending.next());
        pending.finish();

        const QFileInfo directory(QDir(cacheDir).filePath("thumbs"));
        QLockFile lock(thumbnailMaintenanceLock(cacheDir));
        if (cancel || directory.isSymLink() || (directory.exists() && !lock.tryLock(500)))
            return;
        QSqlQuery done(db);
        done.prepare("DELETE FROM thumbnail_cleanup WHERE thumbnail=?");
        for (const auto &[thumbnail, filename] : jobs) {
            if (cancel)
                break;
            // A file restored after the scan may reuse the same cache key.
            if (QFileInfo::exists(filename) || (fileMissing(filename) && removeCachedThumbnail(cacheDir, thumbnail))) {
                done.bindValue(0, thumbnail);
                done.exec();
            }
        }
    }

private:
    bool recordRemovedVideos(const QStringList &missing) {
        if (missing.isEmpty())
            return true;
        QSqlQuery queue(db), forgetScopes(db), forgetVideo(db);
        if (!queue.prepare("INSERT OR IGNORE INTO thumbnail_cleanup SELECT thumbnail,filename "
                           "FROM video WHERE path=? AND thumbnail<>''") ||
            !forgetScopes.prepare("DELETE FROM catalog WHERE path=?") ||
            !forgetVideo.prepare("DELETE FROM video WHERE path=?"))
            return false;
        for (const QString &path : missing) {
            if (!fileMissing(path))
                continue;
            const QString key = pathKey(path);
            for (auto *query : {&queue, &forgetScopes, &forgetVideo}) {
                query->bindValue(0, key);
                if (!query->exec())
                    return false;
            }
        }
        return true;
    }

    static Video read(const QSqlQuery &query) {
        Video video;
        video.path = query.value(1).toString();
        video.name = QFileInfo(video.path).fileName();
        video.bytes = query.value(2).toLongLong();
        video.stamp = query.value(3).toLongLong();
        video.modified = QDateTime::fromMSecsSinceEpoch(query.value(4).toLongLong());
        video.duration = query.value(5).toDouble();
        video.fps = query.value(6).toDouble();
        video.width = query.value(7).toInt();
        video.height = query.value(8).toInt();
        video.codec = query.value(9).toString();
        video.audio = Video::Audio(query.value(10).toInt());
        video.error = query.value(11).toString();
        video.thumbnail = query.value(12).toString();
        return video;
    }

    QString connection;
    QSqlDatabase db;
    std::optional<QSqlQuery> find;
    bool ready = false;
};

qint64 fileStamp(const QFileInfo &info) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(fileSystemPath(info.absoluteFilePath()), error);
    return error ? info.lastModified().toMSecsSinceEpoch() : time.time_since_epoch().count();
}

QString durationGroup(double duration) {
    if (duration <= 0)
        return QStringLiteral("未知时长");
    const std::pair<double, const char *> limits[] = {
        {5, "≤ 5 秒"}, {10, "5–10 秒"}, {20, "10–20 秒"}, {30, "20–30 秒"},
        {60, "30 秒 – 1 分钟"}, {120, "1 – 2 分钟"}, {300, "2 – 5 分钟"},
        {600, "5 – 10 分钟"}, {1800, "10 – 30 分钟"}
    };
    for (const auto &[maximum, label] : limits)
        if (duration <= maximum + .6)
            return QString::fromUtf8(label);
    return QStringLiteral("> 30 分钟");
}

QString fpsGroup(double fps) {
    if (fps <= 0)
        return QStringLiteral("未知帧率");
    for (int standard : {12, 15, 24, 25, 30, 48, 50, 60, 75, 90, 100, 120, 144, 165, 200, 240})
        if (std::abs(fps - standard) <= standard * .02)
            return QString::number(standard) + " fps";
    return QString::number(std::round(fps * 100) / 100, 'g', 8) + " fps";
}

QString resolutionGroup(const Video &video) {
    int pixels = std::min(video.width, video.height);
    if (pixels <= 0)
        return QStringLiteral("未知分辨率");
    for (int standard : {144, 240, 360, 480, 540, 576, 720, 900, 1080, 1200, 1260, 1440, 1600, 2160, 2880, 3384, 4320})
        if (std::abs(pixels - standard) <= standard * .03) {
            pixels = standard;
            break;
        }
    const QString suffix = pixels == 1440 ? " (2K)" : pixels == 2160 ? " (4K)" :
        pixels == 2880 ? " (5K)" : pixels == 3384 ? " (6K)" : pixels == 4320 ? " (8K)" : "";
    return QString::number(pixels) + 'p' + suffix;
}
}

QString pathKey(const QString &path) {
    const auto absolute = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
#ifdef Q_OS_WIN
    return absolute.toCaseFolded();
#else
    return absolute;
#endif
}

bool isVideo(const QString &path) {
    static const QSet<QString> extensions = {
        "mp4","m4v","mov","mkv","webm","avi","wmv","flv","f4v","mpg","mpeg","mpe","m2v",
        "ts","mts","m2ts","vob","3gp","3g2","asf","rm","rmvb","ogv","divx","mxf","dv"
    };
    const QFileInfo info(path);
    return !info.fileName().startsWith('.') && extensions.contains(info.suffix().toLower());
}

QString formatTime(double seconds) {
    if (seconds < 0)
        return "--:--";
    const qint64 total = std::llround(seconds);
    const auto mmss = QString("%1:%2").arg(total / 60 % 60, total >= 3600 ? 2 : 1, 10, QChar('0'))
                                      .arg(total % 60, 2, 10, QChar('0'));
    return total >= 3600 ? QString::number(total / 3600) + ':' + mmss : mmss;
}

QString formatBytes(qint64 bytes) {
    double value = bytes;
    for (const QString &unit : QStringList{"B", "KB", "MB", "GB", "TB"}) {
        if (value < 1024 || unit == "TB")
            return QString::number(value, 'f', unit == "B" ? 0 : 1) + ' ' + unit;
        value /= 1024;
    }
    return {};
}

QStringList groupModes() {
    return {"时长", "帧率", "分辨率", "分辨率 → 帧率", "分辨率 → 时长", "时长 → 帧率",
            "分辨率 → 帧率 → 时长", "声音", "声音 → 时长", "声音 → 分辨率", "修改日期"};
}

QStringList groupFor(const Video &video, int mode) {
    static const QStringList audio = {"声音未知", "无声音（没有音轨）", "有音轨（未测音量）",
                                     "无声音（音轨是静音）", "有声音"};
    switch (mode) {
    case 1: return {fpsGroup(video.fps)};
    case 2: return {resolutionGroup(video)};
    case 3: return {resolutionGroup(video), fpsGroup(video.fps)};
    case 4: return {resolutionGroup(video), durationGroup(video.duration)};
    case 5: return {durationGroup(video.duration), fpsGroup(video.fps)};
    case 6: return {resolutionGroup(video), fpsGroup(video.fps), durationGroup(video.duration)};
    case 7: return {audio.value(video.audio)};
    case 8: return {audio.value(video.audio), durationGroup(video.duration)};
    case 9: return {audio.value(video.audio), resolutionGroup(video)};
    case 10: return {video.modified.isValid() ? video.modified.date().toString(Qt::ISODate) : "未知日期"};
    default: return {durationGroup(video.duration)};
    }
}

ScanResult scanLibrary(const QStringList &roots, bool recursive, const QString &cacheDir,
                       const Cancellation &cancel, SnapshotCallback snapshot, ProgressCallback progress, SnapshotCallback batch) {
    Index index(cacheDir);
    QStringList normalized;
    for (const auto &root : roots)
        normalized.append(pathKey(root));
    normalized.removeDuplicates();
    normalized.sort();
    const auto scope = QString::fromLatin1(QCryptographicHash::hash(
        (normalized.join(QChar::Null) + (recursive ? "\nrecursive" : "\nflat")).toUtf8(),
        QCryptographicHash::Sha256).toHex());
    ScanResult result;
    QHash<QString, qsizetype> previousRows;
    auto previous = index.snapshot(scope);
    previousRows.reserve(previous.size());
    for (qsizetype row = 0; row < previous.size(); ++row)
        previousRows.insert(pathKey(previous[row].path), row);
    if (snapshot && !previous.empty() && !cancel)
        snapshot(previous);

    QSet<QString> seen;
    QVector<qsizetype> changed;
    auto add = [&](const QFileInfo &entry) {
        if (!isVideo(entry.fileName()))
            return;
        const QString path = entry.absoluteFilePath();
        const QString key = pathKey(path);
        if (seen.contains(key))
            return;
        seen.insert(key);
        const qint64 size = entry.size();
        const qint64 stamp = fileStamp(entry);
        auto old = previousRows.constFind(key);
        if (old != previousRows.cend() && previous[*old].bytes == size && previous[*old].stamp == stamp) {
            result.videos.append(std::as_const(previous)[*old]);
            result.videos.last().path = path;
            return;
        }
        if (auto cached = index.cached(key, size, stamp)) {
            cached->path = path;
            result.videos.append(std::move(*cached));
            return;
        }
        Video video;
        video.path = path;
        video.name = entry.fileName();
        video.bytes = size;
        video.stamp = stamp;
        video.modified = entry.lastModified();
        changed.append(result.videos.size());
        result.videos.append(std::move(video));
    };

    for (const QString &location : roots) {
        if (cancel)
            break;
        const QFileInfo root(location);
        if (root.isFile()) {
            add(root);
            continue;
        }
        if (!root.isDir() || !root.isReadable()) {
            if (previousRows.contains(pathKey(location)) && fileMissing(root.absoluteFilePath()))
                continue;
            result.warnings.append(QString("无法访问：%1").arg(location));
            continue;
        }
        QStringList directories{root.absoluteFilePath()};
        while (!directories.empty() && !cancel) {
            const auto directory = directories.takeLast();
            QDirIterator entries(directory, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
            while (entries.hasNext() && !cancel) {
                const QFileInfo entry = entries.nextFileInfo();
                if (entry.isFile())
                    add(entry);
                else if (recursive && entry.isDir() && !entry.isSymLink() && !entry.fileName().startsWith('$'))
                    directories.append(entry.absoluteFilePath());
            }
        }
    }
    if (cancel) {
        result.cancelled = true;
        return result;
    }

    const bool showPartial = batch && previous.empty();
    if (showPartial && result.videos.size() > changed.size()) {
        Videos reusable;
        auto next = changed.cbegin();
        for (qsizetype row = 0; row < result.videos.size(); ++row) {
            if (next != changed.cend() && row == *next)
                ++next;
            else
                reusable.append(std::as_const(result.videos)[row]);
        }
        batch(std::move(reusable));
    }
    if (!changed.empty()) {
        QDir().mkpath(QDir(cacheDir).filePath("thumbs"));
        QThreadPool workers;
        workers.setMaxThreadCount(std::clamp(QThread::idealThreadCount(), 1, 6));
        const qsizetype total = changed.size();
        if (progress)
            progress(0, total);
        Video *rows = result.videos.data();
        std::atomic<qsizetype> done{0};
        std::mutex batchLock;
        Videos pending;
        bool firstBatch = true;
        QtConcurrent::blockingMap(&workers, changed, [&](qsizetype row) {
            if (cancel)
                return;
            rows[row] = probeVideo(std::move(rows[row]), cacheDir, cancel);
            if (showPartial && !cancel) {
                const std::lock_guard guard(batchLock);
                pending.append(rows[row]);
                if (std::exchange(firstBatch, false) || pending.size() >= 48)
                    batch(std::exchange(pending, {}));
            }
            const auto count = ++done;
            if (progress && (count % 16 == 0 || count == total))
                progress(count, total);
        });
        if (showPartial && !pending.isEmpty() && !cancel)
            batch(std::move(pending));
        result.decoded = done;
    }
    result.cancelled = cancel;
    if (!cancel && result.warnings.empty()) {
        QStringList missing;
        for (auto row = previousRows.cbegin(); row != previousRows.cend(); ++row)
            if (!seen.contains(row.key()))
                missing.append(std::as_const(previous)[row.value()].path);
        if ((!changed.empty() || !missing.empty() || seen.size() != previousRows.size()) &&
            !index.save(scope, result.videos, changed, missing))
            result.warnings.append("无法保存目录索引");
        else
            index.cleanRemovedThumbnails(cacheDir, cancel);
    }
    return result;
}
