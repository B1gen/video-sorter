"""VideoSorter's local-file playback page."""

from __future__ import annotations

from pathlib import Path
from typing import Sequence

from PySide6.QtCore import QPoint, QSize, Qt, QTimer, QUrl, Signal
from PySide6.QtGui import QColor, QIcon, QKeySequence, QMouseEvent, QPainter, QPen, QPixmap, QPolygon, QShortcut
from PySide6.QtMultimedia import QAudioOutput, QMediaMetaData, QMediaPlayer
from PySide6.QtMultimediaWidgets import QVideoWidget
from PySide6.QtWidgets import (
    QApplication, QCheckBox, QComboBox, QHBoxLayout, QLabel, QListWidget, QPushButton,
    QSlider, QToolButton, QVBoxLayout, QWidget,
)

from ..classify import format_duration


class _VideoSurface(QVideoWidget):
    clicked = Signal()
    doubleClicked = Signal()

    def __init__(self) -> None:
        super().__init__()
        self._click_timer = QTimer(self)
        self._click_timer.setSingleShot(True)
        self._click_timer.setTimerType(Qt.TimerType.PreciseTimer)
        self._click_timer.timeout.connect(self.clicked)
        self._double_click_release = False

    def mousePressEvent(self, event: QMouseEvent) -> None:  # noqa: N802
        if event.button() == Qt.MouseButton.LeftButton:
            self._double_click_release = False
            event.accept()
        else:
            super().mousePressEvent(event)

    def mouseReleaseEvent(self, event: QMouseEvent) -> None:  # noqa: N802
        if event.button() != Qt.MouseButton.LeftButton:
            super().mouseReleaseEvent(event)
            return
        if not self._double_click_release and self.rect().contains(event.position().toPoint()):
            self._click_timer.start(QApplication.doubleClickInterval())
        self._double_click_release = False
        event.accept()

    def mouseDoubleClickEvent(self, event: QMouseEvent) -> None:  # noqa: N802
        if event.button() != Qt.MouseButton.LeftButton:
            super().mouseDoubleClickEvent(event)
            return
        self._click_timer.stop()
        self._double_click_release = True
        event.accept()
        self.doubleClicked.emit()

    def cancel_pending_click(self) -> None:
        self._click_timer.stop()


