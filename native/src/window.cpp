#include "window.hpp"
#include "player.hpp"
#include "thumbnails.hpp"

#include <QAbstractListModel>
#include <QApplication>
#include <QAudioOutput>
#include <QCache>
#include <QCheckBox>
#include <QClipboard>
#include <QCollator>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMediaPlayer>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStorageInfo>
#include <QStyledItemDelegate>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QVideoWidget>
#include <QVideoSink>
#include <QVideoFrame>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>
#include <utility>

class VideoModel final : public QAbstractListModel {
public:
    using QAbstractListModel::QAbstractListModel;
    Videos videos;
    qsizetype rowCountFast() const { return videos.size(); }
    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(rowCountFast());
    }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() >= videos.size())
            return {};
        const auto &video = videos[index.row()];
        if (role == Qt::DisplayRole)
            return video.name;
        if (role == Qt::ToolTipRole)
            return QString("%1\n%2 × %3 · %4 · %5").arg(video.path).arg(video.width).arg(video.height)
                .arg(video.codec, formatBytes(video.bytes));
        return {};
    }
    void append(const Videos &rows) {
        if (rows.empty())
            return;
        const int start = rowCount();
        beginInsertRows({}, start, start + int(rows.size()) - 1);
        videos.append(rows);
        endInsertRows();
    }
    void replace(Videos rows) {
        if (videos == rows)
            return;
        beginResetModel();
        videos = std::move(rows);
        endResetModel();
    }
};

class VideoProxy final : public QSortFilterProxyModel {
public:
    explicit VideoProxy(VideoModel *source) : QSortFilterProxyModel(source), model(source) {
        collator.setNumericMode(true);
        collator.setCaseSensitivity(Qt::CaseInsensitive);
        setSourceModel(source);
    }
    void filter(QString search, int grouping, QStringList selected) {
        text = search.trimmed();
        mode = grouping;
        category = std::move(selected);
        invalidateFilter();
    }
    void order(int column, bool descending) {
        field = column;
        invalidate();
        sort(0, descending ? Qt::DescendingOrder : Qt::AscendingOrder);
    }
    const Video &at(const QModelIndex &index) const { return model->videos[mapToSource(index).row()]; }
protected:
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        const auto &video = model->videos[row];
        if (!text.isEmpty() && !video.name.contains(text, Qt::CaseInsensitive))
            return false;
        return category.isEmpty() || groupFor(video, mode).mid(0, category.size()) == category;
    }
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override {
        const auto &a = model->videos[left.row()];
        const auto &b = model->videos[right.row()];
        switch (field) {
        case 1: if (a.duration != b.duration) return a.duration < b.duration; break;
        case 2: if (a.fps != b.fps) return a.fps < b.fps; break;
        case 3: if (a.width * qint64(a.height) != b.width * qint64(b.height))
                    return a.width * qint64(a.height) < b.width * qint64(b.height);
                break;
        case 4: if (a.bytes != b.bytes) return a.bytes < b.bytes; break;
        case 5: if (a.audio != b.audio) return a.audio > b.audio; break;
        case 6: if (a.modified != b.modified) return a.modified < b.modified; break;
        default: break;
        }
        const int compare = collator.compare(a.name, b.name);
        return compare == 0 ? a.path < b.path : compare < 0;
    }
private:
    VideoModel *model;
    QCollator collator;
    QString text;
    QStringList category;
    int mode = 0;
    int field = 0;
};

