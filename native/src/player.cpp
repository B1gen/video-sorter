#include "player.hpp"
#include "library.hpp"

#include <QAudioOutput>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMediaPlayer>
#include <QMediaMetaData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVideoWidget>
#include <QApplication>

#include <algorithm>
#include <limits>
#include <utility>

namespace {
class Surface final : public QVideoWidget {
public:
    using UndoClick = std::function<void()>;

    Surface(std::function<UndoClick()> single, std::function<void()> twice)
        : singleClick(std::move(single)), doubleClick(std::move(twice)) {
        setFocusPolicy(Qt::StrongFocus);
        setStyleSheet("background: black");
    }
    void reset() { undoClick = {}; doubleRelease = false; }
protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            doubleRelease = false;
            event->accept();
        } else
            QVideoWidget::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            const bool single = !std::exchange(doubleRelease, false) &&
                rect().contains(event->position().toPoint());
            event->accept();
            if (single) {
                clickAge.start();
                undoClick = singleClick();
            }
        } else
            QVideoWidget::mouseReleaseEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            doubleRelease = true;
            event->accept();
            // A double-click starts with an ordinary click. Undo just that
            // click before switching fullscreen, without delaying single clicks.
            auto restore = std::exchange(undoClick, {});
            if (restore && clickAge.elapsed() <= QApplication::doubleClickInterval())
                restore();
            doubleClick();
        } else
            QVideoWidget::mouseDoubleClickEvent(event);
    }
private:
    QElapsedTimer clickAge;
    UndoClick undoClick;
    bool doubleRelease = false;
    std::function<UndoClick()> singleClick;
    std::function<void()> doubleClick;
};

void buttonIcon(QToolButton *button, const QIcon &icon, const QString &name) {
    button->setIcon(icon);
    button->setAccessibleName(name);
    button->setToolTip(name);
}

enum class ControlGlyph { Playlist, Fullscreen };

QIcon controlIcon(ControlGlyph glyph, bool active) {
    QPixmap symbol(44, 44);
    symbol.setDevicePixelRatio(2);
    symbol.fill(Qt::transparent);
    QPainter painter(&symbol);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#f1f5ff"), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (glyph == ControlGlyph::Playlist) {
        for (const int y : {5, 11, 17})
            painter.drawLine(QPointF(3, y), QPointF(11, y));
        const qreal arm = active ? 15 : 19;
        const qreal tip = active ? 19 : 15;
        const QPointF arrow[] = {{arm, 6.5}, {tip, 11}, {arm, 15.5}};
        painter.drawPolyline(arrow, 3);
    } else {
        const int distance = active ? 3 : 7;
        const int direction = active ? 1 : -1;
        for (const int x : {-1, 1})
            for (const int y : {-1, 1}) {
                const QPointF corner(11 + x * distance, 11 + y * distance);
                const QPointF edges[] = {
                    corner + QPointF(0, y * direction * 4), corner,
                    corner + QPointF(x * direction * 4, 0)
                };
                painter.drawPolyline(edges, 3);
            }
    }
    painter.end();
    return QIcon(symbol);
}

void buttonIcon(QToolButton *button, QStyle::StandardPixmap icon, const QString &name) {
    const auto source = button->style()->standardIcon(icon);
    QIcon result;
    for (const QSize size : {QSize(22, 22), QSize(44, 44)}) {
        for (const auto mode : {QIcon::Normal, QIcon::Disabled}) {
            QPixmap symbol = source.pixmap(size, mode);
            if (symbol.isNull())
                continue;
            QPainter painter(&symbol);
            painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            painter.fillRect(symbol.rect(), mode == QIcon::Disabled ? QColor("#8d9bb0") : Qt::white);
            painter.end();
            result.addPixmap(symbol, mode);
        }
    }
    buttonIcon(button, result, name);
}
}

