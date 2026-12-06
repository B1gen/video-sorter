"""Mouse gestures on the video surface should trigger exactly one action."""

from PySide6.QtCore import Qt
from PySide6.QtTest import QSignalSpy, QTest
from PySide6.QtWidgets import QApplication

from video_sorter.ui.player import PlayerPage


def test_video_click_and_double_click_are_distinct():
    app = QApplication.instance() or QApplication([])
    player = PlayerPage()
    player.resize(960, 540)
    player.show()
    app.processEvents()

    video = player.video
    point = video.rect().center()
    left = Qt.MouseButton.LeftButton
    click = QSignalSpy(video.clicked)
    fullscreen = QSignalSpy(player.fullscreenRequested)
    try:
        QTest.mouseClick(video, left, pos=point)
        assert click.count() == 0
        assert click.wait(app.doubleClickInterval() + 1000)
        assert click.count() == 1
        assert fullscreen.count() == 0

        QTest.mouseClick(video, left, pos=point)
        QTest.mouseDClick(video, left, pos=point)
        QTest.mouseRelease(video, left, pos=point)
        assert fullscreen.count() == 1
        QTest.qWait(app.doubleClickInterval() + 50)
        assert click.count() == 1

        QTest.mouseClick(video, left, pos=point)
        player.release()
        QTest.qWait(app.doubleClickInterval() + 50)
        assert click.count() == 1
    finally:
        player.close()


def test_dragging_seeks_video_frames_before_release(tmp_path):
    from PySide6.QtMultimedia import QMediaPlayer

    from video_sorter.selftest import _write_sample

    app = QApplication.instance() or QApplication([])
    sample = tmp_path / "scrub.mp4"
    _write_sample(sample, tone=None)
    player = PlayerPage()
    player.resize(960, 540)
    player.show()
    sink = player.video.videoSink()
    slider = player._seek

    def wait_until(condition):
        for _ in range(250):
            if condition():
                return
            QTest.qWait(20)
        assert condition(), player.media.errorString()

    try:
        player.set_playlist([sample], sample)
        wait_until(lambda: sink.videoFrame().isValid() and slider.maximum() > 0)

        slider.setSliderDown(True)
        slider.setSliderPosition(800)
        wait_until(lambda: 700_000 <= sink.videoFrame().startTime() <= 900_000)
        assert player.media.playbackState() == QMediaPlayer.PlaybackState.PausedState
        slider.setSliderDown(False)
        assert player.media.playbackState() == QMediaPlayer.PlaybackState.PlayingState

        player.media.pause()
        slider.setSliderDown(True)
        slider.setSliderPosition(500)
        slider.setSliderPosition(1300)
        wait_until(lambda: 1_200_000 <= sink.videoFrame().startTime() <= 1_400_000)
        assert slider.isSliderDown()
        slider.setSliderDown(False)
        assert player.media.playbackState() == QMediaPlayer.PlaybackState.PausedState
    finally:
        player.release()
        player.close()
        app.processEvents()