namespace {
class GridDelegate final : public QStyledItemDelegate {
public:
    explicit GridDelegate(VideoProxy *proxy, QWidget *parent)
        : QStyledItemDelegate(parent), proxy(proxy), thumbnails(160) {}
    void chooseSize(int size) { width = size; thumbnails.clear(); }
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override {
        return {width + 14, width * 9 / 16 + 46};
    }
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto &video = proxy->at(index);
        painter->save();
        const auto card = option.rect.adjusted(3, 3, -3, -3);
        const bool selected = option.state & QStyle::State_Selected;
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? option.palette.highlight() : QColor("#262d39"));
        painter->drawRoundedRect(card, 7, 7);
        const QRect stage(card.left() + 4, card.top() + 4, width, width * 9 / 16);
        painter->fillRect(stage, QColor("#111720"));
        if (!video.thumbnail.isEmpty()) {
            if (!thumbnails.contains(video.thumbnail)) {
                QPixmap frame(video.thumbnail);
                if (frame.isNull()) {
                    const QString alternate = alternateThumbnailPath(video.thumbnail);
                    if (!alternate.isEmpty())
                        frame.load(alternate);
                }
                thumbnails.insert(video.thumbnail, new QPixmap(frame.isNull() ? frame :
                    frame.scaled(stage.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
            }
            if (const auto *frame = thumbnails.object(video.thumbnail); !frame->isNull())
                painter->drawPixmap(stage.center() - QPoint(frame->width()/2, frame->height()/2), *frame);
        }
        if (video.audio == Video::Silent || video.audio == Video::None) {
            const QRect badge(stage.left() + 5, stage.top() + 5, 38, 21);
            painter->fillRect(badge, QColor("#9f263c"));
            painter->setPen(Qt::white);
            painter->drawText(badge, Qt::AlignCenter, "无声");
        }
        painter->setPen(selected ? option.palette.highlightedText().color() : QColor("#f1f5ff"));
        painter->drawText(QRect(stage.left(), stage.bottom() + 4, width, 18), Qt::AlignLeft,
                          option.fontMetrics.elidedText(video.name, Qt::ElideMiddle, width));
        painter->setPen(selected ? option.palette.highlightedText().color() : QColor("#b9c5d8"));
        const auto detail = video.error.isEmpty() ?
            formatTime(video.duration) + " · " + groupFor(video, 1).first() + " · " + groupFor(video, 2).first() :
            video.error;
        painter->drawText(QRect(stage.left(), stage.bottom() + 22, width, 18), Qt::AlignLeft,
                          option.fontMetrics.elidedText(detail, Qt::ElideRight, width));
        painter->restore();
    }
private:
    VideoProxy *proxy;
    mutable QCache<QString, QPixmap> thumbnails;
    int width = 224;
};

QString menuPath(QString path) { return path.replace("&", "&&"); }

bool moveFile(const QString &source, const QString &target, const Cancellation &cancel) {
    const QStorageInfo sourceVolume(QFileInfo(source).absolutePath());
    const QStorageInfo targetVolume(QFileInfo(target).absolutePath());
    if (sourceVolume.isValid() && targetVolume.isValid() && sourceVolume.device() == targetVolume.device())
        return QFile::rename(source, target);

    QFile input(source);
    QFile output(target);
    if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return false;
    QByteArray buffer(1024 * 1024, Qt::Uninitialized);
    while (!cancel) {
        const qint64 count = input.read(buffer.data(), buffer.size());
        if (count <= 0) {
            if (count == 0 && output.flush()) {
                output.setPermissions(input.permissions());
                output.setFileTime(QFileInfo(source).lastModified(), QFileDevice::FileModificationTime);
                input.close();
                output.close();
                if (!cancel && QFile::remove(source))
                    return true;
            }
            break;
        }
        if (output.write(buffer.constData(), count) != count)
            break;
    }
    output.close();
    QFile::remove(target);
    return false;
}
}

Window::Window(QString directory)
    : cacheDir(std::move(directory)), settings("VideoSorter", "VideoSorterNative") {
    const QSettings old("VideoSorter", "视频分类器");
    saved = settings.value("catalogs", old.value("catalog_folders",
        QStringList{old.value("catalog_folder").toString()})).toStringList();
    saved.removeAll({});
    recent = settings.value("recent").toStringList();
    previewEnabled = settings.value("preview", old.value("hover_preview", true)).toBool();

    setWindowTitle("VideoSorter · 视频分类器");
    setAcceptDrops(true);
    resize(1280, 820);
    pages = new QStackedWidget(this);
    library = new QWidget;
    pages->addWidget(library);
    setCentralWidget(pages);
    auto *layout = new QVBoxLayout(library);
    dropLabel = new QLabel("把视频或文件夹拖到这里");
    dropLabel->setTextFormat(Qt::PlainText);
    dropLabel->setMinimumHeight(48);
    dropLabel->setAlignment(Qt::AlignCenter);
    dropLabel->setStyleSheet("border: 1px dashed #63718b; border-radius: 7px; color: #d7e5ff");
    layout->addWidget(dropLabel);
    auto *bar = new QHBoxLayout;
    layout->addLayout(bar);
    auto *openButton = new QPushButton("选择文件夹…");
    auto *refreshButton = new QPushButton("重新扫描");
    stopButton = new QPushButton("停止");
    stopButton->setEnabled(false);
    rememberButton = new QPushButton("新建目录");
    rememberButton->setEnabled(false);
    auto *moveButton = new QPushButton("移动到…");
    auto *moveMenu = new QMenu(moveButton);
    moveButton->setMenu(moveMenu);
    connect(moveMenu, &QMenu::aboutToShow, this, [this, moveMenu] {
        moveMenu->clear();
        moveMenu->addAction("选择目标文件夹…", this, [this]{ moveSelection(); });
        if (roots.size() == 1 && QFileInfo(roots.first()).isDir()) {
            auto *subfolders = moveMenu->addMenu("当前目录的子文件夹");
            for (const QFileInfo &folder : QDir(roots.first()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                subfolders->addAction(menuPath(folder.fileName()), this, [this, folder]{ moveSelection(folder.absoluteFilePath()); });
            subfolders->addAction("新建子文件夹…", this, [this]{
                bool ok = false;
                const QString name = QInputDialog::getText(this, "新建子文件夹", "文件夹名称", QLineEdit::Normal, {}, &ok).trimmed();
                if (!ok || name.isEmpty())
                    return;
                if (name == "." || name == ".." || name.contains('/') || name.contains('\\') || !QDir(roots.first()).mkdir(name)) {
                    report("无法创建子文件夹");
                    return;
                }
                moveSelection(QDir(roots.first()).filePath(name));
            });
        }
        if (!recent.empty()) {
            auto *destinations = moveMenu->addMenu("最近用过的文件夹");
            for (const auto &path : recent)
                destinations->addAction(menuPath(path), this, [this, path]{ moveSelection(path); });
            destinations->addAction("清空历史", this, [this]{ recent.clear(); settings.remove("recent"); });
        }
    });
    group = new QComboBox;
    group->addItems(groupModes());
    group->setCurrentIndex(qBound(0, settings.value("group", 0).toInt(), group->count() - 1));
    auto *order = new QComboBox;
    order->addItems({"文件名", "时长", "帧率", "分辨率", "大小", "声音", "修改日期"});
    order->setCurrentIndex(qBound(0, settings.value("order", 0).toInt(), order->count() - 1));
    auto *descending = new QCheckBox("倒序");
    descending->setChecked(settings.value("descending", false).toBool());
    auto *search = new QLineEdit;
    search->setPlaceholderText("按文件名筛选…");
    search->setClearButtonEnabled(true);
    auto *size = new QSlider(Qt::Horizontal);
    size->setRange(0, 3);
    size->setValue(settings.value("thumbnail_size", 1).toInt());
    size->setMaximumWidth(100);
    size->setAccessibleName("缩略图大小");
    for (auto *widget : std::initializer_list<QWidget *>{openButton, refreshButton, stopButton, rememberButton,
         moveButton, new QLabel("分组"), group, new QLabel("排序"), order, descending, search, size})
        bar->addWidget(widget);

    auto *split = new QSplitter;
    tree = new QTreeWidget;
    tree->setHeaderHidden(true);
    tree->setUniformRowHeights(true);
    tree->setMinimumWidth(165);
    list = new QListView;
    list->setViewMode(QListView::IconMode);
    list->setResizeMode(QListView::Adjust);
    list->setMovement(QListView::Static);
    list->setLayoutMode(QListView::Batched);
    list->setBatchSize(128);
    list->setUniformItemSizes(true);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setMouseTracking(true);
    list->viewport()->installEventFilter(this);
    list->setContextMenuPolicy(Qt::CustomContextMenu);
    model = new VideoModel(this);
    proxy = new VideoProxy(model);
    list->setModel(proxy);
    auto *delegate = new GridDelegate(proxy, list);
    list->setItemDelegate(delegate);
    auto tileSize = [this, delegate](int index) {
        clearPreview();
        delegate->chooseSize(160 + index * 64);
        list->setGridSize(delegate->sizeHint({}, {}));
        settings.setValue("thumbnail_size", index);
    };
    connect(size, &QSlider::valueChanged, this, tileSize);
    split->addWidget(tree);
    split->addWidget(list);
    split->setStretchFactor(1, 1);
    split->setSizes({200, 1000});
    layout->addWidget(split, 1);

    progress = new QProgressBar;
    progress->setMaximumWidth(220);
    progress->hide();
    statusBar()->addPermanentWidget(progress);
    statusBar()->showMessage("请选择或拖入一个文件夹");
    previewTimer = new QTimer(this);
    previewTimer->setSingleShot(true);
    previewTimer->setInterval(350);
    tileSize(size->value());

    auto *file = menuBar()->addMenu("文件");
    file->addAction("选择文件夹…", QKeySequence::Open, this, [this]{ chooseFolder(false); });
    file->addAction("重新扫描", QKeySequence::Refresh, this, [this]{ if (!roots.empty()) open(roots); });
    recursive = file->addAction("包含子文件夹");
    recursive->setCheckable(true);
    recursive->setChecked(settings.value("recursive", old.value("recursive", true)).toBool());
    connect(recursive, &QAction::toggled, this, [this](bool checked) {
        settings.setValue("recursive", checked);
        if (!roots.empty())
            open(roots);
    });
    file->addSeparator();
    file->addAction("退出", QKeySequence::Quit, this, &Window::close);
    catalog = menuBar()->addMenu("目录");
    connect(catalog, &QMenu::aboutToShow, this, &Window::rebuildCatalogMenu);
    auto *edit = menuBar()->addMenu("编辑");
    edit->addAction("全选", QKeySequence::SelectAll, list, &QListView::selectAll);
    edit->addAction("移动到…", QKeySequence("Ctrl+M"), this, [this]{ moveSelection(); });
    undoAction = edit->addAction("撤销移动", QKeySequence::Undo, this, [this] {
        if (!scanning && !moving && !undo.empty()) {
            auto reversed = undo;
            std::reverse(reversed.begin(), reversed.end());
            for (auto &pair : reversed)
                std::swap(pair.first, pair.second);
            runMoves(reversed, true);
        }
    });
    undoAction->setEnabled(false);
    auto *view = menuBar()->addMenu("视图");
    internal = view->addAction("内置播放器模式");
    internal->setCheckable(true);
    internal->setChecked(settings.value("internal", old.value("builtin_player", false)).toBool());
    connect(internal, &QAction::toggled, this, [this](bool checked) {
        settings.setValue("internal", checked);
        if (!checked)
            showLibrary();
    });
    auto *hover = view->addAction("鼠标悬停时播放预览");
    hover->setCheckable(true);
    hover->setChecked(previewEnabled);
    connect(hover, &QAction::toggled, this, [this](bool checked) {
        settings.setValue("preview", checked);
        previewEnabled = checked;
        if (!checked)
            clearPreview();
    });
    auto *tools = menuBar()->addMenu("工具");
    tools->addAction("打开缓存文件位置", this, [this]{
        QDir().mkpath(cacheDir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(cacheDir));
    });
    tools->addAction("清空缩略图缓存", this, [this]{
        if (scanning || moving || !threads.empty()) {
            report("请等后台任务结束后再清空缓存");
            return;
        }
        const QDir directory(cacheDir);
        QDir thumbs(directory.filePath("thumbs"));
        const QFileInfo thumbInfo(thumbs.path());
        bool cleared = thumbInfo.isSymLink() ? QFile::remove(thumbs.path()) :
            !thumbs.exists() || thumbs.removeRecursively();
        for (const QString &name : QStringList{"catalog-v1.sqlite", "catalog-v1.sqlite-wal", "catalog-v1.sqlite-shm"}) {
            const QString path = directory.filePath(name);
            if (QFile::exists(path))
                cleared = QFile::remove(path) && cleared;
        }
        report(cleared ? "缓存已清空" : "有缓存文件无法删除");
    });
    menuBar()->addMenu("帮助")->addAction("关于", this, [this] {
        QMessageBox::about(this, "VideoSorter", QString("VideoSorter %1\nC++ · Qt 6 · FFmpeg · SQLite").arg(qApp->applicationVersion()));
    });

    const auto filter = [this, search]{
        clearPreview();
        const auto selected = tree->currentItem();
        proxy->filter(search->text(), group->currentIndex(),
                    selected ? selected->data(0, Qt::UserRole).toStringList() : QStringList{});
    };
    auto *searchDelay = new QTimer(this);
    searchDelay->setSingleShot(true);
    searchDelay->setInterval(80);
    connect(search, &QLineEdit::textChanged, searchDelay, qOverload<>(&QTimer::start));
    connect(searchDelay, &QTimer::timeout, this, filter);
    connect(tree, &QTreeWidget::currentItemChanged, this, filter);
    connect(group, &QComboBox::currentIndexChanged, this, [this, filter](int mode) {
        settings.setValue("group", mode);
        rebuildGroups();
        filter();
    });
    const auto sort = [this, order, descending] {
        clearPreview();
        settings.setValue("order", order->currentIndex());
        settings.setValue("descending", descending->isChecked());
        proxy->order(order->currentIndex(), descending->isChecked());
    };
    connect(order, &QComboBox::currentIndexChanged, this, sort);
    connect(descending, &QCheckBox::toggled, this, sort);
    sort();

    connect(openButton, &QPushButton::clicked, this, [this]{ chooseFolder(false); });
    connect(refreshButton, &QPushButton::clicked, this, [this]{ if (!roots.empty()) open(roots); });
    connect(stopButton, &QPushButton::clicked, this, &Window::stop);
    connect(rememberButton, &QPushButton::clicked, this, [this]{ remember(roots); });
    connect(list, &QListView::doubleClicked, this, [this](const QModelIndex &index) {
        if (internal->isChecked()) playIndex(index); else reveal(proxy->at(index).path);
    });
    auto *space = new QShortcut(Qt::Key_Space, list);
    space->setContext(Qt::WidgetWithChildrenShortcut);
    connect(space, &QShortcut::activated, this, [this]{ playIndex(list->currentIndex()); });
    connect(list, &QListView::customContextMenuRequested, this, [this](const QPoint &point) {
        const QModelIndex index = list->indexAt(point);
        if (!index.isValid())
            return;
        const Video video = proxy->at(index);
        QMenu menu;
        menu.addAction("播放视频", this, [this, index]{ playIndex(index); });
        menu.addAction("定位文件", this, [this, video]{ reveal(video.path); });
        menu.addAction("复制完整路径", this, [video]{ QApplication::clipboard()->setText(video.path); });
        menu.addAction("复制文件名", this, [video]{ QApplication::clipboard()->setText(video.name); });
        menu.addAction("移动到…", this, [this, index] {
            if (!list->selectionModel()->isSelected(index))
                list->setCurrentIndex(index);
            moveSelection();
        });
        menu.exec(list->viewport()->mapToGlobal(point));
    });
    connect(list->verticalScrollBar(), &QScrollBar::valueChanged, this, &Window::clearPreview);
    connect(previewTimer, &QTimer::timeout, this, [this] {
        const auto index = list->indexAt(list->viewport()->mapFromGlobal(QCursor::pos()));
        if (!index.isValid() || proxy->at(index).path != previewPath || pages->currentWidget() != library)
            return;
        if (!preview) {
            preview = new QMediaPlayer(this);
            preview->setLoops(QMediaPlayer::Infinite);
            previewSurface = new QVideoWidget(list->viewport());
            previewSurface->setAttribute(Qt::WA_TransparentForMouseEvents);
            preview->setVideoOutput(previewSurface);
            previewProgress = new QProgressBar(list->viewport());
            previewProgress->setAttribute(Qt::WA_TransparentForMouseEvents);
            previewProgress->setTextVisible(false);
            previewProgress->setRange(0, 1000);
            previewProgress->setStyleSheet("QProgressBar{background:#39485c;border:0;} QProgressBar::chunk{background:#52a7ff;}");
            previewProgress->hide();
            connect(preview, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
                const qint64 duration = preview->duration();
                previewProgress->setValue(duration > 0 ? qBound(0, int(position * 1000 / duration), 1000) : 0);
            });
            connect(preview->videoSink(), &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
                if (frame.isValid() && !previewPath.isEmpty()) {
                    previewSurface->show();
                    previewProgress->show();
                }
            });
        }
        const auto card = list->visualRect(index);
        const int width = list->gridSize().width() - 14;
        const int height = width * 9 / 16;
        previewSurface->setGeometry(card.left() + 7, card.top() + 7, width, height);
        previewProgress->setGeometry(card.left() + 7, card.top() + 7 + height, width, 3);
        preview->setSource(QUrl::fromLocalFile(previewPath));
        preview->play();
    });
    restoreGeometry(settings.value("geometry").toByteArray());
    rebuildGroups();
    QTimer::singleShot(1200, this, &Window::startThumbnailMigration);
}

Window::~Window() {
    if (!isFullScreen())
        settings.setValue("geometry", saveGeometry());
    if (cancellation)
        cancellation->store(true);
    thumbnailMigrationCancelled.store(true);
    for (auto *thread : std::as_const(threads))
        thread->wait();
    clearPreview();
    if (player)
        player->release();
}

void Window::open(const QStringList &paths) {
    if (paths.empty() || moving)
        return;
    thumbnailMigrationCancelled.store(true);
    const QStringList requested = paths;
    const bool keepList = requested == roots && model->rowCountFast() > 0;
    const bool includeSubfolders = recursive->isChecked();
    stop();
    showLibrary();
    clearPreview();
    roots = requested;
    if (!keepList) {
        setVideos({});
        rebuildGroups();
    }
    previewPath.clear();
    settings.setValue("last", QFileInfo(roots.first()).isDir() ? roots.first() : QFileInfo(roots.first()).absolutePath());
    dropLabel->setText(roots.size() == 1 ? roots.first() : QString("已打开 %1 个位置").arg(roots.size()));
    scanning = true;
    stopButton->setEnabled(true);
    rememberButton->setEnabled(false);
    progress->show();
    progress->setRange(0, 0);
    report("正在核对目录…");

    const auto token = ++generation;
    cancellation = std::make_shared<Cancellation>(false);
    auto *thread = QThread::create([this, token, paths = requested, includeSubfolders, cancel = cancellation, keepList] {
        auto snapshot = [this, token, keepList](Videos videos) {
            if (keepList)
                return;
            QMetaObject::invokeMethod(this, [this, token, videos = std::move(videos)]() mutable {
                if (generation == token && scanning) {
                    setVideos(std::move(videos));
                    rebuildGroups();
                    report("已显示上次的列表，正在核对变更…");
                }
            }, Qt::QueuedConnection);
        };
        auto update = [this, token](qsizetype done, qsizetype total) {
            QMetaObject::invokeMethod(this, [this, token, done, total] {
                if (generation != token || !scanning)
                    return;
                progress->setRange(0, int(total));
                progress->setValue(std::max(progress->value(), int(done)));
                report(QString("正在识别新增或修改的视频… %1 / %2").arg(progress->value()).arg(total));
            }, Qt::QueuedConnection);
        };
        auto partial = [this, token, keepList](Videos videos) {
            if (keepList)
                return;
            QMetaObject::invokeMethod(this, [this, token, rows = std::move(videos)] {
                if (generation == token && scanning)
                    model->append(rows);
            }, Qt::QueuedConnection);
        };
        auto results = scanLibrary(paths, includeSubfolders, cacheDir, *cancel, snapshot, update, partial);
        QMetaObject::invokeMethod(this, [this, token, results = std::move(results)]() mutable {
            if (generation != token)
                return;
            scanning = false;
            QTimer::singleShot(1200, this, &Window::startThumbnailMigration);
            stopButton->setEnabled(false);
            rememberButton->setEnabled(std::any_of(roots.cbegin(), roots.cend(), [](const QString &path) {
                return QFileInfo(path).isDir();
            }));
            progress->hide();
            if (results.cancelled) {
                rebuildGroups();
                report("已停止刷新");
                return;
            }
            const auto errors = std::count_if(results.videos.cbegin(), results.videos.cend(),
                [](const Video &video){ return !video.error.isEmpty(); });
            setVideos(std::move(results.videos));
            rebuildGroups();
            QString message = QString("共 %1 个视频 · 本次解析 %2 个")
                .arg(model->rowCountFast()).arg(results.decoded);
            if (errors)
                message += QString(" · %1 个无法识别").arg(errors);
            if (!results.warnings.isEmpty())
                message += " · " + results.warnings.join(" · ");
            report(message);
        }, Qt::QueuedConnection);
    });
    thread->setParent(this);
    threads.insert(thread);
    connect(thread, &QThread::finished, this, [this, thread] {
        threads.remove(thread);
        thread->deleteLater();
    });
    thread->start();
}

void Window::setSelfTestMode() {
    previewEnabled = false;
    internal->setChecked(true);
}

void Window::setVideos(Videos videos) {
    const auto &displayed = model->videos;
    if (videos.size() == displayed.size()) {
        QHash<QString, const Video *> byPath;
        byPath.reserve(displayed.size());
        for (const auto &video : displayed)
            byPath.insert(video.path, &video);
        const bool unchanged = std::all_of(videos.cbegin(), videos.cend(), [&byPath](const Video &video) {
            const auto *existing = byPath.value(video.path);
            return existing && *existing == video;
        });
        if (unchanged)
            return;
    }
    clearPreview();
    model->replace(std::move(videos));
}

void Window::rebuildGroups() {
    const QStringList previous = tree->currentItem() ?
        tree->currentItem()->data(0, Qt::UserRole).toStringList() : QStringList{};
    const QSignalBlocker blocker(tree);
    tree->clear();
    auto *all = new QTreeWidgetItem(tree, {QString("全部（%1）").arg(model->rowCountFast())});
    struct Bucket { qsizetype count = 0; QStringList path; double rank = 0; QTreeWidgetItem *item = nullptr; };
    QHash<QString, Bucket> buckets;
    const int mode = group->currentIndex();
    for (const Video &video : std::as_const(model->videos)) {
        const QStringList labels = groupFor(video, mode);
        const double unknown = 1e12;
        const double fps = video.fps > 0 ? video.fps : unknown;
        const double duration = video.duration > 0 ? video.duration : unknown;
        const double resolution = video.width > 0 && video.height > 0 ? std::min(video.width, video.height) : unknown;
        const double audio = video.audio ? 5 - video.audio : unknown;
        QVector<double> ranks;
        switch (mode) {
        case 1: ranks = {fps}; break;
        case 2: ranks = {resolution}; break;
        case 3: ranks = {resolution, fps}; break;
        case 4: ranks = {resolution, duration}; break;
        case 5: ranks = {duration, fps}; break;
        case 6: ranks = {resolution, fps, duration}; break;
        case 7: ranks = {audio}; break;
        case 8: ranks = {audio, duration}; break;
        case 9: ranks = {audio, resolution}; break;
        case 10: ranks = {video.modified.isValid() ? -double(video.modified.date().toJulianDay()) : unknown}; break;
        default: ranks = {duration}; break;
        }
        QStringList crumbs;
        for (qsizetype i = 0; i < labels.size(); ++i) {
            crumbs.append(labels[i]);
            auto &bucket = buckets[crumbs.join(QChar::Null)];
            if (bucket.count == 0) {
                bucket.path = crumbs;
                bucket.rank = ranks[i];
            }
            ++bucket.count;
        }
    }
    QStringList ordered = buckets.keys();
    std::sort(ordered.begin(), ordered.end(), [&buckets](const QString &a, const QString &b) {
        const Bucket &x = buckets[a];
        const Bucket &y = buckets[b];
        return std::tuple{x.path.size(), x.rank, a} < std::tuple{y.path.size(), y.rank, b};
    });
    auto *selection = all;
    for (const auto &key : ordered) {
        auto &bucket = buckets[key];
        auto *parent = bucket.path.size() == 1 ? all : buckets[bucket.path.sliced(0, bucket.path.size() - 1)
            .join(QChar::Null)].item;
        bucket.item = new QTreeWidgetItem(parent, {QString("%1（%2）").arg(bucket.path.last()).arg(bucket.count)});
        bucket.item->setData(0, Qt::UserRole, bucket.path);
        if (previous == bucket.path)
            selection = bucket.item;
    }
    all->setExpanded(true);
    for (auto *ancestor = selection->parent(); ancestor; ancestor = ancestor->parent())
        ancestor->setExpanded(true);
    tree->setCurrentItem(selection);
    if (selection == all && !previous.isEmpty()) {
        const auto *search = library->findChild<QLineEdit *>();
        proxy->filter(search ? search->text() : QString{}, mode, {});
    }
}

void Window::rebuildCatalogMenu() {
    catalog->clear();
    for (const auto &path : std::as_const(saved))
        catalog->addAction(menuPath(path), this, [this, path]{ open({path}); });
    if (saved.empty())
        catalog->addAction("暂无已记住的目录")->setEnabled(false);
    catalog->addSeparator();
    catalog->addAction("添加目录…", this, [this]{ chooseFolder(true); });
    catalog->addAction("刷新全部目录", this, [this]{ open(saved); })->setEnabled(!saved.empty());
    auto *forget = catalog->addMenu("忘记目录");
    forget->setEnabled(!saved.empty());
    for (const auto &path : std::as_const(saved))
        forget->addAction(menuPath(path), this, [this, path] {
            saved.removeAll(path);
            settings.setValue("catalogs", saved);
        });
}

void Window::remember(const QStringList &paths) {
    QSet<QString> known;
    for (const auto &path : std::as_const(saved))
        known.insert(pathKey(path));
    int added = 0;
    for (const auto &path : paths) {
        const QFileInfo entry(path);
        if (!entry.isDir() || known.contains(pathKey(path)))
            continue;
        saved.append(entry.absoluteFilePath());
        known.insert(pathKey(path));
        ++added;
    }
    settings.setValue("catalogs", saved);
    report(added ? QString("已记住 %1 个目录").arg(added) : "目录已记住或不可用");
}

void Window::chooseFolder(bool rememberFolder) {
    if (moving)
        return;
    const QString path = folderDialog("选择视频文件夹");
    if (path.isEmpty())
        return;
    if (rememberFolder)
        remember({path});
    open({path});
}

QString Window::folderDialog(const QString &title) const {
    return QFileDialog::getExistingDirectory(const_cast<Window *>(this), title,
                                               settings.value("last", QDir::homePath()).toString());
}

QStringList Window::selectedPaths() const {
    auto indexes = list->selectionModel()->selectedIndexes();
    std::sort(indexes.begin(), indexes.end(), [](const QModelIndex &a, const QModelIndex &b){ return a.row() < b.row(); });
    QStringList paths;
    for (const auto &index : indexes)
        paths.append(proxy->at(index).path);
    return paths;
}

void Window::playIndex(const QModelIndex &index) {
    if (!index.isValid() || moving)
        return;
    clearPreview();
    const QString path = proxy->at(index).path;
    if (!internal->isChecked()) {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            report("无法打开文件");
        return;
    }
    if (!player) {
        player = new Player;
        player->setObjectName("nativePlayer");
        pages->addWidget(player);
        connect(player, &Player::returnRequested, this, &Window::showLibrary);
        connect(player, &Player::fullscreenRequested, this, &Window::toggleFullscreen);
        connect(player, &Player::escapeRequested, this, [this] { if (isFullScreen()) toggleFullscreen(); else showLibrary(); });
    }
    auto queue = selectedPaths();
    if (queue.size() < 2 || !queue.contains(path)) {
        queue.clear();
        queue.reserve(proxy->rowCount());
        for (int row = 0; row < proxy->rowCount(); ++row)
            queue.append(proxy->at(proxy->index(row, 0)).path);
    }
    pages->setCurrentWidget(player);
    player->open(queue, int(queue.indexOf(path)));
}

void Window::showLibrary() {
    if (!player || pages->currentWidget() != player)
        return;
    if (isFullScreen())
        toggleFullscreen();
    player->release();
    pages->setCurrentWidget(library);
    list->setFocus();
}

void Window::toggleFullscreen() {
    setWindowState(windowState() ^ Qt::WindowFullScreen);
    menuBar()->setVisible(!isFullScreen());
    statusBar()->setVisible(!isFullScreen());
    if (player)
        player->setFullscreen(isFullScreen());
}

void Window::clearPreview() {
    if (previewTimer)
        previewTimer->stop();
    previewPath.clear();
    if (previewSurface) {
        previewSurface->hide();
        previewProgress->hide();
    }
    if (preview) {
        preview->stop();
        preview->setSource({});
    }
}

void Window::schedulePreview(const QModelIndex &index) {
    if (!index.isValid() || !previewEnabled || moving) {
        clearPreview();
        return;
    }
    const QString path = proxy->at(index).path;
    if (path == previewPath)
        return;
    clearPreview();
    previewPath = path;
    previewTimer->start();
}

bool Window::eventFilter(QObject *object, QEvent *event) {
    if (list && object == list->viewport()) {
        if (event->type() == QEvent::Leave)
            clearPreview();
        else if (event->type() == QEvent::MouseMove) {
            const auto point = static_cast<QMouseEvent *>(event)->position().toPoint();
            const auto index = list->indexAt(point);
            const int width = list->gridSize().width() - 14;
            const auto card = list->visualRect(index);
            if (QRect(card.left() + 7, card.top() + 7, width, width * 9 / 16).contains(point))
                schedulePreview(index);
            else
                clearPreview();
        }
    }
    return QMainWindow::eventFilter(object, event);
}

void Window::dragEnterEvent(QDragEnterEvent *event) {
    if (!moving && event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void Window::dropEvent(QDropEvent *event) {
    QStringList paths;
    for (const auto &url : event->mimeData()->urls())
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    if (!paths.isEmpty() && !moving) {
        event->acceptProposedAction();
        open(paths);
    }
}

void Window::reveal(const QString &path) {
#ifdef Q_OS_WIN
    QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(path)});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

void Window::moveSelection(const QString &destination) {
    if (scanning || moving) {
        report("请先结束当前后台任务");
        return;
    }
    const auto sources = selectedPaths();
    if (sources.empty())
        return;
    const QString dir = destination.isEmpty() ? folderDialog("选择移动目标") : destination;
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
        return;
    QList<QPair<QString, QString>> plan;
    QSet<QString> claimed;
    enum Collision { Ask, Rename, Skip };
    Collision choice = Ask;
    for (const auto &source : sources) {
        const QFileInfo info(source);
        QString target = QDir(dir).filePath(info.fileName());
        if (pathKey(source) == pathKey(target))
            continue;
        const auto occupied = [&claimed](const QString &path) {
            return claimed.contains(pathKey(path)) || QFileInfo::exists(path) || QFileInfo(path).isSymLink();
        };
        if (occupied(target)) {
            if (choice == Ask) {
                QMessageBox question(QMessageBox::Question, "文件重名", "目标文件夹里已有同名文件。", QMessageBox::NoButton, this);
                auto *rename = question.addButton("自动改名", QMessageBox::AcceptRole);
                auto *skip = question.addButton("跳过重名", QMessageBox::ActionRole);
                question.addButton("取消", QMessageBox::RejectRole);
                question.exec();
                if (question.clickedButton() != rename && question.clickedButton() != skip)
                    return;
                choice = question.clickedButton() == rename ? Rename : Skip;
            }
            if (choice == Skip)
                continue;
            int serial = 1;
            do {
                target = QDir(dir).filePath(QString("%1 (%2).%3").arg(info.completeBaseName())
                    .arg(serial++).arg(info.suffix()));
            } while (occupied(target));
        }
        claimed.insert(pathKey(target));
        plan.append({source, target});
    }
    if (plan.empty())
        return;
    recent.removeAll(dir);
    recent.prepend(dir);
    while (recent.size() > 10)
        recent.removeLast();
    settings.setValue("recent", recent);
    runMoves(plan, false);
}

void Window::runMoves(QList<QPair<QString, QString>> plan, bool undoing) {
    clearPreview();
    showLibrary();
    thumbnailMigrationCancelled.store(true);
    moving = true;
    stopButton->setEnabled(true);
    progress->setRange(0, int(plan.size()));
    progress->setValue(0);
    progress->show();
    report(undoing ? "正在撤销移动…" : "正在移动视频…");
    cancellation = std::make_shared<Cancellation>(false);
    auto *thread = QThread::create([this, plan = std::move(plan), undoing, cancel = cancellation] {
        QList<QPair<QString, QString>> completed;
        QStringList failures;
        int count = 0;
        for (const auto &pair : plan) {
            if (*cancel)
                break;
            if (moveFile(pair.first, pair.second, *cancel))
                completed.append(pair);
            else if (!*cancel)
                failures.append(pair.first + " → " + pair.second);
            QMetaObject::invokeMethod(this, [this, count = ++count]{ progress->setValue(count); }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(this, [this, completed = std::move(completed), failures, undoing, cancel] {
            moving = false;
            QTimer::singleShot(1200, this, &Window::startThumbnailMigration);
            stopButton->setEnabled(false);
            progress->hide();
            if (undoing) {
                for (const auto &pair : completed)
                    undo.removeAll({pair.second, pair.first});
            } else
                undo = completed;
            undoAction->setEnabled(!undo.empty());
            if (!failures.empty()) {
                QMessageBox box(QMessageBox::Warning, "移动结果", QString("%1 个文件无法移动").arg(failures.size()),
                                QMessageBox::Ok, this);
                box.setDetailedText(failures.join('\n'));
                box.exec();
            }
            if (!completed.empty())
                open(roots);
            else
                report(*cancel ? "已停止移动" : "没有文件被移动");
        }, Qt::QueuedConnection);
    });
    thread->setParent(this);
    threads.insert(thread);
    connect(thread, &QThread::finished, this, [this, thread]{ threads.remove(thread); thread->deleteLater(); });
    thread->start();
}

void Window::startThumbnailMigration() {
    if (scanning || moving || thumbnailMigration || !thumbnailMigrationNeeded(cacheDir))
        return;
    thumbnailMigrationCancelled.store(false);
    auto *thread = QThread::create([this] {
        migrateThumbnails(cacheDir, thumbnailMigrationCancelled);
    });
    thumbnailMigration = thread;
    thread->setParent(this);
    threads.insert(thread);
    connect(thread, &QThread::finished, this, [this, thread] {
        threads.remove(thread);
        thread->deleteLater();
        thumbnailMigration = nullptr;
        if (thumbnailMigrationCancelled && !scanning && !moving)
            QTimer::singleShot(1200, this, &Window::startThumbnailMigration);
    });
    thread->start(QThread::LowPriority);
}

void Window::stop() {
    if (cancellation)
        cancellation->store(true);
}

void Window::report(const QString &text) {
    statusBar()->showMessage(text);
}
