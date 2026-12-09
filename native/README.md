# VideoSorter C++ 原生版

这是独立的 C++20 实现，主界面、扫描、索引、分类、播放器和文件移动均在原生程序中运行。使用 Qt 6 Widgets 和 Multimedia、FFmpeg 解码库及 SQLite。现有 Python 版可继续作为功能和性能对照。

## Windows 下载

下载 Windows x64 的 `VideoSorter.exe` 后直接双击。首次启动时，EXE 会将组件放入 `%LOCALAPPDATA%\VideoSorter\Runtime` 下的版本目录，后续启动会复用这些组件。原生版使用单独的缓存和设置，首次打开目录会建立新索引，识别结果会分批显示，并尝试读取旧版保存的目录列表。

正常启动时显示空白页。通过拖入文件、选择文件夹或点击保存的目录打开视频库。已有索引时先从 SQLite 读取列表，后台再核对文件大小和修改时间。只有新增或改变的文件进入并行解码队列。缩略图按可见范围读取。可用「视图 → 内置播放器模式」开启主窗口内播放。

## 从源码构建

需要 C++20 编译器、CMake 3.21+、Qt 6.8+（Widgets、Concurrent、Sql、Multimedia、MultimediaWidgets，含 SQLite 驱动和用于 WebP 缩略图的 Qt Image Formats 插件），以及 FFmpeg 7 或更新版本的开发头文件和链接库（avformat、avcodec、avutil、swscale）。Linux 上可通过 pkg-config 发现 FFmpeg；也可在 CMake 中指定 `FFMPEG_ROOT`。

Linux（Debian 13 的开发包对应 `qt6-base-dev`、`qt6-multimedia-dev`、`qt6-image-formats-plugins`、`libqt6sql6-sqlite`、`libavformat-dev`、`libavcodec-dev`、`libavutil-dev`、`libswscale-dev`）：

```sh
cmake -S native -B build-native -DCMAKE_BUILD_TYPE=Release
cmake --build build-native --parallel
ctest --test-dir build-native --output-on-failure
./build-native/VideoSorterNative
```

Windows 可用与你的 Qt 套件匹配的 MSVC 或 MinGW。在相应开发者终端中运行：

```powershell
cmake -S native -B build-native-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:/Qt/6.8.3/mingw_64" -DFFMPEG_ROOT="C:/ffmpeg"
cmake --build build-native-win --parallel
ctest --test-dir build-native-win --output-on-failure
```

Windows 分发时，先用 Qt 的 `windeployqt` 部署 Qt DLL、插件和匹配的 FFmpeg DLL，再用 [portable.nsi](resources/portable.nsi) 打包成单个 EXE。GitHub Actions 会验证首次启动和再次启动。

## 验证和计时

```sh
QT_QPA_PLATFORM=offscreen ./build-native/VideoSorterNative --self-test /path/to/sample.mp4
QT_QPA_PLATFORM=offscreen ./build-native/VideoSorterNative --scan-report --cache-dir /path/to/test-index /path/to/videos
```

自检使用临时目录验证索引快照、新增、修改、删除和取消。给自检传一个至少 1.6 秒的本地视频可额外验证实际解码和播放／暂停时的拖动预览。连续运行同一个扫描计时命令，首次建立索引，第二次复用索引。JSON 中 `snapshot_ms` 是已有列表从磁盘读出的时间，`total_ms` 是完整扫描时间。两个值都不包含界面绘制时间。

同一台 Linux 测试机，同一批 300 个两秒 H.264 视频（100 个有声、100 个静音、100 个无音轨）。Python 对照为 v1.7.8，测量其扫描控制器的开始到完成：

| 操作 | Python | C++ |
| --- | ---: | ---: |
| 首次分析 | 12.20 秒 | 0.51 秒 |
| 已有索引后核对全目录 | 105 毫秒 | 6.3 毫秒 |

已有列表从磁盘读出，两版在这组小样本上都约为 5 毫秒。实际性能取决于盘速、视频编码和文件分布。