class PlayerPage(QWidget):
    backRequested = Signal()
    fullscreenRequested = Signal()
    escapeRequested = Signal()

    def __init__(self, parent=None) -> None:
        super().__init__(parent)
        self._paths: list[Path] = []
        self._audio = QAudioOutput(self)
        self._audio.setVolume(0.7)
        self.media = QMediaPlayer(self)
        self.media.setAudioOutput(self._audio)
        self.video = _VideoSurface()
        self.video.clicked.connect(self._toggle_play)
        self.video.doubleClicked.connect(self.fullscreenRequested)
        self.video.setFocusPolicy(Qt.FocusPolicy.StrongFocus)
        self.video.setStyleSheet("background: black")
        self.media.setVideoOutput(self.video)

        self._queue = QListWidget()
        self._queue.setAccessibleName("播放列表")
        self._queue.setMaximumWidth(280)
        self._queue.currentRowChanged.connect(self._load_row)
        self._title = QLabel()
        self._title.setTextFormat(Qt.TextFormat.PlainText)
        self._status = QLabel()
        self._status.setTextFormat(Qt.TextFormat.PlainText)
        self._status.setWordWrap(True)
        self._status.hide()

        self._seek = QSlider(Qt.Orientation.Horizontal)
        self._seek.setAccessibleName("播放进度")
        self._seek.setRange(0, 0)
        self._seek.setEnabled(False)
        self._scrub_timer = QTimer(self)
        self._scrub_timer.setSingleShot(True)
        self._scrub_timer.setInterval(50)
        self._scrub_timer.timeout.connect(self._preview_pending_seek)
        self._pending_seek: int | None = None
        self._resume_after_scrub = False
        self._seek.sliderPressed.connect(self._start_scrub)
        self._seek.sliderMoved.connect(self._scrub_to)
        self._seek.sliderReleased.connect(self._finish_scrub)
        self._seek.valueChanged.connect(self._seek_to_slider)
        self._time = QLabel("0:00 / --:--")
        self.media.durationChanged.connect(self._duration_changed)
        self.media.positionChanged.connect(self._position_changed)
        self.media.seekableChanged.connect(self._seek.setEnabled)

        self._play = self._icon_button(
            "play", "播放", self._toggle_play
        )
        self._previous = self._icon_button(
            "previous", "上一个", lambda: self._step(-1)
        )
        self._next = self._icon_button(
            "next", "下一个", lambda: self._step(1)
        )
        self._mute = self._icon_button("speaker", "静音")
        self._mute.setCheckable(True)
        self._mute.toggled.connect(self._set_muted)
        volume = QSlider(Qt.Orientation.Horizontal)
        volume.setAccessibleName("音量")
        volume.setRange(0, 100)
        volume.setValue(70)
        volume.setFixedWidth(96)
        volume.valueChanged.connect(lambda value: self._audio.setVolume(value / 100))
        self._repeat = QCheckBox("循环列表")
        speed = QComboBox()
        speed.setAccessibleName("播放速度")
        for rate in (0.5, 0.75, 1, 1.25, 1.5, 2):
            speed.addItem(f"{rate:g}×", rate)
        speed.setCurrentIndex(2)
        speed.currentIndexChanged.connect(lambda _: self.media.setPlaybackRate(speed.currentData()))
        self._audio_tracks = QComboBox()
        self._audio_tracks.setAccessibleName("音轨")
        self._audio_tracks.activated.connect(
            lambda index: self.media.setActiveAudioTrack(self._audio_tracks.itemData(index))
        )
        self._subtitles = QComboBox()
        self._subtitles.setAccessibleName("字幕")
        self._subtitles.activated.connect(
            lambda index: self.media.setActiveSubtitleTrack(self._subtitles.itemData(index))
        )
        self.media.tracksChanged.connect(self._update_tracks)
        self.media.playbackStateChanged.connect(self._update_play_button)
        self.media.mediaStatusChanged.connect(self._media_status_changed)
        self.media.errorOccurred.connect(self._show_error)

        header = QHBoxLayout()
        header.addWidget(self._button("返回列表", self.backRequested.emit))
        header.addWidget(self._title, 1)
        self._queue_button = self._icon_button("collapse", "收起播放列表")
        self._queue_button.setCheckable(True)
        self._queue_button.setChecked(True)
        self._queue_button.toggled.connect(self._toggle_queue)
        header.addWidget(self._queue_button)
        stage = QHBoxLayout()
        stage.addWidget(self.video, 1)
        stage.addWidget(self._queue)
        timeline = QHBoxLayout()
        timeline.addWidget(self._seek, 1)
        timeline.addWidget(self._time)
        controls = QHBoxLayout()
        for widget in (
            self._previous, self._play, self._next, self._mute, volume, speed,
            self._audio_tracks, self._subtitles, self._repeat,
        ):
            controls.addWidget(widget)
        controls.addStretch(1)
        self._fullscreen = self._icon_button("fullscreen", "全屏", self.fullscreenRequested.emit)
        controls.addWidget(self._fullscreen)

        layout = QVBoxLayout(self)
        layout.addLayout(header)
        layout.addLayout(stage, 1)
        layout.addWidget(self._status)
        layout.addLayout(timeline)
        layout.addLayout(controls)
        for key, callback in (
            ("Space", self._toggle_play),
            ("Left", lambda: self._skip(-5000)),
            ("Right", lambda: self._skip(5000)),
            ("M", self._mute.toggle),
            ("F", self.fullscreenRequested.emit),
            ("Escape", self.escapeRequested.emit),
        ):
            shortcut = QShortcut(QKeySequence(key), self)
            shortcut.setContext(Qt.ShortcutContext.WidgetWithChildrenShortcut)
            shortcut.activated.connect(callback)

    def set_playlist(self, paths: Sequence[Path], current: Path) -> None:
        self._paths = list(paths)
        self._queue.blockSignals(True)
        self._queue.clear()
        for path in paths:
            self._queue.addItem(path.name)
            self._queue.item(self._queue.count() - 1).setToolTip(str(path))
        row = self._paths.index(current)
        self._queue.setCurrentRow(row)
        self._queue.blockSignals(False)
        self._load_row(row)
        self.video.setFocus()

    def release(self) -> None:
        self.video.cancel_pending_click()
        self._reset_scrub()
        self.media.stop()
        self.media.setSource(QUrl())

    def set_fullscreen(self, active: bool) -> None:
        if active:
            self._set_icon(self._fullscreen, "exit_fullscreen", "退出全屏")
        else:
            self._set_icon(self._fullscreen, "fullscreen", "全屏")

    def _set_muted(self, muted: bool) -> None:
        self._audio.setMuted(muted)
        if muted:
            self._set_icon(self._mute, "muted", "取消静音")
        else:
            self._set_icon(self._mute, "speaker", "静音")

    def _toggle_queue(self, visible: bool) -> None:
        self._queue.setVisible(visible)
        if visible:
            self._set_icon(self._queue_button, "collapse", "收起播放列表")
        else:
            self._set_icon(self._queue_button, "expand", "展开播放列表")

    def _button(self, label, callback) -> QPushButton:
        button = QPushButton(label)
        button.clicked.connect(callback)
        return button

    def _icon_button(self, icon: str, label: str, callback=None) -> QToolButton:
        button = QToolButton()
        button.setIconSize(QSize(22, 22))
        button.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonIconOnly)
        if callback is not None:
            button.clicked.connect(callback)
        self._set_icon(button, icon, label)
        return button

    def _set_icon(self, button: QToolButton, icon: str, label: str) -> None:
        button.setIcon(_player_icon(icon))
        button.setToolTip(label)
        button.setAccessibleName(label)

    def _load_row(self, row: int) -> None:
        if not 0 <= row < len(self._paths):
            return
        self.video.cancel_pending_click()
        self._reset_scrub()
        path = self._paths[row]
        self._title.setText(path.name)
        self._status.hide()
        self._previous.setEnabled(row > 0)
        self._next.setEnabled(row + 1 < len(self._paths))
        self.media.setSource(QUrl.fromLocalFile(str(path.absolute())))
        self.media.play()

    def _step(self, offset: int) -> None:
        row = self._queue.currentRow() + offset
        if 0 <= row < len(self._paths):
            self._queue.setCurrentRow(row)

    def _toggle_play(self) -> None:
        if self.media.playbackState() == QMediaPlayer.PlaybackState.PlayingState:
            self.media.pause()
        else:
            self.media.play()

    def _skip(self, milliseconds: int) -> None:
        if self.media.isSeekable():
            target = self.media.position() + milliseconds
            self.media.setPosition(max(0, min(self.media.duration(), target)))

    def _update_play_button(self, state) -> None:
        if state == QMediaPlayer.PlaybackState.PlayingState:
            self._set_icon(self._play, "pause", "暂停")
        else:
            self._set_icon(self._play, "play", "播放")

    def _media_status_changed(self, status) -> None:
        if status != QMediaPlayer.MediaStatus.EndOfMedia or self._seek.isSliderDown():
            return
        row = self._queue.currentRow()
        if row + 1 < len(self._paths):
            self._step(1)
        elif self._repeat.isChecked() and self._paths:
            if row == 0:
                self.media.setPosition(0)
                self.media.play()
            else:
                self._queue.setCurrentRow(0)

    def _show_error(self, _error, message: str) -> None:
        self._status.setText("无法播放此视频。" + (" " + message if message else ""))
        self._status.show()

    def _duration_changed(self, duration: int) -> None:
        self._seek.setMaximum(duration)
        self._show_time(self.media.position())

    def _start_scrub(self) -> None:
        self._resume_after_scrub = (
            self.media.playbackState() == QMediaPlayer.PlaybackState.PlayingState
        )
        if self._resume_after_scrub:
            self.media.pause()

    def _scrub_to(self, position: int) -> None:
        if not self._seek.isSliderDown():
            return
        self._show_time(position)
        self._pending_seek = position
        if not self._scrub_timer.isActive():
            self._preview_pending_seek()

    def _preview_pending_seek(self) -> None:
        if self._pending_seek is None:
            return
        position = self._pending_seek
        self._pending_seek = None
        self._scrub_timer.start()
        if self.media.isSeekable():
            self.media.setPosition(min(position, max(0, self.media.duration() - 1)))

    def _finish_scrub(self) -> None:
        position = self._seek.sliderPosition()
        resume = self._resume_after_scrub
        self._reset_scrub()
        if self.media.isSeekable():
            target = position if resume else min(position, max(0, self.media.duration() - 1))
            if self.media.position() != target:
                self.media.setPosition(target)
        if resume:
            self.media.play()

    def _reset_scrub(self) -> None:
        self._scrub_timer.stop()
        self._pending_seek = None
        self._resume_after_scrub = False

    def _seek_to_slider(self, position: int) -> None:
        if not self._seek.isSliderDown():
            self.media.setPosition(position)

    def _position_changed(self, position: int) -> None:
        if not self._seek.isSliderDown():
            self._seek.blockSignals(True)
            self._seek.setValue(position)
            self._seek.blockSignals(False)
            self._show_time(position)

    def _show_time(self, position: int) -> None:
        elapsed = format_duration(position / 1000) if position else "0:00"
        total = format_duration(self.media.duration() / 1000)
        self._time.setText(f"{elapsed} / {total}")

    def _update_tracks(self) -> None:
        for combo, tracks, active, label in (
            (self._audio_tracks, self.media.audioTracks(), self.media.activeAudioTrack(), "音轨"),
            (self._subtitles, self.media.subtitleTracks(), self.media.activeSubtitleTrack(), "字幕"),
        ):
            combo.clear()
            if label == "字幕" or not tracks:
                combo.addItem(label + "：关闭", -1)
            for index, metadata in enumerate(tracks):
                title = metadata.stringValue(QMediaMetaData.Key.Title)
                language = metadata.stringValue(QMediaMetaData.Key.Language)
                detail = title or language
                text = f"{label} {index + 1}" + (f" · {detail}" if detail else "")
                combo.addItem(text, index)
            combo.setCurrentIndex(max(0, combo.findData(active)))
            combo.setEnabled(bool(tracks))


