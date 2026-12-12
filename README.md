# fakepodnano-renew

面向 FAKE_POD_NANO（ESP32-S3、CS43131、460×460 AMOLED）的播放器固件与配套工程。支持 TF 卡本地播放、USB DAC 和 LVGL 触控界面。

## 界面截图

以下截图由 Windows 模拟器使用当前固件的 LVGL 界面以 460×460 原始分辨率渲染。

| 首页 | 播放页 |
| --- | --- |
| ![播放器首页](docs/screenshots/home.png) | ![歌曲播放页](docs/screenshots/player.png) |

| TF 卡音乐库 | 系统设置 |
| --- | --- |
| ![TF 卡音乐库](docs/screenshots/files.png) | ![系统设置](docs/screenshots/settings.png) |

## 当前功能

- 首页突出当前曲目与封面，底部可进入音乐目录、USB 模式和系统设置。播放页使用玻璃风格的控制栏，显示进度、播放状态和音频格式。
- LCD 使用 80 MHz QSPI 和双 DMA 缓冲，减少连续滚动时的等待。设置页和文件列表使用轻量绘制。
- 本地文件浏览支持 WAV、FLAC、MP3、AAC/M4A 和 DSF/DSD 扩展名。无 TF 卡时，可以在设置里的均衡器区域播放约 16 秒的内置试听曲《Night Line》。

## 音乐库与触屏操作

- 文件夹在前，音频文件在后。两组都按名称排序，依次为数字、英文、汉字、其他字符。英文忽略大小写，连续数字按数值比较，例如 `Track 2` 排在 `Track 10` 前。汉字按单字拼音顺序排列，多音字不根据上下文消歧。
- 路径右侧显示当前目录的曲目总数。整个目录按同一顺序分页，每页最多 100 项，右上角可翻页。长按查看完整文件名，松开不会播放。
- 顺序播放、上一首和下一首都跟随当前目录中的歌曲顺序，支持跨页和首尾循环。开机从根目录按相同规则选取第一首。随机播放和单曲循环保留原有行为。
- 在播放页的封面及左右留白区域内滑动，上滑加音量、下滑减音量，左滑下一曲、右滑上一曲。手指离开这片区域会取消手势。
- 进度条支持点按和横向拖动。返回键和底部按钮只接受轻点，明显拖动会取消点击。

## 按键与熄屏

| 操作 | 上键（GPIO48） | 下键（GPIO0） |
| --- | --- | --- |
| 单击 | 音量加 5 个百分点 | 音量减 5 个百分点 |
| 双击 | 下一曲 | 立即熄屏 |
| 长按后松开 | 1.5 秒进入 USB DAC | 2.5 秒进入深度睡眠 |

默认无操作 30 秒自动熄屏，设置页可选 30 秒、1 分钟、3 分钟或常亮，亮度和熄屏时间会保存。常亮时仍可双击下键手动熄屏。

熄屏时继续播放，暂停屏幕刷新和体感控制。轻触屏幕或按任一键唤醒，第一次操作只点亮屏幕。深度睡眠会停止播放，需按下键重新开机。

## 中文显示

首页、播放页和文件列表优先使用原界面字体，缺字时共用一份 16×16 点阵字库。包含基本区汉字、扩展 A、兼容汉字、假名和常用全角标点，未覆盖扩展 B 及以上汉字和全部 emoji。后备字形与界面字体的粗细可能不同。

固件已包含字库，无需放入 TF 卡。需要重新生成时，下载 [GNU Unifont 17.0.03](https://unifoundry.com/pub/unifont/unifont-17.0.03/font-builds/unifont-17.0.03.hex.gz)，运行 `python design_ref/gen_cjk_fallback.py unifont-17.0.03.hex.gz`。参见[字库授权说明](firmware/main/ui/fonts/Unifont-OFL.txt)。

## 音频规格

| 输入 | 支持范围 |
| --- | --- |
| 本地 PCM | 32、44.1、48、88.2、96、176.4、192、352.8、384 kHz。整数 WAV 支持 16、24、32 位，含 PCM 类型的 WAVE_FORMAT_EXTENSIBLE。其他格式受各自解码器限制。 |
| 本地 DSF | DSD64 单声道或双声道，经 176.4 kHz DoP 送入 CS43131，绕过均衡器。DSD128 仍属实验功能，实机有间歇性速率告警。 |
| USB DAC | UAC2 立体声 PCM，44.1、48、88.2、96 kHz，提供 24 位和 32 位两档，均使用 32 位传输槽。 |

I²S 固定双声道 32 位槽，未列出的 PCM 采样率会重采样到 48 kHz。384 kHz / 32 位立体声每秒需要传输 3.072 MB 音频数据，超过 ESP32-S3 原生全速 USB 的带宽。高采样率本地播放需要 TF 卡持续供数，当前 384 kHz WAV 和 DSD64 的实机短测使用内存中的音频文件。

## 音乐与封面

可把多首歌放在 TF 卡的同一个 `music` 文件夹里。每首歌可以有独立封面，也可以共用目录封面。

```text
music/
├── 晴天.flac
├── 晴天.png
├── 七里香.mp3
└── cover.jpg
```

播放器依次查找内嵌封面、歌曲同名图片，再查找歌曲所在目录的 `cover`、`folder`、`albumart`、`album` 和 `front`。每个外部名称按 `.jpg`、`.png`、`.jpeg` 查找。没有可解码的图片时显示默认山湖封面。在这个示例中，若两首歌都没有内嵌封面，《晴天》使用 `晴天.png`，《七里香》使用 `cover.jpg`。

首页和播放页使用所选封面生成背景配色与倒影。封面可用常规非渐进式 JPEG 或 PNG。为了控制解码内存，建议使用约 600×600 的 PNG。

## 目录

| 路径 | 说明 |
|------|------|
| `firmware/` | ESP-IDF 主固件工程 |
| `sim/` | Windows 下的 LVGL 页面预览和封面回归检查 |
| `src_oshwhub/` | 立创开源参考/移植源码 |
| `web_ble_sync/` | Web / BLE 同步相关 |
| `prototype/` | 原型与实验 |
| `CONFIG_TABLE.md` / `PINS_CONFIRMED.md` | 配置与引脚文档 |
| `REWRITE_PLAN.md` / `UI_DESIGN_SPEC.md` | 重写方案与 UI 规范 |
| `IMPLEMENTATION_STATUS.md` | 实现记录、使用说明与已知限制 |

## 环境

使用 [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) 5.5 系列。本版在 5.5.5 下构建。安装并加载 ESP-IDF 环境后运行以下命令。

```bash
cd firmware
idf.py build
```

设备已采用本工程的分区表时，可运行 `idf.py -p <PORT> flash monitor`。从原厂固件迁移前，请先备份并核对设备的分区布局和目标应用分区。

Windows 模拟器需要 PowerShell 7、MSVC、CMake 和 Ninja。在仓库根目录运行：

```powershell
pwsh -File sim/render.ps1 -View all,about -ContactSheet
pwsh -File sim/check_covers.ps1
```

## 许可证

各子目录与 `managed_components` 内组件遵循其各自 LICENSE；使用前请阅读对应声明。
