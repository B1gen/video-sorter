#pragma once

#include <QStringList>
#include <QWidget>

class QAudioOutput;
class QMediaPlayer;
class QLabel;
class QListWidget;
class QSlider;
class QTimer;
class QHBoxLayout;
class QVariantAnimation;
class QToolButton;
class QVideoWidget;
class QComboBox;
class QCheckBox;

class Player final : public QWidget {
    Q_OBJECT
public:
    explicit Player(QWidget *parent = nullptr);
    void open(const QStringList &paths, int row);
    void release();
    void setFullscreen(bool enabled);
signals:
    void returnRequested();
    void fullscreenRequested();
    void escapeRequested();
private:
    bool eventFilter(QObject *object, QEvent *event) override;
    void positionOverlays();
    void showControls();
    void togglePlay();
    void seekRelative(qint64 milliseconds);
    void showTime(qint64 position);
    void updateTracks();
    void flushSeek();
    void step(int by);
    QMediaPlayer *media;
    QAudioOutput *audio;
    QVideoWidget *surface;
    QListWidget *queue;
    QLabel *title;
    QLabel *error;
    QLabel *clock;
    QSlider *slider;
    QToolButton *play;
    QToolButton *previous;
    QToolButton *next;
    QToolButton *fullscreen;
    QToolButton *mute;
    QComboBox *tracks;
    QComboBox *captions;
    QCheckBox *repeat;
    QHBoxLayout *stage;
    QWidget *topBar;
    QWidget *bottomBar;
    QToolButton *queueButton;
    QTimer *idle;
    QVariantAnimation *fade;
    bool fullscreenMode = false;
    QTimer *scrub;
    QStringList paths;
    qint64 pending = -1;
    bool resume = false;
};
