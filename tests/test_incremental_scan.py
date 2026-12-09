"""Directory refreshes reuse video metadata across app sessions."""

import os
from threading import Event

from PySide6.QtGui import QImage

from video_sorter import probe
from video_sorter.cache import ThumbnailCache
from video_sorter.classify import labels_for
from video_sorter.models import VideoInfo
from video_sorter.scanner import _ProbeSignals, _ProbeTask, _WalkThread
from video_sorter.ui.list_model import VideoItem


def test_refresh_probes_only_new_or_modified_files(monkeypatch, tmp_path):
    folder = tmp_path / "videos"
    folder.mkdir()
    for name in ("unchanged.mp4", "changed.mp4", "deleted.mp4"):
        (folder / name).write_bytes(b"old")
    first_timestamp = 1_780_000_000_000_000_000
    changed = folder / "changed.mp4"
    os.utime(changed, ns=(first_timestamp, first_timestamp))
    probed = []

    def fake_probe(path, *_):
        probed.append(path.name)
        return probe.ProbeResult(VideoInfo(path, width=320, has_audio=False))

    monkeypatch.setattr(probe, "probe", fake_probe)
    cancel = Event()

    def scan():
        cache = ThumbnailCache(352, 198)
        cache.root = tmp_path / "cache"
        signals = _ProbeSignals()
        results = {}
        signals.ready.connect(lambda _, info, thumbnail: results.update({info.name: thumbnail}))
        for path in _WalkThread([folder], True, cancel)._iter_videos():
            _ProbeTask(path, cache, signals, cancel, 352, 198).run()
        return results

    assert len(scan()) == 3
    probed.clear()
    changed.write_bytes(b"new")
    os.utime(changed, ns=(first_timestamp, first_timestamp + 500_000_000))
    (folder / "deleted.mp4").unlink()
    (folder / "added.mp4").write_bytes(b"new")
    refreshed = scan()

    assert set(refreshed) == {"unchanged.mp4", "changed.mp4", "added.mp4"}
    assert set(probed) == {"changed.mp4", "added.mp4"}
    assert refreshed["unchanged.mp4"].suffix == ".jpg"


def test_existing_thumbnail_is_loaded_only_when_displayed(tmp_path):
    from PySide6.QtWidgets import QApplication

    app = QApplication.instance() or QApplication([])
    path = tmp_path / "sample.mp4"
    path.touch()
    cache = ThumbnailCache(352, 198)
    cache.root = tmp_path / "cache"
    image = QImage(20, 20, QImage.Format.Format_RGB32)
    image.fill(0)
    cache.store(VideoInfo(path, width=320), image)

    info, thumbnail = cache.lookup(path, path.stat())
    item = VideoItem(info, labels_for(info), thumbnail_path=thumbnail)
    assert item.image is None
    assert not item.pixmap(20, 20).isNull()
    assert item.image is not None
    app.processEvents()


def test_legacy_disk_cache_is_reused(tmp_path):
    import json

    path = tmp_path / "legacy.mp4"
    path.touch()
    stat = path.stat()
    cache = ThumbnailCache(352, 198)
    cache.root = tmp_path / "cache"
    legacy_key = cache._key(path, stat, legacy=True)
    metadata = cache._file(legacy_key, "json")
    metadata.parent.mkdir(parents=True)
    metadata.write_text(json.dumps(VideoInfo(path, width=320).to_dict()), "utf-8")
    os.utime(metadata, ns=(stat.st_mtime_ns, stat.st_mtime_ns))

    info, thumbnail = cache.lookup(path, stat)
    assert info.width == 320
    assert thumbnail == cache._file(legacy_key, "jpg")


def test_saved_list_appears_before_background_refresh(monkeypatch, tmp_path):
    from PySide6.QtCore import QSettings
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from video_sorter.ui import main_window

    app = QApplication.instance() or QApplication([])
    settings = QSettings(str(tmp_path / "settings.ini"), QSettings.Format.IniFormat)
    monkeypatch.setattr(main_window, "QSettings", lambda *_: settings)

    folder = tmp_path / "videos"
    folder.mkdir()
    (folder / "old.mp4").write_bytes(b"old")
    gate = Event()

    def fake_probe(path, *_):
        if path.name == "new.mp4":
            gate.wait(5)
        return probe.ProbeResult(VideoInfo(path, width=320, has_audio=False))

    def wait_for(condition):
        for _ in range(200):
            app.processEvents()
            if condition():
                return
            QTest.qWait(15)
        assert condition()

    monkeypatch.setattr(probe, "probe", fake_probe)
    window = main_window.MainWindow()
    window._cache.root = tmp_path / "cache"
    try:
        window.open_paths([folder])
        wait_for(lambda: not window._scanner.is_running)
        assert [item.info.name for item in window._model.items()] == ["old.mp4"]
    finally:
        window.close()

    (folder / "old.mp4").unlink()
    (folder / "new.mp4").write_bytes(b"new")
    window = main_window.MainWindow()
    window._cache.root = tmp_path / "cache"
    try:
        window.open_paths([folder])
        wait_for(lambda: window._model.rowCount() == 1)
        assert window._scanner.is_running
        assert [item.info.name for item in window._model.items()] == ["old.mp4"]
        gate.set()
        wait_for(lambda: not window._scanner.is_running)
        assert [item.info.name for item in window._model.items()] == ["new.mp4"]
    finally:
        gate.set()
        window.close()
