#include "library.hpp"
#include "player.hpp"
#include "thumbnails.hpp"
#include "window.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QListWidget>
#include <QLockFile>
#include <QMediaPlayer>
#include <QMouseEvent>
#include <QSlider>
#include <QVideoFrame>
#include <QVideoSink>
#include <QVideoWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QThread>
#include <QToolButton>
#include <QStyleFactory>
#include <QStyleOptionSlider>

namespace {
bool waitUntil(const std::function<bool()> &condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 5000) {
        qApp->processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    return condition();
}

bool checkPlayback(const QString &filename) {
    Player player;
    player.resize(960, 540);
    player.show();
    player.open({QFileInfo(filename).absoluteFilePath()}, 0);
    auto control = [&player](const QString &name) -> QToolButton * {
        for (auto *button : player.findChildren<QToolButton *>())
            if (button->accessibleName() == name)
                return button;
        return nullptr;
    };
    auto *playlist = player.findChild<QListWidget *>();
    auto *playlistButton = control("收起播放列表");
    auto *fullscreenButton = control("全屏");
    if (!playlist || !playlistButton || !fullscreenButton ||
        playlistButton->icon().isNull() || fullscreenButton->icon().isNull())
        return false;
    const QImage expanded = playlistButton->icon().pixmap(22, 22).toImage();
    const QImage enter = fullscreenButton->icon().pixmap(22, 22).toImage();
    playlistButton->click();
    if (!playlist->isHidden() || playlistButton->accessibleName() != "展开播放列表" ||
        playlistButton->icon().pixmap(22, 22).toImage() == expanded)
        return false;
    playlistButton->click();
    if (playlist->isHidden())
        return false;
    player.setFullscreen(true);
    if (fullscreenButton->accessibleName() != "退出全屏" ||
        fullscreenButton->icon().pixmap(22, 22).toImage() == enter)
        return false;
    player.setFullscreen(false);

    auto *media = player.findChild<QMediaPlayer *>();
    auto *view = player.findChild<QVideoWidget *>();
    QSlider *slider = nullptr;
    for (auto *candidate : player.findChildren<QSlider *>())
        if (candidate->accessibleName() == "播放进度")
            slider = candidate;
    if (!slider || !media || !view)
        return false;
    auto *sink = view->videoSink();
    if (!waitUntil([&] { return sink->videoFrame().isValid() && media->duration() >= 1600; }))
        return false;
    if (media->playbackState() != QMediaPlayer::PlayingState)
        return false;

    auto mouse = [view](QEvent::Type type) {
        const QPoint point = view->rect().center();
        const Qt::MouseButtons buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, point, view->mapToGlobal(point), Qt::LeftButton, buttons, Qt::NoModifier);
        QApplication::sendEvent(view, &event);
    };
    auto click = [&] {
        mouse(QEvent::MouseButtonPress);
        mouse(QEvent::MouseButtonRelease);
    };
    auto doubleClick = [&] {
        click();
        mouse(QEvent::MouseButtonDblClick);
        mouse(QEvent::MouseButtonRelease);
    };
    auto pressSpace = [view] {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(view, &press);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(view, &release);
    };
    int fullscreenRequests = 0;
    int playbackChanges = 0;
    QObject::connect(media, &QMediaPlayer::playbackStateChanged, &player, [&] { ++playbackChanges; });
    QObject::connect(&player, &Player::fullscreenRequested, &player, [&] {
        player.setFullscreen(++fullscreenRequests % 2 != 0);
    });
    doubleClick();
    if (playbackChanges || media->playbackState() != QMediaPlayer::PlayingState || fullscreenRequests != 1)
        return false;
    player.activateWindow();
    view->setFocus();
    if (!waitUntil([&] { return view->hasFocus(); }))
        return false;
    pressSpace();
    if (media->playbackState() != QMediaPlayer::PausedState)
        return false;
    playbackChanges = 0;
    click();
    if (fullscreenRequests != 1)
        return false;
    QEventLoop clickWindow;
    QTimer::singleShot(QApplication::doubleClickInterval() + 50, Qt::PreciseTimer,
                       &clickWindow, &QEventLoop::quit);
    clickWindow.exec();
    if (playbackChanges || media->playbackState() != QMediaPlayer::PausedState)
        return false;
    doubleClick();
    if (playbackChanges || media->playbackState() != QMediaPlayer::PausedState || fullscreenRequests != 2)
        return false;
    pressSpace();
    if (media->playbackState() != QMediaPlayer::PlayingState)
        return false;

