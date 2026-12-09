"""元信息 + 缩略图的磁盘缓存，让第二次扫描同一个文件夹几乎瞬间完成。"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
from collections import OrderedDict
from os import stat_result
from threading import Lock
from pathlib import Path
from typing import Optional, Tuple

from PySide6.QtCore import QStandardPaths
from PySide6.QtGui import QImage

from .models import VideoInfo

# 3：静音识别使用短时 RMS 并检查所有音轨；4：文件修改时间精确到纳秒。
CACHE_VERSION = 4
_METADATA_LIMIT = 8192


class ThumbnailCache:
    def __init__(self, thumb_width: int, thumb_height: int, enabled: bool = True) -> None:
        self.thumb_width = thumb_width
        self.thumb_height = thumb_height
        self.enabled = enabled
        self.root = _cache_root()
        self._metadata: OrderedDict[str, Tuple[dict, Path]] = OrderedDict()
        self._lock = Lock()

    def lookup(self, path: Path, stat: stat_result) -> Optional[Tuple[VideoInfo, Path]]:
        """读取元信息，缩略图由可见条目按需解码。"""
        if not self.enabled:
            return None
        key = self._key(path, stat)
        with self._lock:
            entry = self._metadata.get(key)
            if entry is not None:
                self._metadata.move_to_end(key)
        from_disk = entry is None
        if from_disk:
            entry = self._read_entry(key)
            if entry is None:
                # 仍可复用旧版缓存。若源文件的修改时间晚于旧缓存，重新识别。
                try:
                    legacy_key = self._key(path, stat, legacy=True)
                except (OSError, RuntimeError):
                    return None
                entry = self._read_entry(legacy_key, fresh_since=stat.st_mtime_ns)
            if entry is None:
                return None
        data, thumbnail = entry
        try:
            info = VideoInfo.from_dict(path, data)
        except (TypeError, ValueError, AttributeError):
            return None
        if from_disk:
            self._remember(key, entry)
        return info, thumbnail

    def load(self, path: Path) -> Optional[Tuple[VideoInfo, Optional[QImage]]]:
        try:
            stat = path.stat()
        except OSError:
            return None
        cached = self.lookup(path, stat)
        if cached is None:
            return None
        info, thumbnail = cached
        image = QImage(str(thumbnail))
        return info, None if image.isNull() else image

    def _read_entry(self, key: str, fresh_since: int = 0) -> Optional[Tuple[dict, Path]]:
        meta_file = self._file(key, "json")
        try:
            with meta_file.open(encoding="utf-8") as stream:
                if fresh_since and os.fstat(stream.fileno()).st_mtime_ns < fresh_since:
                    return None
                data = json.load(stream)
        except (OSError, ValueError):
            return None
        return data, self._file(key, "jpg")

    def _remember(self, key: str, entry: Tuple[dict, Path]) -> None:
        with self._lock:
            self._metadata[key] = entry
            self._metadata.move_to_end(key)
            if len(self._metadata) > _METADATA_LIMIT:
                self._metadata.popitem(last=False)

    def store(
        self,
        info: VideoInfo,
        thumbnail: Optional[QImage | Path],
        *,
        expected_stat: Optional[stat_result] = None,
    ) -> None:
        if not self.enabled:
            return
        try:
            stat = info.path.stat()
        except OSError:
            return
        if expected_stat is not None and (
            stat.st_mtime_ns != expected_stat.st_mtime_ns or stat.st_size != expected_stat.st_size
        ):
            return
        key = self._key(info.path, stat)
        meta_file = self._file(key, "json")
        thumb_file = self._file(key, "jpg")
        data = info.to_dict()
        try:
            meta_file.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(thumbnail, Path):
                if thumbnail != thumb_file and thumbnail.is_file():
                    shutil.copyfile(thumbnail, thumb_file)
            elif thumbnail is not None and not thumbnail.isNull():
                thumbnail.save(str(thumb_file), "JPG", 85)
            meta_file.write_text(json.dumps(data), "utf-8")
        except OSError:
            return
        self._remember(key, (data, thumb_file))

    def clear(self) -> None:
        with self._lock:
            self._metadata.clear()
        shutil.rmtree(self.root, ignore_errors=True)

    def size_bytes(self) -> int:
        total = 0
        for item in self.root.rglob("*"):
            if item.is_file():
                try:
                    total += item.stat().st_size
                except OSError:
                    continue
        return total

    def _key(self, path: Path, stat: stat_result, *, legacy: bool = False) -> str:
        canonical = str(path.resolve()).lower() if legacy else os.path.normcase(os.path.abspath(path))
        modified = int(stat.st_mtime) if legacy else stat.st_mtime_ns
        version = 3 if legacy else CACHE_VERSION
        raw = f"{canonical}|{modified}|{stat.st_size}|{self.thumb_width}x{self.thumb_height}|v{version}"
        return hashlib.sha1(raw.encode("utf-8")).hexdigest()

    def _file(self, key: str, suffix: str) -> Path:
        return self.root / key[:2] / "{}.{}".format(key, suffix)


def _cache_root() -> Path:
    base = QStandardPaths.writableLocation(QStandardPaths.CacheLocation)
    root = Path(base) if base else Path.home() / ".video_sorter_cache"
    return root / "thumbnails"
