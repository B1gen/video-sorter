#include "player.hpp"
#include "library.hpp"

#include <QApplication>
#include <QVariantAnimation>
#include <QAudioOutput>
#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMediaPlayer>
#include <QMediaMetaData>
#include <QMouseEvent>
#include <QPainter>
#include <QProxyStyle>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVideoWidget>

#include <algorithm>
#include <limits>
#include <utility>

namespace {
class TimelineStyle final : public QProxyStyle {
public:
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *data) const override {
        const int buttons = QProxyStyle::styleHint(hint, option, widget, data);
        return hint == SH_Slider_AbsoluteSetButtons ? buttons | Qt::LeftButton : buttons;
    }
};

class Surface final : public QVideoWidget {
public:
    explicit Surface(std::function<void()> fullscreen)
        : toggleFullscreen(std::move(fullscreen)) {
        setFocusPolicy(Qt::StrongFocus);
        setStyleSheet("background: black");
    }
protected:
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            event->accept();
            toggleFullscreen();
        } else {
            QVideoWidget::mouseDoubleClickEvent(event);
        }
    }
private:
    std::function<void()> toggleFullscreen;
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
    audio(new QAudioOutput(this)), surface(new Surface([this]{ emit fullscreenRequested(); })),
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
    auto *timelineStyle = new TimelineStyle;
    timelineStyle->setParent(slider);
    slider->setStyle(timelineStyle);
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
    queueButton = tool(controlIcon(ControlGlyph::Playlist, true), "收起播放列表", [this](bool visible) {
        queue->setVisible(visible);
    });
    queueButton->setCheckable(true);
    queueButton->setChecked(true);
    connect(queueButton, &QToolButton::toggled, this, [this](bool visible) {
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
    topBar = new QWidget;
    auto *header = new QHBoxLayout(topBar);
    header->setContentsMargins(0, 0, 0, 0);
    header->addWidget(back);
    header->addWidget(title, 1);
    header->addWidget(queueButton);
    layout->addWidget(topBar);
    stage = new QHBoxLayout;
    stage->addWidget(surface, 1);
    stage->addWidget(queue);
    layout->addLayout(stage, 1);
    bottomBar = new QWidget;
    auto *footer = new QVBoxLayout(bottomBar);
    footer->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(bottomBar);
    footer->addWidget(error);
    auto *timeline = new QHBoxLayout;
    timeline->addWidget(slider, 1);
    timeline->addWidget(clock);
    footer->addLayout(timeline);
    auto *controls = new QHBoxLayout;
    for (auto *widget : std::initializer_list<QWidget *>{previous, play, next, mute, volume, speed, tracks, captions, repeat})
        controls->addWidget(widget);
    controls->addStretch();
    controls->addWidget(fullscreen);
    footer->addLayout(controls);

    idle = new QTimer(this);
    idle->setSingleShot(true);
    idle->setInterval(2000);
    fade = new QVariantAnimation(this);
    fade->setDuration(850);
    fade->setEasingCurve(QEasingCurve::InOutSine);
    fade->setStartValue(1.0);
    fade->setEndValue(0.0);
    connect(fade, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        topBar->setWindowOpacity(value.toReal());
        bottomBar->setWindowOpacity(value.toReal());
        queue->setWindowOpacity(value.toReal());
    });
    connect(idle, &QTimer::timeout, this, [this] {
        if (QApplication::mouseButtons() || QApplication::activePopupWidget() || slider->isSliderDown()) {
            idle->start();
            return;
        }
        fade->setDirection(QAbstractAnimation::Forward);
        fade->start();
    });
    connect(fade, &QVariantAnimation::finished, this, [this] {
        if (fade->direction() == QAbstractAnimation::Backward)
            return;
        surface->setFocus();
        topBar->hide();
        bottomBar->hide();
        queue->hide();
        surface->setCursor(Qt::BlankCursor);
    });
    setMouseTracking(true);
    for (auto *widget : findChildren<QWidget *>())
        widget->setMouseTracking(true);

    connect(queue, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || row >= paths.size())
            return;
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
        if (fullscreenMode)
            showControls();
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
    scrub->stop();
    pending = -1;
    resume = false;
    media->stop();
    media->setSource({});
}

