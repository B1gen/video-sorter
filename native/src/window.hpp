#pragma once

#include "library.hpp"

#include <QMainWindow>
#include <QSettings>
#include <QSet>
#include <memory>

class QAction;
class QComboBox;
class QProgressBar;
class QPushButton;
class QTreeWidget;
class QListView;
class QMenu;
class QStackedWidget;
class QThread;
class QLabel;
class QMediaPlayer;
class QVideoWidget;
class QTimer;
class Player;
class VideoModel;
class VideoProxy;

class Window final : public QMainWindow {
    Q_OBJECT
public:
    explicit Window(QString cacheDir);
    ~Window() override;
    void open(const QStringList &paths);
    void setSelfTestMode();
protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;
private:
    void rebuildCatalogMenu();
    void remember(const QStringList &paths);
    void chooseFolder(bool rememberFolder);
    void setVideos(Videos videos);
    void rebuildGroups();
    void playIndex(const QModelIndex &index);
    void showLibrary();
    void toggleFullscreen();
    void schedulePreview(const QModelIndex &index);
    void clearPreview();
    void moveSelection(const QString &destination = {});
    void startThumbnailMigration();
    void runMoves(QList<QPair<QString,QString>> plan, bool undoing);
    void reveal(const QString &path);
    void stop();
    QStringList selectedPaths() const;
    QString folderDialog(const QString &title) const;
    void report(const QString &text);

    QString cacheDir;
    QSettings settings;
    QStringList roots;
    QStringList saved;
    QStringList recent;
    QList<QPair<QString,QString>> undo;
    quint64 generation = 0;
    std::shared_ptr<Cancellation> cancellation;
    QSet<QThread *> threads;
    bool scanning = false;
    bool moving = false;
    Cancellation thumbnailMigrationCancelled{false};
    QThread *thumbnailMigration = nullptr;
    bool previewEnabled = true;
    QStackedWidget *pages;
    QWidget *library;
    Player *player = nullptr;
    QListView *list = nullptr;
    QTreeWidget *tree;
    VideoModel *model;
    VideoProxy *proxy;
    QComboBox *group;
    QAction *recursive;
    QAction *internal;
    QAction *undoAction;
    QMenu *catalog;
    QProgressBar *progress;
    QLabel *dropLabel;
    QPushButton *stopButton;
    QPushButton *rememberButton;
    QTimer *previewTimer = nullptr;
    QMediaPlayer *preview = nullptr;
    QVideoWidget *previewSurface = nullptr;
    QProgressBar *previewProgress = nullptr;
    QString previewPath;
};
