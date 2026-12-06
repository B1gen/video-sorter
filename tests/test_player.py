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