void Player::setFullscreen(bool enabled) {
    if (enabled == fullscreenMode)
        return;
    idle->stop();
    fade->stop();
    fade->setCurrentTime(0);
    fullscreenMode = enabled;
    auto *column = static_cast<QVBoxLayout *>(layout());
    if (enabled) {
        // QVideoWidget renders into a native child window. Owned tool windows
        // can composite above it without changing the video layout.
        column->removeWidget(topBar);
        column->removeWidget(bottomBar);
        stage->removeWidget(queue);
        column->setContentsMargins(0, 0, 0, 0);
        for (QWidget *panel : {topBar, bottomBar, static_cast<QWidget *>(queue)}) {
            panel->setParent(this, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                                   Qt::NoDropShadowWindowHint);
            panel->setAttribute(Qt::WA_ShowWithoutActivating);
        }
        topBar->layout()->setContentsMargins(12, 8, 12, 8);
        bottomBar->layout()->setContentsMargins(12, 8, 12, 8);
        positionOverlays();
        qApp->installEventFilter(this);
    } else {
        qApp->removeEventFilter(this);
        for (QWidget *panel : {topBar, bottomBar, static_cast<QWidget *>(queue)}) {
            panel->setWindowOpacity(1);
            panel->setParent(this, Qt::Widget);
            panel->setAttribute(Qt::WA_ShowWithoutActivating, false);
        }
        topBar->layout()->setContentsMargins(0, 0, 0, 0);
        bottomBar->layout()->setContentsMargins(0, 0, 0, 0);
        column->unsetContentsMargins();
        column->insertWidget(0, topBar);
        column->addWidget(bottomBar);
        stage->addWidget(queue);
    }
    column->activate();
    surface->unsetCursor();
    topBar->show();
    bottomBar->show();
    queue->setVisible(queueButton->isChecked());
    surface->setFocus();
    showControls();
    buttonIcon(fullscreen, controlIcon(ControlGlyph::Fullscreen, enabled),
               enabled ? "退出全屏" : "全屏");
}

void Player::positionOverlays() {
    const QPoint origin = mapToGlobal(QPoint());
    const int headerHeight = topBar->sizeHint().height();
    const int footerHeight = bottomBar->sizeHint().height();
    const int queueWidth = qMin(queue->maximumWidth(), width() / 3);
    topBar->setGeometry(QRect(origin, QSize(width(), headerHeight)));
    bottomBar->setGeometry(QRect(origin + QPoint(0, height() - footerHeight), QSize(width(), footerHeight)));
    queue->setGeometry(QRect(origin + QPoint(width() - queueWidth, headerHeight),
                             QSize(queueWidth, qMax(0, height() - headerHeight - footerHeight))));
}

bool Player::eventFilter(QObject *object, QEvent *event) {
    switch (event->type()) {
    case QEvent::Resize:
    case QEvent::Move:
    case QEvent::LayoutRequest:
        if (object == this || object == window() ||
            (event->type() == QEvent::LayoutRequest && (object == topBar || object == bottomBar)))
            positionOverlays();
        break;
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::Wheel:
    case QEvent::KeyPress:
        if (auto *widget = qobject_cast<QWidget *>(object);
            widget && (widget == this || isAncestorOf(widget) || widget->window()->parentWidget() == this))
            showControls();
        break;
    default:
        break;
    }
    return QWidget::eventFilter(object, event);
}

void Player::showControls() {
    if (!fullscreenMode)
        return;
    if (fade->currentTime() > 0 && fade->direction() == QAbstractAnimation::Forward) {
        fade->setDirection(QAbstractAnimation::Backward);
        if (fade->state() == QAbstractAnimation::Stopped)
            fade->start();
    }
    if (topBar->isHidden()) {
        surface->unsetCursor();
        topBar->show();
        bottomBar->show();
        queue->setVisible(queueButton->isChecked());
    }
    if (media->playbackState() == QMediaPlayer::PlayingState)
        idle->start();
    else
        idle->stop();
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