def _player_icon(symbol: str) -> QIcon:
    icon = QIcon()
    for mode, color in ((QIcon.Mode.Normal, "#ffffff"), (QIcon.Mode.Disabled, "#a6b1c2")):
        pixmap = QPixmap(44, 44)
        pixmap.setDevicePixelRatio(2)
        pixmap.fill(Qt.GlobalColor.transparent)
        painter = QPainter(pixmap)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        ink = QColor(color)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(ink)
        if symbol == "pause":
            painter.drawRoundedRect(6, 4, 4, 14, 1, 1)
            painter.drawRoundedRect(12, 4, 4, 14, 1, 1)
        elif symbol == "play":
            painter.drawPolygon(QPolygon([QPoint(7, 4), QPoint(18, 11), QPoint(7, 18)]))
        elif symbol in ("previous", "next"):
            if symbol == "previous":
                painter.translate(22, 0)
                painter.scale(-1, 1)
            painter.drawPolygon(QPolygon([QPoint(4, 4), QPoint(14, 11), QPoint(4, 18)]))
            painter.drawRoundedRect(15, 4, 3, 14, 1, 1)
        else:
            if symbol in ("speaker", "muted"):
                painter.drawPolygon(QPolygon([
                    QPoint(2, 8), QPoint(6, 8), QPoint(11, 4), QPoint(11, 18),
                    QPoint(6, 14), QPoint(2, 14),
                ]))
            painter.setBrush(Qt.BrushStyle.NoBrush)
            pen = QPen(ink)
            pen.setWidthF(1.7)
            pen.setCapStyle(Qt.PenCapStyle.RoundCap)
            painter.setPen(pen)
            if symbol in ("fullscreen", "exit_fullscreen"):
                corner, tip = (4, 9) if symbol == "fullscreen" else (9, 4)
                for x, y in ((1, 1), (-1, 1), (-1, -1), (1, -1)):
                    painter.drawPolyline(QPolygon([
                        QPoint(11 + x * (tip - 11), 11 + y * (corner - 11)),
                        QPoint(11 + x * (corner - 11), 11 + y * (corner - 11)),
                        QPoint(11 + x * (corner - 11), 11 + y * (tip - 11)),
                    ]))
            elif symbol == "speaker":
                painter.drawArc(9, 7, 7, 8, -55 * 16, 110 * 16)
                painter.drawArc(8, 4, 12, 14, -55 * 16, 110 * 16)
            elif symbol == "muted":
                painter.drawLine(14, 8, 20, 14)
                painter.drawLine(14, 14, 20, 8)
            else:
                painter.drawRoundedRect(2, 4, 18, 14, 2, 2)
                painter.drawLine(13, 4, 13, 18)
                outer, tip = (6, 9) if symbol == "collapse" else (9, 6)
                painter.drawPolyline(QPolygon([QPoint(outer, 8), QPoint(tip, 11), QPoint(outer, 14)]))
        painter.end()
        icon.addPixmap(pixmap, mode)
    return icon