    auto clickTimeline = [slider](int position) {
        QStyleOptionSlider option;
        option.initFrom(slider);
        option.orientation = Qt::Horizontal;
        option.minimum = slider->minimum();
        option.maximum = slider->maximum();
        option.sliderPosition = position;
        option.sliderValue = position;
        const QPoint point = slider->style()->subControlRect(
            QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, slider).center();
        QMouseEvent press(QEvent::MouseButtonPress, point, slider->mapToGlobal(point),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, point, slider->mapToGlobal(point),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(slider, &press);
        QApplication::sendEvent(slider, &release);
    };
    clickTimeline(450);
    if (!waitUntil([&] { return media->position() >= 425 && media->position() <= 475; }) ||
        media->playbackState() != QMediaPlayer::PlayingState)
        return false;
    media->pause();
    clickTimeline(1100);
    if (!waitUntil([&] { const auto pts = sink->videoFrame().startTime();
                         return pts >= 1000000 && pts <= 1200000; }) ||
        media->playbackState() != QMediaPlayer::PausedState)
        return false;
    media->play();

    slider->setSliderDown(true);
    slider->setSliderPosition(800);
    if (!waitUntil([&] { const auto pts = sink->videoFrame().startTime();
                         return pts >= 650000 && pts <= 950000; }))
        return false;
    slider->setSliderDown(false);
    if (media->playbackState() != QMediaPlayer::PlayingState)
        return false;
    media->pause();
    slider->setSliderDown(true);
    slider->setSliderPosition(300);
    slider->setSliderPosition(1300);
    if (!waitUntil([&] { const auto pts = sink->videoFrame().startTime();
                         return pts >= 1150000 && pts <= 1450000; }))
        return false;
    slider->setSliderDown(false);
    if (media->playbackState() != QMediaPlayer::PausedState)
        return false;

    media->setPosition(0);
    media->setPlaybackRate(0.2);
    player.setFullscreen(true);
    media->play();
    auto fixedVideo = [&] { return view->geometry() == player.rect(); };
    auto *bar = slider->window();
    if (!waitUntil(fixedVideo) || bar == &player || !playlist->isVisible() ||
        !waitUntil([&] { return bar->windowOpacity() < 0.8; }) ||
        bar->windowOpacity() < 0.2 || !fixedVideo() ||
        !waitUntil([&] { return !slider->isVisible(); }) ||
        playlist->isVisible() || playlistButton->isVisible() || !fixedVideo())
        return false;
    const QPoint point = view->rect().center();
    QMouseEvent move(QEvent::MouseMove, point, view->mapToGlobal(point),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view, &move);
    if (!slider->isVisible() || !playlist->isVisible() || !playlistButton->isVisible() ||
        !waitUntil([&] { return bar->windowOpacity() > 0.99; }) || !fixedVideo())
        return false;
    playlistButton->click();
    if (!fixedVideo() || !waitUntil([&] { return !slider->isVisible(); }))
        return false;
    media->pause();
    if (!slider->isVisible() || playlist->isVisible() || !fixedVideo())
        return false;
    player.setFullscreen(false);
    if (slider->window() != &player || !slider->isVisible() || playlist->isVisible())
        return false;
    const bool stayedPaused = media->playbackState() == QMediaPlayer::PausedState;
    player.release();
    return stayedPaused;
}

bool checkThumbnailCompression(const QString &cacheDir) {
    const QDir cache(cacheDir);
    if (!QDir().mkpath(cache.filePath("thumbs")))
        return false;
    const QString legacy = cache.filePath("thumbs/" + QString(64, 'a') + ".jpg");
    const QString currentStem = cache.filePath("thumbs/" + QString(64, 'b'));
    const QString ignored = cache.filePath("thumbs/manual.jpg");
    const QString alreadySmall = cache.filePath("thumbs/" + QString(64, 'c') + ".jpg");
    QImage sample(352, 198, QImage::Format_RGB32);
    for (int y = 0; y < sample.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(sample.scanLine(y));
        for (int x = 0; x < sample.width(); ++x)
            line[x] = qRgb((x * 17 + y * 3) % 256, (x * 5 + y * 11) % 256, (x ^ y) % 256);
    }
    QImage solid(sample.size(), QImage::Format_RGB32);
    solid.fill(Qt::black);
    if (!sample.save(legacy, "jpeg", 84) || !sample.save(ignored, "jpeg", 84) ||
        !sample.save(alreadySmall, "jpeg", 5))
        return false;

    const QString current = saveThumbnail(currentStem, solid);
    if (current.isEmpty() || QImage(current).size() != solid.size())
        return false;
    if (!thumbnailMigrationNeeded(cacheDir))
        return !qEnvironmentVariableIsSet("VIDEOSORTER_REQUIRE_WEBP") && current.endsWith(".jpg");
    if (!current.endsWith(".webp"))
        return false;

    const Cancellation cancelled{true};
    if (migrateThumbnails(cacheDir, cancelled).changed || !thumbnailMigrationNeeded(cacheDir))
        return false;

    const qint64 oldSize = QFileInfo(legacy).size();
    const qint64 smallSize = QFileInfo(alreadySmall).size();
    const qint64 currentSize = QFileInfo(current).size();
    const Cancellation active{false};
    const auto first = migrateThumbnails(cacheDir, active);
    const QString alternate = alternateThumbnailPath(legacy);
    const QFileInfo smallFile(alreadySmall);
    const QFileInfo smallResult(smallFile.exists() ? alreadySmall : alternateThumbnailPath(alreadySmall));
    if (first.changed < 1 || first.savedBytes <= 0 || QFileInfo::exists(legacy) ||
        !smallResult.exists() || smallResult.size() > smallSize ||
        QFileInfo(current).size() != currentSize || QFileInfo(ignored).size() != oldSize ||
        QImage(alternate).size() != sample.size() || thumbnailMigrationNeeded(cacheDir))
        return false;
    const auto again = migrateThumbnails(cacheDir, active);
    return again.changed == 0 && again.savedBytes == 0;
}

bool checkDeletedThumbnail(const QString &root, const QString &sample) {
    const QDir dir(root);
    if (!dir.mkdir("cleanup-videos"))
        return false;
    const QString media = dir.filePath("cleanup-videos");
    const QString cache = dir.filePath("cleanup-cache");
    const QString deleted = QDir(media).filePath("待删除.mp4");
    const QString kept = QDir(media).filePath("保留.mp4");
    if (!QFile::copy(sample, deleted) || !QFile::copy(sample, kept))
        return false;
    const Cancellation active{false}, stopped{true};
    const auto initial = scanLibrary({media}, true, cache, active);
    const auto singleFile = scanLibrary({deleted}, false, cache, active);
    if (initial.videos.size() != 2 || singleFile.videos.size() != 1)
        return false;
    const QString thumbnail = singleFile.videos.first().thumbnail;
    const QString alternate = thumbnail.endsWith(".jpg") ? alternateThumbnailPath(thumbnail) :
        thumbnail.chopped(5) + ".jpg";
    if (thumbnail.isEmpty() || !QFile::copy(thumbnail, alternate) || !QFile::remove(deleted))
        return false;
    if (!scanLibrary({media}, true, cache, stopped).cancelled || !QFile::exists(thumbnail))
        return false;
    QLockFile maintenance(thumbnailMaintenanceLock(cache));
    if (!maintenance.tryLock() || !scanLibrary({media}, true, cache, active).warnings.isEmpty() ||
        !QFile::exists(thumbnail) || !QFile::exists(alternate))
        return false;
    maintenance.unlock();
    const auto refreshed = scanLibrary({media}, true, cache, active);
    return refreshed.warnings.isEmpty() && refreshed.decoded == 0 && refreshed.videos.size() == 1 &&
        refreshed.videos.first().path == kept && QFile::exists(refreshed.videos.first().thumbnail) &&
        !QFile::exists(thumbnail) && !QFile::exists(alternate);
}

int selfTest(const QString &sample) {
    if (QApplication::windowIcon().isNull() || QApplication::windowIcon().pixmap(32, 32).isNull())
        return 1;
    QTemporaryDir sandbox;
    if (!sandbox.isValid())
        return 1;
    QDir dir(sandbox.path());
    if (!dir.mkdir("videos"))
        return 1;
    const auto media = dir.filePath("videos");
    const auto cache = dir.filePath("cache");
    auto write = [&](const QString &name, const QByteArray &text) {
        QFile file(QDir(media).filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    const Cancellation active{false};
    if (!write("旧的视频.mp4", "invalid but selectable"))
        return 1;
    auto first = scanLibrary({media}, true, cache, active);
    if (first.videos.size() != 1 || first.decoded != 1 || first.warnings.size() ||
        first.videos.first().error.isEmpty())
        return 1;
    bool snapshotSeen = false;
    auto reopened = scanLibrary({media}, true, cache, active, [&snapshotSeen](Videos saved) {
        snapshotSeen = saved.size() == 1 && saved.first().name == "旧的视频.mp4";
    });
    if (!snapshotSeen || reopened.videos.size() != 1 || reopened.decoded != 0)
        return 1;
    if (!QFile::remove(QDir(media).filePath("旧的视频.mp4")) || !write("新增.mp4", "new file"))
        return 1;
    auto refreshed = scanLibrary({media}, true, cache, active);
    if (refreshed.decoded != 1 || refreshed.videos.size() != 1 ||
        refreshed.videos.first().name != "新增.mp4")
        return 1;
    if (!write("新增.mp4", "edited file with a different size"))
        return 1;
    const auto edited = scanLibrary({media}, true, cache, active);
    if (edited.decoded != 1 || edited.videos.first().bytes <= refreshed.videos.first().bytes)
        return 1;
    const Cancellation stopped{true};
    if (!scanLibrary({media}, true, cache, stopped).cancelled)
        return 1;
    const auto afterCancel = scanLibrary({media}, true, cache, active);
    if (afterCancel.videos.size() != 1 || afterCancel.decoded != 0)
        return 1;
    if (!checkThumbnailCompression(cache)) {
        QTextStream(stderr) << "Thumbnail compression check failed\n";
        return 1;
    }
    if (!sample.isEmpty() && !checkDeletedThumbnail(sandbox.path(), sample)) {
        QTextStream(stderr) << "Deleted thumbnail cleanup check failed\n";
        return 1;
    }
    Window window(cache);
    window.show();
    qApp->processEvents();
    window.close();
    if (!sample.isEmpty() && !checkPlayback(sample)) {
        QTextStream(stderr) << "Playback / timeline check failed\n";
        return 1;
    }
    return 0;
}

void setTheme(QApplication &app) {
    app.setStyle(QStyleFactory::create("Fusion"));
    QPalette palette;
    palette.setColor(QPalette::Window, QColor("#1a202b"));
    palette.setColor(QPalette::WindowText, QColor("#eaf0fc"));
    palette.setColor(QPalette::Base, QColor("#121821"));
    palette.setColor(QPalette::AlternateBase, QColor("#1c2533"));
    palette.setColor(QPalette::Text, QColor("#eaf0fc"));
    palette.setColor(QPalette::Button, QColor("#2b3648"));
    palette.setColor(QPalette::ButtonText, QColor("#f0f5ff"));
    palette.setColor(QPalette::Highlight, QColor("#205796"));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor("#aab8cc"));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor("#7c899e"));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor("#7c899e"));
    app.setPalette(palette);
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VideoSorter");
    app.setApplicationName("VideoSorterNative");
    app.setApplicationDisplayName("VideoSorter · 视频分类器");
    app.setApplicationVersion(VIDEO_SORTER_VERSION);
    app.setWindowIcon(QIcon(":/icons/videosorter-icon.png"));
    setTheme(app);

