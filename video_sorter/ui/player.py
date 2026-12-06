"""VideoSorter's local-file playback window."""

from __future__ import annotations

from pathlib import Path
from typing import Sequence

from PySide6.QtCore import QSize, Qt, QUrl
from PySide6.QtGui import QKeySequence, QShortcut
from PySide6.QtMultimedia import QAudioOutput, QMediaMetaData, QMediaPlayer
from PySide6.QtMultimediaWidgets import QVideoWidget
from PySide6.QtWidgets import (
    QCheckBox, QComboBox, QHBoxLayout, QLabel, QListWidget, QPushButton,
    QSlider, QStyle, QToolButton, QVBoxLayout, QWidget,
)

from ..classify import format_duration


class PlayerWindow(QWidget):
    def __init__(self, parent=None) -> None:
        super().__init__(parent, Qt.WindowType.Window)
        self.setWindowTitle("VideoSorter 播放器")
        self.resize(960, 600)
        self._paths: list[Path] = []
        self._audio = QAudioOutput(self)
        self._audio.setVolume(0.7)
        self.media = QMediaPlayer(self)
        self.media.setAudioOutput(self._audio)
        self.video = QVideoWidget()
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
        self._seek.sliderMoved.connect(self._show_time)
        self._seek.valueChanged.connect(self._seek_to_slider)
        self._seek.sliderReleased.connect(lambda: self.media.setPosition(self._seek.value()))
        self._time = QLabel("0:00 / --:--")
        self.media.durationChanged.connect(self._duration_changed)
        self.media.positionChanged.connect(self._position_changed)
        self.media.seekableChanged.connect(self._seek.setEnabled)

        self._play = self._transport_button(
            QStyle.StandardPixmap.SP_MediaPlay, "播放", self._toggle_play
        )
        self._previous = self._transport_button(
            QStyle.StandardPixmap.SP_MediaSkipBackward, "上一个", lambda: self._step(-1)
        )
        self._next = self._transport_button(
            QStyle.StandardPixmap.SP_MediaSkipForward, "下一个", lambda: self._step(1)
        )
        self._mute = QCheckBox("静音")
        self._mute.toggled.connect(self._audio.setMuted)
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
        header.addWidget(self._button("返回列表", self.close))
        header.addWidget(self._title, 1)
        self._queue_button = QPushButton("收起播放列表")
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
        self._fullscreen = self._button("全屏", self._toggle_fullscreen)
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
            ("F", self._toggle_fullscreen),
            ("Escape", self._on_escape),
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
        self.media.stop()
        self.media.setSource(QUrl())

    def closeEvent(self, event) -> None:  # noqa: N802
        self.release()
        super().closeEvent(event)
        if self.isFullScreen():
            self._toggle_fullscreen()

    def _toggle_fullscreen(self) -> None:
        self.setWindowState(self.windowState() ^ Qt.WindowState.WindowFullScreen)
        self._fullscreen.setText("退出全屏" if self.isFullScreen() else "全屏")

    def _on_escape(self) -> None:
        if self.isFullScreen():
            self._toggle_fullscreen()
        else:
            self.close()

    def _toggle_queue(self, visible: bool) -> None:
        self._queue.setVisible(visible)
        self._queue_button.setText("收起播放列表" if visible else "展开播放列表")

    def _button(self, label, callback) -> QPushButton:
        button = QPushButton(label)
        button.clicked.connect(callback)
        return button

    def _transport_button(self, icon, label: str, callback) -> QToolButton:
        button = QToolButton()
        button.setIconSize(QSize(22, 22))
        button.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonIconOnly)
        button.clicked.connect(callback)
        self._set_transport_icon(button, icon, label)
        return button

    def _set_transport_icon(self, button: QToolButton, icon, label: str) -> None:
        button.setIcon(self.style().standardIcon(icon))
        button.setToolTip(label)
        button.setAccessibleName(label)

    def _load_row(self, row: int) -> None:
        if not 0 <= row < len(self._paths):
            return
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
            self._set_transport_icon(self._play, QStyle.StandardPixmap.SP_MediaPause, "暂停")
        else:
            self._set_transport_icon(self._play, QStyle.StandardPixmap.SP_MediaPlay, "播放")

    def _media_status_changed(self, status) -> None:
        if status != QMediaPlayer.MediaStatus.EndOfMedia:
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