Player::Player(QWidget *parent) : QWidget(parent), media(new QMediaPlayer(this)),
    audio(new QAudioOutput(this)), surface(new Surface([this]() -> Surface::UndoClick {
        const auto before = media->playbackState();
        const auto source = media->source();
        const auto position = media->position();
        if (source.isEmpty())
            return {};
        togglePlay();
        const auto after = media->playbackState();
        return [this, before, after, source, position] {
            if (media->source() != source || media->playbackState() != after || before == after)
                return;
            switch (before) {
            case QMediaPlayer::PlayingState:
                media->play();
                break;
            case QMediaPlayer::PausedState:
                media->pause();
                if (media->isSeekable() && media->position() != position)
                    media->setPosition(position);
                break;
            case QMediaPlayer::StoppedState:
                media->stop();
                break;
            }
        };
    }, [this]{ emit fullscreenRequested(); })),
    queue(new QListWidget), title(new QLabel), error(new QLabel), clock(new QLabel("0:00 / --:--")),
    slider(new QSlider(Qt::Horizontal)), tracks(new QComboBox), captions(new QComboBox),
    repeat(new QCheckBox("循环列表")), scrub(new QTimer(this)) {
    media->setAudioOutput(audio);
    media->setVideoOutput(surface);
    audio->setVolume(.7);
    queue->setMaximumWidth(300);
    queue->setAccessibleName("播放列表");
    title->setTextFormat(Qt::PlainText);
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    slider->setAccessibleName("播放进度");
    slider->setEnabled(false);
    slider->setRange(0, 0);
    scrub->setSingleShot(true);
    scrub->setInterval(45);

    auto tool = [this](const auto &icon, const QString &name, auto action) {
        auto *button = new QToolButton;
        button->setIconSize({22,22});
        button->setMinimumSize(40, 34);
        buttonIcon(button, icon, name);
        connect(button, &QToolButton::clicked, this, action);
        return button;
    };
    previous = tool(QStyle::SP_MediaSkipBackward, "上一个", [this]{ step(-1); });
    next = tool(QStyle::SP_MediaSkipForward, "下一个", [this]{ step(1); });
    play = tool(QStyle::SP_MediaPlay, "播放", [this]{ togglePlay(); });
    fullscreen = tool(controlIcon(ControlGlyph::Fullscreen, false), "全屏", [this]{ emit fullscreenRequested(); });
    mute = tool(QStyle::SP_MediaVolume, "静音", [this](bool checked) {
        audio->setMuted(checked);
        buttonIcon(mute, checked ? QStyle::SP_MediaVolumeMuted : QStyle::SP_MediaVolume,
                   checked ? "取消静音" : "静音");
    });
    mute->setCheckable(true);
    auto *queueButton = tool(controlIcon(ControlGlyph::Playlist, true), "收起播放列表", [this](bool visible) {
        queue->setVisible(visible);
    });
    queueButton->setCheckable(true);
    queueButton->setChecked(true);
    connect(queueButton, &QToolButton::toggled, this, [queueButton](bool visible) {
        buttonIcon(queueButton, controlIcon(ControlGlyph::Playlist, visible),
                   visible ? "收起播放列表" : "展开播放列表");
    });
    auto *back = new QPushButton("返回列表");
    connect(back, &QPushButton::clicked, this, &Player::returnRequested);
    auto *volume = new QSlider(Qt::Horizontal);
    volume->setRange(0, 100);
    volume->setValue(70);
    volume->setMaximumWidth(100);
    volume->setAccessibleName("音量");
    connect(volume, &QSlider::valueChanged, audio, [this](int value){ audio->setVolume(value / 100.f); });
    auto *speed = new QComboBox;
    speed->setAccessibleName("播放速度");
    for (double rate : {.5, .75, 1., 1.25, 1.5, 2.})
        speed->addItem(QString::number(rate) + "×", rate);
    speed->setCurrentIndex(2);
    connect(speed, &QComboBox::currentIndexChanged, media, [this, speed]{ media->setPlaybackRate(speed->currentData().toDouble()); });
    tracks->setAccessibleName("音轨");
    captions->setAccessibleName("字幕");
    connect(tracks, &QComboBox::activated, this, [this](int index){ media->setActiveAudioTrack(tracks->itemData(index).toInt()); });
    connect(captions, &QComboBox::activated, this, [this](int index){ media->setActiveSubtitleTrack(captions->itemData(index).toInt()); });
    updateTracks();

    auto *layout = new QVBoxLayout(this);
    auto *header = new QHBoxLayout;
    header->addWidget(back);
    header->addWidget(title, 1);
    header->addWidget(queueButton);
    layout->addLayout(header);
    auto *stage = new QHBoxLayout;
    stage->addWidget(surface, 1);
    stage->addWidget(queue);
    layout->addLayout(stage, 1);
    layout->addWidget(error);
    auto *timeline = new QHBoxLayout;
    timeline->addWidget(slider, 1);
    timeline->addWidget(clock);
    layout->addLayout(timeline);
    auto *controls = new QHBoxLayout;
    for (auto *widget : std::initializer_list<QWidget *>{previous, play, next, mute, volume, speed, tracks, captions, repeat})
        controls->addWidget(widget);
    controls->addStretch();
    controls->addWidget(fullscreen);
    layout->addLayout(controls);

    connect(queue, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || row >= paths.size())
            return;
        static_cast<Surface *>(surface)->reset();
        scrub->stop();
        pending = -1;
        resume = false;
        title->setText(QFileInfo(paths[row]).fileName());
        error->hide();
        previous->setEnabled(row > 0);
        next->setEnabled(row + 1 < paths.size());
        media->setSource(QUrl::fromLocalFile(paths[row]));
        media->play();
    });
    connect(media, &QMediaPlayer::durationChanged, this, [this](qint64 duration) {
        const QSignalBlocker guard(slider);
        slider->setMaximum(int(std::min<qint64>(duration, std::numeric_limits<int>::max())));
        showTime(media->position());
    });
    connect(media, &QMediaPlayer::seekableChanged, slider, &QSlider::setEnabled);
    connect(media, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
        if (!slider->isSliderDown()) {
            const QSignalBlocker guard(slider);
            slider->setValue(int(std::min<qint64>(position, slider->maximum())));
            showTime(position);
        }
    });
    connect(media, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
        const bool playing = state == QMediaPlayer::PlayingState;
        buttonIcon(play, playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay, playing ? "暂停" : "播放");
    });
    connect(media, &QMediaPlayer::tracksChanged, this, &Player::updateTracks);
    connect(media, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
        if (status != QMediaPlayer::EndOfMedia || slider->isSliderDown())
            return;
        if (next->isEnabled())
            step(1);
        else if (repeat->isChecked() && !paths.empty()) {
            if (paths.size() == 1) {
                media->setPosition(0);
                media->play();
            } else
                queue->setCurrentRow(0);
        }
    });
    connect(media, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &text) {
        error->setText("无法播放此视频。 " + text);
        error->show();
    });
    connect(slider, &QSlider::sliderPressed, this, [this] {
        resume = media->playbackState() == QMediaPlayer::PlayingState;
        if (resume)
            media->pause();
    });
    connect(slider, &QSlider::sliderMoved, this, [this](int position) {
        showTime(position);
        pending = position;
        if (!scrub->isActive())
            flushSeek();
    });
    connect(scrub, &QTimer::timeout, this, &Player::flushSeek);
    connect(slider, &QSlider::sliderReleased, this, [this] {
        scrub->stop();
        pending = -1;
        const qint64 target = resume ? slider->sliderPosition() :
            std::clamp<qint64>(slider->sliderPosition(), 0, std::max<qint64>(0, media->duration() - 1));
        if (media->isSeekable() && media->position() != target)
            media->setPosition(target);
        if (resume)
            media->play();
        resume = false;
    });
    connect(slider, &QSlider::valueChanged, this, [this](int position) {
        if (!slider->isSliderDown() && media->isSeekable())
            media->setPosition(position);
    });

    auto shortcut = [this](const QKeySequence &sequence, auto callback) {
        auto *key = new QShortcut(sequence, this);
        key->setContext(Qt::WidgetWithChildrenShortcut);
        connect(key, &QShortcut::activated, this, callback);
    };
    shortcut(Qt::Key_Space, [this]{ togglePlay(); });
    shortcut(Qt::Key_Left, [this]{ seekRelative(-5000); });
    shortcut(Qt::Key_Right, [this]{ seekRelative(5000); });
    shortcut(Qt::Key_M, [this]{ mute->toggle(); });
    shortcut(Qt::Key_F, [this]{ emit fullscreenRequested(); });
    shortcut(Qt::Key_Escape, [this]{ emit escapeRequested(); });
}