    QCommandLineParser command;
    command.setApplicationDescription("VideoSorter");
    command.addHelpOption();
    command.addVersionOption();
    const QCommandLineOption test("self-test", "运行索引和窗口自检");
    const QCommandLineOption report("scan-report", "扫描指定目录并输出 JSON 计时");
    const QCommandLineOption flat("flat", "只扫描当前目录");
    const QCommandLineOption cache("cache-dir", "使用单独的缓存目录", "path");
    command.addOptions({test, report, flat, cache});
    command.addPositionalArgument("path", "要打开的文件或目录", "[path …]");
    command.process(app);
    if (command.isSet(test))
        return selfTest(command.positionalArguments().value(0));
    const auto paths = command.positionalArguments();
    const QString cacheDir = command.isSet(cache) ? QDir(command.value(cache)).absolutePath() :
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (command.isSet(report)) {
        if (paths.empty()) {
            QTextStream(stderr) << "--scan-report requires a directory or file\n";
            return 2;
        }
        const Cancellation cancel{false};
        QElapsedTimer timer;
        timer.start();
        qint64 firstList = -1;
        const auto scanned = scanLibrary(paths, !command.isSet(flat), cacheDir, cancel, [&](Videos) {
            firstList = timer.nsecsElapsed();
        });
        QJsonObject stats{
            {"videos", int(scanned.videos.size())}, {"decoded", int(scanned.decoded)},
            {"snapshot_ms", firstList < 0 ? QJsonValue() : QJsonValue(firstList / 1e6)},
            {"total_ms", timer.nsecsElapsed() / 1e6},
        };
        for (auto type : {Video::None, Video::Silent, Video::Audible}) {
            const auto count = std::count_if(scanned.videos.begin(), scanned.videos.end(),
                [type](const Video &video){ return video.audio == type; });
            stats.insert(type == Video::None ? "without_audio" : type == Video::Silent ? "silent" : "audible",
                         int(count));
        }
        stats.insert("thumbnails", int(std::count_if(scanned.videos.begin(), scanned.videos.end(),
            [](const Video &video){ return !video.thumbnail.isEmpty(); })));
        stats.insert("errors", int(std::count_if(scanned.videos.begin(), scanned.videos.end(),
            [](const Video &video){ return !video.error.isEmpty(); })));
        QTextStream(stdout) << QJsonDocument(stats).toJson(QJsonDocument::Compact) << '\n';
        for (const auto &warning : scanned.warnings)
            QTextStream(stderr) << warning << '\n';
        return scanned.warnings.isEmpty() ? 0 : 1;
    }
    Window window(cacheDir);
    window.show();
    if (!paths.isEmpty())
        QTimer::singleShot(0, &window, [&]{ window.open(paths); });
    return app.exec();
}
