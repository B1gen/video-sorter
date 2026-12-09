"""主窗口：工具栏 + 拖拽框 + 分类树 + 缩略图网格。"""

from __future__ import annotations

from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

from PySide6.QtCore import QEvent, QObject, QPersistentModelIndex, QSettings, QSignalBlocker, Qt, QTimer, QUrl
from PySide6.QtGui import (
    QAction,
    QCursor,
    QDesktopServices,
    QDragEnterEvent,
    QDropEvent,
    QGuiApplication,
    QKeySequence,
)
from PySide6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QListView,
    QMainWindow,
    QMenu,
    QMessageBox,
    QProgressBar,
    QPushButton,
    QSlider,
    QSplitter,
    QStackedWidget,
    QToolButton,
    QVBoxLayout,
    QWidget,
)

from .. import classify, config, mover, probe, reveal
from ..cache import ThumbnailCache
from ..models import VideoInfo
from ..preview import HoverPreview
from ..scanner import ScanController
from .category_tree import CategoryTree
from .drop_area import DropArea, paths_from_mime
from .list_model import (
    ITEM_ROLE,
    SORT_FIELDS,
    ThumbnailDelegate,
    VideoFilterProxy,
    VideoItem,
    VideoListModel,
    item_size,
)
from .move_controller import MoveController
from .player import PlayerPage

FLUSH_INTERVAL_MS = 150
TREE_REFRESH_MS = 600