void Player::open(const QStringList &files, int row) {
    if (row < 0 || row >= files.size())
        return;
    paths = files;
    queue->clear();
    for (const QString &path : paths) {
        auto *entry = new QListWidgetItem(QFileInfo(path).fileName(), queue);
        entry->setToolTip(path);
    }
    queue->setCurrentRow(row);
    surface->setFocus();
}

void Player::release() {
    static_cast<Surface *>(surface)->reset();
    scrub->stop();
    pending = -1;
    resume = false;
    media->stop();
    media->setSource({});
}

void Player::setFullscreen(bool enabled) {
    buttonIcon(fullscreen, controlIcon(ControlGlyph::Fullscreen, enabled),
               enabled ? "退出全屏" : "全屏");
}

void Player::togglePlay() {
    if (media->playbackState() == QMediaPlayer::PlayingState)
        media->pause();
    else
        media->play();
}

void Player::seekRelative(qint64 milliseconds) {
    if (media->isSeekable())
        media->setPosition(std::clamp(media->position() + milliseconds, qint64(0), media->duration()));
}

void Player::showTime(qint64 position) {
    clock->setText(formatTime(position / 1000.) + " / " +
                   formatTime(media->duration() ? media->duration() / 1000. : -1));
}

void Player::updateTracks() {
    auto populate = [](QComboBox *combo, const QList<QMediaMetaData> &items, int active, bool subtitle) {
        combo->clear();
        const QString label = subtitle ? "字幕" : "音轨";
        if (subtitle || items.empty())
            combo->addItem(label + "：关闭", -1);
        for (int i = 0; i < items.size(); ++i) {
            QString description = items[i].stringValue(QMediaMetaData::Language);
            if (description.isEmpty())
                description = items[i].stringValue(QMediaMetaData::Title);
            combo->addItem(QString("%1 %2 %3").arg(label).arg(i + 1).arg(description).trimmed(), i);
        }
        combo->setCurrentIndex(std::max(0, combo->findData(active)));
        combo->setEnabled(!items.empty());
    };
    populate(tracks, media->audioTracks(), media->activeAudioTrack(), false);
    populate(captions, media->subtitleTracks(), media->activeSubtitleTrack(), true);
}

void Player::flushSeek() {
    if (pending < 0)
        return;
    const qint64 target = std::exchange(pending, -1);
    if (media->isSeekable())
        media->setPosition(std::min(target, std::max<qint64>(0, media->duration() - 1)));
    scrub->start();
}

void Player::step(int by) {
    const int row = queue->currentRow() + by;
    if (row >= 0 && row < paths.size())
        queue->setCurrentRow(row);
}
