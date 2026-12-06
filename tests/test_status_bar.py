"""Startup and temporary messages share the same status-bar text area."""

from PySide6.QtCore import QSettings
from PySide6.QtTest import QSignalSpy
from PySide6.QtWidgets import QApplication, QLabel

from video_sorter.ui import main_window


def test_startup_status_and_temporary_message(monkeypatch, tmp_path):
    app = QApplication.instance() or QApplication([])
    settings = QSettings(str(tmp_path / "settings.ini"), QSettings.Format.IniFormat)
    settings.setValue("builtin_player", True)
    monkeypatch.setattr(main_window, "QSettings", lambda *_: settings)
    window = main_window.MainWindow()
    try:
        window.show()
        app.processEvents()
        bar = window.statusBar()
        assert window._player_mode_action.isChecked()
        assert bar.currentMessage().startswith("请选择或拖入一个文件夹")
        assert not any(label.isVisible() and label.text() for label in bar.findChildren(QLabel))

        changed = QSignalSpy(bar.messageChanged)
        window._show_status_message("临时提示", 50)
        window._update_status(finished=True)
        assert bar.currentMessage() == "临时提示"
        assert changed.wait(1000)
        assert bar.currentMessage().startswith("完成，共 0 个视频")
    finally:
        window.close()
