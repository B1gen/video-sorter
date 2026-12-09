## VideoSorter 2.0.0

* 使用 C++20 和 Qt 重写，视频识别直接调用 FFmpeg 解码库。
* SQLite 索引保存已经识别的视频。重新打开目录时先显示已有列表，再在后台核对变化。
* 内置播放器保留单击播放或暂停、双击全屏，以及播放和暂停状态下的拖动预览。
* 换上新的 VideoSorter 图标，应用窗口和 Windows EXE 都使用新图标。

下载 **Windows x64 ZIP**，解压后运行 `VideoSorterNative.exe`。新版会尝试读取旧版已记住的目录，并在首次扫描时建立自己的索引。