class MainWindow(QMainWindow):
    def __init__(self) -> None:
        super().__init__()
        self.setWindowTitle(config.APP_NAME)
        self.resize(1280, 820)
        self.setAcceptDrops(True)

        self._settings = QSettings(config.ORG_NAME, config.APP_NAME)
        self._cache = ThumbnailCache(config.THUMB_WIDTH, config.THUMB_HEIGHT)
        self._scanner = ScanController(self._cache, config.THUMB_WIDTH, config.THUMB_HEIGHT, self)
        self._roots: List[Path] = []
        self._pending: List[Tuple[VideoInfo, object]] = []
        self._error_count = 0
        self._showing_snapshot = False
        self._scan_progress: Tuple[int, int] = (0, 0)
        self._preview = HoverPreview(self)
        self._hover_index = QPersistentModelIndex()
        self._moving = False
        # 被移出扫描范围的条目先留着，撤销移动时还能放回列表
        self._moved_out: Dict[str, VideoItem] = {}
        self._mover = MoveController(
            self,
            self._settings,
            selection=lambda: [item.info.path for item in self._selected_items()],
            roots=lambda: list(self._roots),
            prepare=self._prepare_move,
            finish=self._finish_move,
        )

        self._build_ui()
        self._pages = QStackedWidget(self)
        self._library_page = self.takeCentralWidget()
        self._pages.addWidget(self._library_page)
        self.setCentralWidget(self._pages)
        self._player_page: Optional[PlayerPage] = None
        self._build_menu()
        self._connect_signals()
        self._restore_settings()
        self._update_status()

    # ------------------------------------------------------------------ 界面

    def _build_ui(self) -> None:
        central = QWidget(self)
        root_layout = QVBoxLayout(central)
        root_layout.setContentsMargins(10, 10, 10, 6)
        root_layout.setSpacing(8)

        self._drop_area = DropArea(central)
        root_layout.addWidget(self._drop_area)

        root_layout.addLayout(self._build_toolbar())

        splitter = QSplitter(Qt.Orientation.Horizontal, central)
        self._tree = CategoryTree(splitter)
        self._tree.setMinimumWidth(200)

        self._model = VideoListModel(self)
        self._proxy = VideoFilterProxy(self)
        self._proxy.setSourceModel(self._model)
        self._proxy.sort(0, Qt.SortOrder.AscendingOrder)

        display_size = config.DISPLAY_SIZES[config.DEFAULT_DISPLAY_INDEX]
        self._delegate = ThumbnailDelegate(display_size, self)
        self._view = QListView(splitter)
        self._view.setModel(self._proxy)
        self._view.setItemDelegate(self._delegate)
        self._view.setViewMode(QListView.ViewMode.IconMode)
        self._view.setResizeMode(QListView.ResizeMode.Adjust)
        self._view.setMovement(QListView.Movement.Static)
        self._view.setFlow(QListView.Flow.LeftToRight)
        self._view.setWrapping(True)
        self._view.setUniformItemSizes(True)
        self._view.setSelectionMode(QAbstractItemView.SelectionMode.ExtendedSelection)
        self._view.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self._view.setContextMenuPolicy(Qt.ContextMenuPolicy.CustomContextMenu)
        self._view.setVerticalScrollMode(QAbstractItemView.ScrollMode.ScrollPerPixel)
        self._view.viewport().setMouseTracking(True)
        self._apply_display_size(display_size)

        splitter.addWidget(self._tree)
        splitter.addWidget(self._view)
        splitter.setStretchFactor(0, 0)
        splitter.setStretchFactor(1, 1)
        splitter.setSizes([240, 1000])
        self._splitter = splitter
        root_layout.addWidget(splitter, 1)

        self.setCentralWidget(central)

        self._progress = QProgressBar()
        self._progress.setMaximumWidth(220)
        self._progress.setVisible(False)
        self._status_text = ""
        self._detail_label = QLabel("")
        self.statusBar().addPermanentWidget(self._detail_label)
        self.statusBar().addPermanentWidget(self._progress)
        self._status_timer = QTimer(self)
        self._status_timer.setSingleShot(True)
        self._status_timer.timeout.connect(self._show_scan_status)

        self._flush_timer = QTimer(self)
        self._flush_timer.setInterval(FLUSH_INTERVAL_MS)
        self._flush_timer.timeout.connect(self._flush_pending)
        self._tree_timer = QTimer(self)
        self._tree_timer.setInterval(TREE_REFRESH_MS)
        self._tree_timer.timeout.connect(self._rebuild_tree)
        self._hover_timer = QTimer(self)
        self._hover_timer.setSingleShot(True)
        self._hover_timer.setInterval(config.HOVER_PREVIEW_DELAY_MS)
        self._hover_timer.timeout.connect(self._start_preview)

        self._view.installEventFilter(self)
        self._view.viewport().installEventFilter(self)

    def _build_toolbar(self) -> QHBoxLayout:
        layout = QHBoxLayout()
        layout.setSpacing(8)

        self._rescan_button = QPushButton("重新扫描")
        self._rescan_button.setEnabled(False)
        self._cancel_button = QPushButton("停止")
        self._cancel_button.setEnabled(False)
        self._new_catalog_button = QPushButton("新建目录")
        self._new_catalog_button.setEnabled(False)
        self._new_catalog_button.setToolTip("将当前扫描的文件夹加入已记住的目录")

        self._group_combo = QComboBox()
        for key, name, _dimensions in classify.GROUP_MODES:
            self._group_combo.addItem(name, key)

        self._sort_combo = QComboBox()
        for key, name in SORT_FIELDS:
            self._sort_combo.addItem(name, key)
        self._desc_box = QCheckBox("倒序")

        self._search_edit = QLineEdit()
        self._search_edit.setPlaceholderText("按文件名筛选…")
        self._search_edit.setClearButtonEnabled(True)
        self._search_edit.setMaximumWidth(220)

        self._size_slider = QSlider(Qt.Orientation.Horizontal)
        self._size_slider.setRange(0, len(config.DISPLAY_SIZES) - 1)
        self._size_slider.setValue(config.DEFAULT_DISPLAY_INDEX)
        self._size_slider.setFixedWidth(90)
        self._size_slider.setPageStep(1)

        layout.addWidget(self._rescan_button)
        layout.addWidget(self._cancel_button)
        layout.addWidget(self._new_catalog_button)
        layout.addSpacing(12)
        layout.addWidget(QLabel("分组："))
        layout.addWidget(self._group_combo)
        layout.addSpacing(8)
        layout.addWidget(QLabel("排序："))
        layout.addWidget(self._sort_combo)
        layout.addWidget(self._desc_box)
        layout.addSpacing(12)
        self._move_button = QToolButton()
        self._move_button.setText("移动到…")
        self._move_button.setToolTip("把选中的视频（可多选）移动到别的文件夹（Ctrl+M）")
        self._move_button.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonTextOnly)
        self._move_button.setPopupMode(QToolButton.ToolButtonPopupMode.InstantPopup)
        self._move_button.setMenu(self._mover.menu)
        self._move_button.setEnabled(False)
        layout.addWidget(self._move_button)
        layout.addStretch(1)
        layout.addWidget(self._search_edit)
        layout.addSpacing(8)
        layout.addWidget(QLabel("缩略图"))
        layout.addWidget(self._size_slider)
        return layout

    def _build_menu(self) -> None:
        file_menu = self.menuBar().addMenu("文件")
        open_action = file_menu.addAction("选择文件夹…", self._choose_folder)
        open_action.setShortcut(QKeySequence.StandardKey.Open)
        rescan_action = file_menu.addAction("重新扫描", self._rescan)
        rescan_action.setShortcut(QKeySequence.StandardKey.Refresh)
        self._recursive_action = file_menu.addAction("包含子文件夹")
        self._recursive_action.setCheckable(True)
        self._recursive_action.toggled.connect(self._on_recursive_toggled)
        file_menu.addSeparator()
        quit_action = QAction("退出", self)
        quit_action.setShortcut(QKeySequence.StandardKey.Quit)
        quit_action.triggered.connect(self.close)
        file_menu.addAction(quit_action)

        self._catalog_menu = self.menuBar().addMenu("目录")
        self._catalog_entries: List[QAction] = []
        self._catalog_separator = self._catalog_menu.addSeparator()
        self._catalog_menu.addAction("添加目录…", self._choose_catalog_folder)
        self._open_catalog_action = self._catalog_menu.addAction("刷新全部目录", self._refresh_catalog)
        self._forget_catalog_menu = self._catalog_menu.addMenu("忘记目录")
        self._catalog_menu.aboutToShow.connect(self._update_catalog_menu)

        edit_menu = self.menuBar().addMenu("编辑")
        select_all_action = QAction("全选", self)
        select_all_action.setShortcut(QKeySequence.StandardKey.SelectAll)
        select_all_action.triggered.connect(self._view.selectAll)
        edit_menu.addAction(select_all_action)
        edit_menu.addSeparator()
        edit_menu.addAction(self._mover.move_action)
        edit_menu.addAction(self._mover.undo_action)

        view_menu = self.menuBar().addMenu("视图")
        self._preview_action = QAction("鼠标悬停时播放预览", self)
        self._preview_action.setCheckable(True)
        self._preview_action.setChecked(True)
        self._preview_action.toggled.connect(self._on_preview_toggled)
        view_menu.addAction(self._preview_action)
        self._player_mode_action = view_menu.addAction("内置播放器模式")
        self._player_mode_action.setCheckable(True)
        self._player_mode_action.toggled.connect(self._set_player_mode)

        tools_menu = self.menuBar().addMenu("工具")
        tools_menu.addAction("打开缓存文件位置", self._open_cache_folder)
        clear_cache_action = QAction("清空缩略图缓存", self)
        clear_cache_action.triggered.connect(self._clear_cache)
        tools_menu.addAction(clear_cache_action)

        help_menu = self.menuBar().addMenu("帮助")
        about_action = QAction("关于", self)
        about_action.triggered.connect(self._show_about)
        help_menu.addAction(about_action)

    def _connect_signals(self) -> None:
        self._drop_area.browseRequested.connect(self._choose_folder)
        self._drop_area.pathsDropped.connect(self._start_scan)
        self._rescan_button.clicked.connect(self._rescan)
        self._cancel_button.clicked.connect(self._scanner.cancel)
        self._new_catalog_button.clicked.connect(self._remember_current_folders)
        self._group_combo.currentIndexChanged.connect(self._on_group_changed)
        self._sort_combo.currentIndexChanged.connect(self._on_sort_changed)
        self._desc_box.toggled.connect(self._on_sort_changed)
        self._search_edit.textChanged.connect(self._proxy.set_text)
        self._search_edit.textChanged.connect(lambda _text: self._update_status())
        self._size_slider.valueChanged.connect(self._on_size_changed)
        self._tree.categorySelected.connect(self._on_category_selected)
        self._view.doubleClicked.connect(self._on_double_clicked)
        self._view.customContextMenuRequested.connect(self._show_context_menu)
        self._view.selectionModel().selectionChanged.connect(self._on_selection_changed)
        self._proxy.rowsInserted.connect(lambda *_args: self._update_status())
        self._proxy.rowsRemoved.connect(lambda *_args: self._update_status())
        self._proxy.modelReset.connect(self._update_status)
        self._proxy.modelReset.connect(self._clear_hover)
        self._proxy.layoutChanged.connect(self._refresh_hover)
        self._proxy.rowsRemoved.connect(lambda *_args: self._refresh_hover())
        self._view.verticalScrollBar().valueChanged.connect(lambda _value: self._refresh_hover())
        self._preview.frameReady.connect(self._on_preview_frame)
        self._mover.filesMoved.connect(self._on_files_moved)
        self._mover.message.connect(lambda text: self._show_status_message(text, 8000))
        self._scanner.snapshotReady.connect(self._on_catalog_snapshot)
        self._scanner.videoReady.connect(self._on_video_ready)
        self._scanner.progress.connect(self._on_progress)
        self._scanner.scanFinished.connect(self._on_scan_finished)

    # ------------------------------------------------------------------ 扫描

    def open_paths(self, paths: Sequence[Path]) -> None:
        """供命令行参数或把文件夹拖到 exe 图标上时调用。"""
        self._start_scan(paths)

    def _choose_folder(self) -> None:
        start_dir = str(self._roots[0]) if self._roots else self._settings.value("last_dir", "")
        folder = QFileDialog.getExistingDirectory(self, "选择要分类的文件夹", start_dir)
        if folder:
            self._start_scan([Path(folder)])

    def _catalog_folders(self) -> List[str]:
        folders = self._settings.value("catalog_folders")
        if folders is None:
            legacy = self._settings.value("catalog_folder", "", type=str)
            return [legacy] if legacy else []
        return [folders] if isinstance(folders, str) and folders else list(folders or [])

    def _save_catalog_folders(self, folders: List[str]) -> None:
        self._settings.setValue("catalog_folders", folders)
        self._settings.remove("catalog_folder")

    def _choose_catalog_folder(self) -> None:
        folders = self._catalog_folders()
        start_dir = folders[-1] if folders else self._settings.value("last_dir", "", type=str)
        folder = QFileDialog.getExistingDirectory(self, "选择要记住的目录", start_dir)
        if folder and self._remember_folders([Path(folder)]):
            self._refresh_catalog()

    def _remember_current_folders(self) -> None:
        self._remember_folders([path for path in self._roots if path.is_dir()])

    def _remember_folders(self, paths: Sequence[Path]) -> bool:
        if not paths:
            return False
        folders = self._catalog_folders()
        known = {Path(folder).resolve() for folder in folders}
        added = 0
        for path in paths:
            resolved = path.resolve()
            if resolved not in known:
                folders.append(str(resolved))
                known.add(resolved)
                added += 1
        if not added:
            self._show_status_message("所选目录已记住", 5000)
            return False
        self._save_catalog_folders(folders)
        self._show_status_message("已记住 {} 个目录".format(added), 5000)
        return True

    def _open_catalog_folder(self, folder: str) -> None:
        path = Path(folder)
        if path.is_dir():
            self._start_scan([path])
        else:
            self._show_status_message("记住的目录不可用：" + folder, 12000)

    def _refresh_catalog(self) -> None:
        paths = [Path(folder) for folder in self._catalog_folders()]
        available = [path for path in paths if path.is_dir()]
        if available:
            self._start_scan(available)
        if len(available) < len(paths):
            missing = [str(path) for path in paths if path not in available]
            self._show_status_message("记住的目录不可用：" + "、".join(missing), 12000)

    def _forget_catalog(self, folder: str) -> None:
        folders = self._catalog_folders()
        folders.remove(folder)
        self._save_catalog_folders(folders)

    def _update_catalog_menu(self) -> None:
        folders = self._catalog_folders()
        self._open_catalog_action.setEnabled(bool(folders))
        for action in self._catalog_entries:
            self._catalog_menu.removeAction(action)
            action.deleteLater()
        self._catalog_entries.clear()
        self._forget_catalog_menu.clear()
        self._forget_catalog_menu.setEnabled(bool(folders))
        if not folders:
            action = QAction("暂无已记住的目录", self._catalog_menu)
            action.setEnabled(False)
            self._catalog_menu.insertAction(self._catalog_separator, action)
            self._catalog_entries.append(action)
        for folder in folders:
            label = folder.replace("&", "&&")
            entry = QAction(label, self._catalog_menu)
            entry.triggered.connect(lambda _checked=False, saved=folder: self._open_catalog_folder(saved))
            self._catalog_menu.insertAction(self._catalog_separator, entry)
            self._catalog_entries.append(entry)
            forget = self._forget_catalog_menu.addAction(label)
            forget.triggered.connect(lambda _checked=False, saved=folder: self._forget_catalog(saved))

    def _rescan(self) -> None:
        if self._roots:
            self._start_scan(list(self._roots))

    def _start_scan(self, roots: Sequence[Path]) -> None:
        roots = [Path(root) for root in roots if Path(root).exists()]
        if not roots:
            return
        self._return_to_library()
        self._scanner.cancel()
        self._roots = list(roots)
        self._settings.setValue("last_dir", str(roots[0]))
        self._drop_area.set_message(_roots_message(roots))

        self._pending.clear()
        self._showing_snapshot = False
        self._moved_out.clear()
        self._error_count = 0
        self._model.clear()
        self._rebuild_tree()
        self._flush_timer.start()
        self._tree_timer.start()
        self._rescan_button.setEnabled(True)
        self._cancel_button.setEnabled(True)
        self._new_catalog_button.setEnabled(False)
        self._progress.setVisible(True)
        self._progress.setRange(0, 0)
        self._scanner.start(roots, self._recursive_action.isChecked())

    def _on_catalog_snapshot(self, entries: list) -> None:
        self._showing_snapshot = True
        self._flush_timer.stop()
        self._tree_timer.stop()
        self._error_count = sum(bool(info.error) for info, _ in entries)
        self._model.add_many([self._video_item(info, thumbnail) for info, thumbnail in entries])
        self._rebuild_tree()
        self._update_status()

    def _on_video_ready(self, info: VideoInfo, thumbnail) -> None:
        self._pending.append((info, thumbnail))
        if info.error and not self._showing_snapshot:
            self._error_count += 1

    def _flush_pending(self) -> None:
        if not self._pending or self._showing_snapshot:
            return
        self._model.add_many([self._video_item(info, thumb) for info, thumb in self._pending])
        self._pending.clear()

    def _video_item(self, info: VideoInfo, thumbnail) -> VideoItem:
        return VideoItem(
            info=info,
            labels=classify.labels_for(info),
            image=thumbnail if not isinstance(thumbnail, Path) else None,
            thumbnail_path=thumbnail if isinstance(thumbnail, Path) else None,
        )

    def _apply_catalog_refresh(self) -> None:
        known = {item.info.path: item for item in self._model.items()}
        updated = []
        for info, thumb in self._pending:
            item = known.get(info.path)
            if item is None or item.info != info:
                item = self._video_item(info, thumb)
            updated.append(item)
        self._error_count = sum(bool(item.info.error) for item in updated)
        if len(updated) != len(known) or any(known.get(item.info.path) is not item for item in updated):
            self._model.replace_all(updated)

    def _on_progress(self, done: int, total: int) -> None:
        if total <= 0:
            self._progress.setRange(0, 0)
        else:
            self._progress.setRange(0, total)
            self._progress.setValue(done)
        self._scan_progress = (done, total)
        self._update_status()

    def _on_scan_finished(self, completed: bool) -> None:
        self._flush_timer.stop()
        self._tree_timer.stop()
        if self._showing_snapshot:
            if completed:
                self._apply_catalog_refresh()
            self._pending.clear()
            self._showing_snapshot = False
        self._flush_pending()
        self._rebuild_tree()
        self._cancel_button.setEnabled(False)
        self._new_catalog_button.setEnabled(completed and any(path.is_dir() for path in self._roots))
        self._progress.setVisible(False)
        self._update_status(finished=True, completed=completed)

    # ------------------------------------------------------------------ 视图

    def _rebuild_tree(self) -> None:
        self._flush_pending()
        dimensions = self._current_dimensions()
        self._tree.rebuild(self._model.items(), dimensions)

    def _current_dimensions(self) -> Tuple[str, ...]:
        return classify.dimensions_for_mode(self._group_combo.currentData())

    def _on_group_changed(self) -> None:
        self._proxy.set_group(self._current_dimensions(), [])
        self._rebuild_tree()
        self._settings.setValue("group_mode", self._group_combo.currentData())

    def _on_category_selected(self, path: List[str]) -> None:
        self._proxy.set_group(self._current_dimensions(), path)
        self._update_status()

    def _on_sort_changed(self) -> None:
        self._model.set_sort_field(self._sort_combo.currentData())
        order = (
            Qt.SortOrder.DescendingOrder
            if self._desc_box.isChecked()
            else Qt.SortOrder.AscendingOrder
        )
        self._proxy.sort(0, order)
        self._settings.setValue("sort_field", self._sort_combo.currentData())
        self._settings.setValue("sort_desc", self._desc_box.isChecked())

    def _on_size_changed(self, index: int) -> None:
        size = config.DISPLAY_SIZES[max(0, min(index, len(config.DISPLAY_SIZES) - 1))]
        self._clear_hover()
        self._apply_display_size(size)
        self._model.drop_pixmap_cache()
        self._settings.setValue("thumb_index", index)

    def _apply_display_size(self, size: Tuple[int, int]) -> None:
        self._delegate.display_size = size
        self._view.setGridSize(item_size(size))
        self._view.doItemsLayout()

    def _on_recursive_toggled(self, checked: bool) -> None:
        self._settings.setValue("recursive", checked)
        if self._roots:
            self._rescan()

    # ------------------------------------------------------------------ 交互

    def _on_double_clicked(self, index) -> None:
        item: Optional[VideoItem] = index.data(ITEM_ROLE)
        if item is None:
            return
        if self._player_mode_action.isChecked():
            self._play_item(item)
            return
        if not reveal.reveal_in_file_manager(item.info.path):
            QMessageBox.warning(self, config.APP_NAME, "文件已不存在或无法打开所在文件夹。")

    def _play_selected(self) -> None:
        current = self._view.currentIndex()
        selection = self._view.selectionModel()
        if current.isValid() and selection.isSelected(current):
            index = current
        else:
            selected = selection.selectedIndexes()
            index = selected[0] if selected else current
        item: Optional[VideoItem] = index.data(ITEM_ROLE) if index.isValid() else None
        if item is None:
            return
        self._play_item(item)

    def _play_item(self, item: VideoItem) -> None:
        self._clear_hover()
        if self._player_mode_action.isChecked():
            self._play_in_app(item)
        elif not reveal.open_file(item.info.path):
            QMessageBox.warning(self, config.APP_NAME, "文件已不存在或没有可用的播放器。")

    def _set_player_mode(self, enabled: bool) -> None:
        self._settings.setValue("builtin_player", enabled)
        if enabled:
            self._show_status_message("选中视频后按空格或双击，即可打开内置播放器", 6000)
        else:
            self._return_to_library()

    def _play_in_app(self, item: VideoItem) -> None:
        if self._player_page is None:
            self._player_page = PlayerPage(self._pages)
            self._player_page.backRequested.connect(self._return_to_library)
            self._player_page.fullscreenRequested.connect(self._toggle_player_fullscreen)
            self._player_page.escapeRequested.connect(self._player_escape)
            self._pages.addWidget(self._player_page)
        selected_rows = self._view.selectionModel().selectedRows()
        selected = [index.data(ITEM_ROLE).info.path for index in sorted(
            selected_rows, key=lambda index: index.row()
        )]
        path = item.info.path
        if len(selected) > 1 and path in selected:
            queue = selected
        else:
            queue = [
                self._proxy.index(row, 0).data(ITEM_ROLE).info.path
                for row in range(self._proxy.rowCount())
            ]
        self._pages.setCurrentWidget(self._player_page)
        self._player_page.set_playlist(list(dict.fromkeys(queue)), path)

    def _toggle_player_fullscreen(self) -> None:
        self.setWindowState(self.windowState() ^ Qt.WindowState.WindowFullScreen)
        self._player_page.set_fullscreen(self.isFullScreen())

    def _player_escape(self) -> None:
        if self.isFullScreen():
            self._toggle_player_fullscreen()
        else:
            self._return_to_library()

    def _return_to_library(self) -> None:
        if self._player_page is None or self._pages.currentWidget() is not self._player_page:
            return
        if self.isFullScreen():
            self._toggle_player_fullscreen()
        self._player_page.release()
        self._pages.setCurrentWidget(self._library_page)
        self._view.setFocus()

    def eventFilter(self, watched: QObject, event: QEvent) -> bool:  # noqa: N802
        kind = event.type()
        if watched is self._view:
            if (
                kind == QEvent.Type.KeyPress
                and event.key() == Qt.Key.Key_Space
                and not event.modifiers() & ~Qt.KeyboardModifier.KeypadModifier
            ):
                if not event.isAutoRepeat():
                    self._play_selected()
                return True
        elif watched is self._view.viewport():
            if kind == QEvent.Type.MouseMove:
                self._set_hover(self._view.indexAt(event.position().toPoint()))
            elif kind == QEvent.Type.Leave:
                self._clear_hover()
            elif kind == QEvent.Type.ToolTip and self._preview_action.isChecked():
                # 视频上方不弹提示，免得挡住预览；移到下方文件名处仍可看详细信息
                index = self._view.indexAt(event.pos())
                if index.isValid() and self._delegate.thumbnail_rect(
                    self._view.visualRect(index)
                ).contains(event.pos()):
                    return True
        return super().eventFilter(watched, event)

    def _set_hover(self, index) -> None:
        if index.isValid() and QPersistentModelIndex(index) == self._hover_index:
            return
        self._clear_hover()
        if not index.isValid() or not self._preview_action.isChecked() or self._moving:
            return
        self._hover_index = QPersistentModelIndex(index)
        self._hover_timer.start()

    def _clear_hover(self) -> None:
        self._hover_timer.stop()
        self._preview.stop()
        self._delegate.clear_preview()
        if self._hover_index.isValid():
            self._view.viewport().update(self._view.visualRect(self._hover_index))
        self._hover_index = QPersistentModelIndex()

    def _refresh_hover(self) -> None:
        """滚动或列表变化后，光标下的缩略图可能换了。"""
        viewport = self._view.viewport()
        position = viewport.mapFromGlobal(QCursor.pos())
        if viewport.rect().contains(position):
            self._set_hover(self._view.indexAt(position))
        else:
            self._clear_hover()

    def _start_preview(self) -> None:
        if not self._hover_index.isValid() or not self.isActiveWindow():
            return
        item: Optional[VideoItem] = self._hover_index.data(ITEM_ROLE)
        if item is None or item.info.error:
            return
        self._preview.start(item.info, self._delegate.display_size)

    def _on_preview_frame(self, token: int, path: Path, image, progress: float) -> None:
        if token != self._preview.token or not self._hover_index.isValid():
            return
        item: Optional[VideoItem] = self._hover_index.data(ITEM_ROLE)
        if item is None or item.info.path != path:
            return
        self._delegate.set_preview(path, image, progress)
        self._view.viewport().update(self._view.visualRect(self._hover_index))

    def _on_preview_toggled(self, checked: bool) -> None:
        self._settings.setValue("hover_preview", checked)
        if not checked:
            self._clear_hover()

    def _selected_items(self) -> List[VideoItem]:
        items = []
        for index in self._view.selectionModel().selectedIndexes():
            item = index.data(ITEM_ROLE)
            if item is not None:
                items.append(item)
        return items

    def _on_selection_changed(self, *_args) -> None:
        items = self._selected_items()
        if len(items) == 1:
            info = items[0].info
            labels = items[0].labels
            self._detail_label.setText(
                "{}　|　{}　|　{}　|　{}×{} {}　|　{}　|　{}".format(
                    info.name,
                    classify.format_duration(info.duration),
                    labels.fps,
                    info.width or 0,
                    info.height or 0,
                    labels.orientation,
                    classify.format_size(info.size_bytes),
                    labels.audio,
                )
            )
        elif items:
            total = sum(item.info.size_bytes for item in items)
            self._detail_label.setText(
                "已选 {} 个，共 {}".format(len(items), classify.format_size(total))
            )
        else:
            self._detail_label.setText("")
        self._move_button.setEnabled(bool(items))

    def _show_context_menu(self, position) -> None:
        index = self._view.indexAt(position)
        item: Optional[VideoItem] = index.data(ITEM_ROLE) if index.isValid() else None
        menu = QMenu(self)
        locate_action = menu.addAction("定位到文件夹（双击）")
        play_text = "在软件内播放（空格）" if self._player_mode_action.isChecked() else "用默认播放器打开（空格）"
        play_action = menu.addAction(play_text)
        menu.addSeparator()
        copy_path_action = menu.addAction("复制完整路径")
        copy_name_action = menu.addAction("复制文件名")
        for action in (locate_action, play_action, copy_path_action, copy_name_action):
            action.setEnabled(item is not None)
        menu.addSeparator()
        move_menu = menu.addMenu("移动到（Ctrl+M）")
        self._mover.populate_menu(move_menu)
        move_menu.setEnabled(bool(self._selected_items()))

        chosen = menu.exec(self._view.viewport().mapToGlobal(position))
        if chosen is None or item is None:
            return
        if chosen is locate_action:
            reveal.reveal_in_file_manager(item.info.path)
        elif chosen is play_action:
            self._play_item(item)
        elif chosen is copy_path_action:
            QGuiApplication.clipboard().setText(str(item.info.path))
        elif chosen is copy_name_action:
            QGuiApplication.clipboard().setText(item.info.name)

    # ------------------------------------------------------------------ 移动

    def _prepare_move(self) -> bool:
        if self._scanner.is_running:
            QMessageBox.information(
                self, config.APP_NAME, "正在扫描，请等扫描结束或点「停止」后再移动。"
            )
            return False
        self._moving = True
        # 预览线程开着文件时，Windows 不允许移动它
        self._clear_hover()
        self._preview.shutdown(2.0)
        return True

    def _finish_move(self) -> None:
        self._moving = False

    def _on_files_moved(self, pairs: List[Tuple[Path, Path]]) -> None:
        recursive = self._recursive_action.isChecked()
        in_model = {id(item) for item in self._model.items()}
        by_path = dict(self._moved_out)
        by_path.update({mover.path_key(item.info.path): item for item in self._model.items()})
        changed: List[VideoItem] = []
        removed: List[VideoItem] = []
        restored: List[VideoItem] = []
        for source, target in pairs:
            item = by_path.get(mover.path_key(source))
            if item is None:
                continue
            self._moved_out.pop(mover.path_key(source), None)
            item.info.path = target
            self._cache.store(item.info, item.thumbnail_path or item.image)
            keep = mover.is_under_roots(target, self._roots, recursive)
            if not keep:
                self._moved_out[mover.path_key(target)] = item
            if id(item) in in_model:
                (changed if keep else removed).append(item)
            elif keep:
                restored.append(item)
        self._model.refresh_items(changed)
        self._model.remove_items(removed)
        self._model.add_many(restored)
        self._rebuild_tree()
        self._update_status()
        self._on_selection_changed()

    def dragEnterEvent(self, event: QDragEnterEvent) -> None:  # noqa: N802
        if paths_from_mime(event.mimeData()):
            event.acceptProposedAction()

    def dropEvent(self, event: QDropEvent) -> None:  # noqa: N802
        paths = paths_from_mime(event.mimeData())
        if paths:
            event.acceptProposedAction()
            self._start_scan(paths)

    # ------------------------------------------------------------------ 杂项

    def _update_status(self, finished: bool = False, completed: bool = True) -> None:
        total_items = self._model.rowCount()
        shown = self._proxy.rowCount()
        done, discovered = self._scan_progress
        if self._scanner.is_running:
            prefix = "正在刷新… {}/{}".format(done, discovered)
        elif finished:
            prefix = "完成，共 {} 个视频".format(total_items) if completed else "已停止"
        elif total_items:
            prefix = "共 {} 个视频".format(total_items)
        else:
            prefix = "请选择或拖入一个文件夹"
        parts = [prefix]
        if total_items:
            parts.append("当前显示 {} 个".format(shown))
        if self._error_count:
            parts.append("{} 个无法识别".format(self._error_count))
        if not probe.FFPROBE:
            parts.append("未检测到 ffprobe（已使用内置解码器）")
        if not probe.can_measure_silence():
            parts.append("缺少 PyAV，无法识别静音音轨")
        self._status_text = "　·　".join(parts)
        if not self._status_timer.isActive():
            self._show_scan_status()

    def _show_status_message(self, text: str, timeout_ms: int) -> None:
        self._status_timer.start(timeout_ms)
        self.statusBar().showMessage(text)

    def _show_scan_status(self) -> None:
        self.statusBar().showMessage(self._status_text)

    def _open_cache_folder(self) -> None:
        folder = self._cache.root
        try:
            folder.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            QMessageBox.warning(self, config.APP_NAME, f"无法创建缓存文件夹：{exc}")
            return
        if not QDesktopServices.openUrl(QUrl.fromLocalFile(str(folder))):
            QMessageBox.warning(self, config.APP_NAME, f"无法打开缓存文件夹：{folder}")

    def _clear_cache(self) -> None:
        self._cache.clear()
        QMessageBox.information(self, config.APP_NAME, "缩略图缓存已清空。")

    def _show_about(self) -> None:
        ffprobe_path, ffmpeg_path = probe.backend_summary()
        QMessageBox.information(
            self,
            config.APP_NAME,
            "<b>{}</b><br><br>"
            "按时长 / 帧率 / 分辨率 / 有无声音 / 修改日期给视频分组。鼠标停在缩略图上自动预览，"
            "选中后按空格播放。在「视图」中可切换内置播放器模式；"
            "多选后可用「移动到」整理到别的文件夹（Ctrl+Z 撤销）。<br><br>"
            "ffprobe：{}<br>ffmpeg：{}<br>静音识别：{}".format(
                config.APP_NAME,
                ffprobe_path or "未安装（使用内置解码器）",
                ffmpeg_path or "未安装",
                probe.silence_backend(),
            ),
        )

    def _restore_settings(self) -> None:
        geometry = self._settings.value("geometry")
        if geometry is not None:
            self.restoreGeometry(geometry)
        recursive = self._settings.value("recursive", True, type=bool)
        self._recursive_action.blockSignals(True)
        self._recursive_action.setChecked(recursive)
        self._recursive_action.blockSignals(False)

        group_mode = self._settings.value("group_mode", classify.GROUP_MODES[0][0])
        index = self._group_combo.findData(group_mode)
        self._group_combo.setCurrentIndex(index if index >= 0 else 0)

        sort_field = self._settings.value("sort_field", "name")
        sort_index = self._sort_combo.findData(sort_field)
        self._sort_combo.setCurrentIndex(sort_index if sort_index >= 0 else 0)
        self._desc_box.setChecked(self._settings.value("sort_desc", False, type=bool))

        self._preview_action.setChecked(self._settings.value("hover_preview", True, type=bool))
        with QSignalBlocker(self._player_mode_action):
            self._player_mode_action.setChecked(self._settings.value("builtin_player", False, type=bool))

        thumb_index = self._settings.value("thumb_index", config.DEFAULT_DISPLAY_INDEX, type=int)
        self._size_slider.setValue(max(0, min(thumb_index, len(config.DISPLAY_SIZES) - 1)))

        self._proxy.set_group(self._current_dimensions(), [])
        self._model.set_sort_field(self._sort_combo.currentData())
        self._on_sort_changed()

    def changeEvent(self, event) -> None:  # noqa: N802
        if event.type() == QEvent.Type.ActivationChange and not self.isActiveWindow():
            self._clear_hover()
        super().changeEvent(event)

    def closeEvent(self, event) -> None:  # noqa: N802
        self._return_to_library()
        self._settings.setValue("geometry", self.saveGeometry())
        self._status_timer.stop()
        self._flush_timer.stop()
        self._tree_timer.stop()
        self._hover_timer.stop()
        self._preview.shutdown()
        self._scanner.wait_for_shutdown()
        super().closeEvent(event)


def _roots_message(roots: Sequence[Path]) -> str:
    if len(roots) == 1:
        return "当前文件夹：{}".format(roots[0])
    return "已选择 {} 个位置：{} 等".format(len(roots), roots[0].name)
