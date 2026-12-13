# ESP32-S3 音乐播放器 / 录音笔 —— 项目接手文档

> 目标读者：刚接触 ESP-IDF、第一次拿到这个仓库的同事。
> 读完并按第 2、3、13 章走一遍，你应该能独立编译、烧录、改功能、定位问题。

---

## 1. 这个项目是什么

一块**正点原子 DNESP32S3 开发板**，做成一台"桌面小音响 + 录音笔 + 相机 + 网盘"的多功能设备。

### 1.1 已实现功能（全部可运行）

| 功能 | 说明 |
|---|---|
| 音乐播放 | TF 卡 `/music` 下的 **WAV（PCM 16/24/32bit，单/双声道，任意采样率）** 与 **MP3** |
| 录音笔 | 44.1kHz/16bit/双声道 WAV，存 `/record`，支持列表回放与删除 |
| 播放控制 | 列表循环 / 单曲循环 / 随机；音量 0~30；进度条与时长 |
| 设置持久化 | 音量、播放模式、输出通道、主题、自动主题、摇一摇切歌、按键音 → AT24C02 EEPROM |
| 输出通道 | 喇叭 / 耳机 / 两者同时（ES8388 OUT2 / OUT1） |
| 中英界面 | LVGL 8.3 图形界面，横屏 320×240，**界面文本统一英文** |
| 按键交互 | 板载 KEY0~KEY3（经 XL9555 扩展 IO）+ BOOT 键 |
| 环境光自动主题 | AP3216C 光照值切换暗/亮主题 |
| 摇一摇切歌 | QMA6100P 加速度突变检测 |
| 状态指示 | 板载 LED：录音常亮 / 播放慢闪 / 待机熄灭；按键音经 XL9555 BEEP |
| 相册 | 浏览 `/photo` 下 JPEG，解码后直接绘到 LCD |
| 拍照 | OV 系列摄像头，VGA JPEG 存 `/photo/IMG_日期_时间.jpg` |
| USB U 盘 | TinyUSB MSC，把 TF 卡裸扇区暴露给电脑 |
| USB 声卡 | TinyUSB UAC1，电脑把设备识别成扬声器（48kHz/16bit/双声道） |
| WiFi 网页 | STA 连路由器（15s 超时回落 SoftAP），网页端浏览/播放/上传/删除文件、改全部设置、配 WiFi |
| BLE 遥控 | NimBLE 自定义 GATT 服务，手机 App 写命令控制播放 |
| 时间 | 无电池 RTC，上电默认 2026-01-01 12:00，WiFi 连通后 SNTP 校时 |

### 1.2 技术栈

- ESP-IDF **v5.1.2**，target `esp32s3`
- FreeRTOS 多任务 + 队列消息（业务层不跨任务直接操作硬件）
- LVGL **8.3.10**（Kconfig 方式集成，`components/LVGL`）
- FatFs（`esp_vfs_fat`，挂载点 `0:`）
- esp-libhelix-mp3（`chmorgan/esp-libhelix-mp3`）做 MP3 解码
- esp_tinyusb（`espressif/esp_tinyusb`）+ 手写 UAC1 描述符
- NimBLE、esp_http_server、esp_camera

---

## 2. 开发环境搭建（一次性）

### 2.1 依赖

| 项 | 本机实际路径（按需替换） |
|---|---|
| ESP-IDF | `D:\Software\Espressif\frameworks\esp-idf-v5.1.2` |
| IDF Python | `D:\Software\Espressif\tools\idf-python\3.11.2` |
| 串口 | 设备为 **COM8**（见 `.vscode/settings.json`），插拔后会变 |

> 注意：IDF 自带的 Python 是 **3.11**。如果装了 3.12 的 venv，`idf.py` 会报 `Cannot import module "click"`。

### 2.2 每次开新终端都要做的初始化

```powershell
$env:PATH = 'D:\Software\Espressif\tools\idf-python\3.11.2;' + $env:PATH
$env:IDF_COMPONENT_CACHE_PATH = 'd:\WorkBench\ESP_Project\LED\.component_cache'
& 'D:\Software\Espressif\frameworks\esp-idf-v5.1.2\export.ps1' | Out-Null
```

- `IDF_COMPONENT_CACHE_PATH` 必须指向仓库内目录，否则组件下载会 `PermissionError: WinError 5`。
- 组件只在**首次构建**时下载，之后离线可编译。

### 2.3 编译 / 烧录 / 看日志

```powershell
# 编译（必须 --no-ccache：本机 ccache 在沙箱环境不可用，会卡住）
idf.py --no-ccache build

# 烧录 + 监视
idf.py --no-ccache -p COM8 flash monitor

# 只烧录
idf.py --no-ccache -p COM8 flash
```

`Ctrl+]` 退出 monitor。

### 2.4 烧录失败的通用处理

现象：`Failed to connect to ESP32-S3: No serial data received` / `COM8 不存在`

1. 重新插拔 USB 线，确认设备管理器里的 COM 号（可能从 COM8 变成 COM9）。
2. 仍是失败：**按住 BOOT 键 → 点一下 RST → 松开 BOOT**，手动进入下载模式再烧。
3. 若串口被 monitor 占用，先关掉 monitor。

---

## 3. 五条必须知道的工程约束（踩过坑，别重复踩）

1. **`sdkconfig.defaults` 里只能写纯 ASCII 注释。**
   本机代码页是 GBK，`kconfgen` 用 GBK 解码该文件，出现中文就 `UnicodeDecodeError` 导致构建失败。
   （其他 `.c/.h` 文件里的中文注释没有任何问题。）

2. **DRAM 极度紧张。** 开了 WiFi + BLE + LVGL + TinyUSB，internal RAM 几乎用满。已经为此做了这些妥协，**不要随手改回去**：
   - WiFi/LWIP 缓冲进 PSRAM：`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`
   - LVGL 用标准 malloc：`CONFIG_LV_MEM_CUSTOM=y`
   - 关 mbedTLS 硬件 AES/SHA/MPI（硬件实现要 DMA 能力内部 RAM，会 `Failed to allocate buf memory` 后崩）
   - 关 WPA3、关 AMPDU、缩小 WiFi 收发缓冲
   - LCD 发送缓冲从 320×240×2 缩到 15KB（`LCD_BUF_SIZE`）
   新增功能若申请较大内存，请用 `heap_caps_malloc(size, MALLOC_CAP_SPIRAM)`。

3. **`sdkconfig` 是生成物但已入库**，与 `sdkconfig.defaults` 双份维护。
   改 Kconfig 项时**两边都要改**，否则 `idf.py menuconfig` 或删 build 目录后会回退。

4. **`sdkconfig.defaults` 与 `sdkconfig` 中已被 idf.py 覆盖过的项，以 `sdkconfig` 实际值为准**，改完一定 `idf.py --no-ccache reconfigure` 或删 `sdkconfig` 重新生成。

5. **界面文本一律英文 ASCII。** 原因：`CONFIG_FATFS_CODEPAGE_437` 下中文文件名读出来是 UTF-8 字节流，LVGL 内置字体不含中文，直接塞进 label 会显示乱码。所有列表项都经过 `ui_safe_text()` 转成 `?`，这是**预期行为**，不是 bug。

---

## 4. 工程结构

```
LED/
├── CMakeLists.txt              # 顶层，含 UAC 编译宏注入（关键，见 6.11）
├── sdkconfig / sdkconfig.defaults   # 双份配置，见第 3 章
├── partitions-16MiB.csv        # 16MB Flash 分区表
├── main/main.c                 # 唯一的 app_main：所有模块初始化顺序都在这里
├── docs/ONBOARDING.md          # 本文档
├── components/
│   ├── BSP/                    # 正点原子官方驱动（移植自 v5.1.2 例程，改动见 4.2）
│   ├── LVGL/                   # LVGL 8.3.10 源码（勿改）
│   └── mod/                    # ★ 本项目全部业务代码，日常只改这里
└── managed_components/         # idf.py 自动下载的第三方组件（勿改）
```

### 4.1 `components/mod/`：业务层（你 95% 的时间在这里）

| 文件 | 职责 |
|---|---|
| `mod_audio.c/h` | 音频引擎：WAV 解析与播放、MP3 解码、录音、音量、输出通道、I2S/ES8388 配置 |
| `mod_storage.c/h` | FatFs 挂载、目录扫描、删除/新建文件、录音与照片命名 |
| `mod_settings.c/h` | 参数结构体 + AT24C02 读写 + CRC 校验 + 恢复默认 |
| `mod_ui.c/h` | LVGL 全部界面、页面栈、按键事件分发、远程控制队列处理 |
| `mod_input.c/h` | 按键扫描（10ms）与长短按判定（700ms），投递事件队列 |
| `mod_sensor.c/h` | QMA6100P 摇一摇检测、LED 状态灯、蜂鸣器响一声 |
| `mod_photo.c/h` | 摄像头初始化/拍照存 JPEG/JPEG 解码显示到 LCD |
| `mod_net.c/h` | WiFi STA/SoftAP、SNTP、内嵌网页与 HTTP API |
| `mod_ble.c/h` | NimBLE 外设、自定义 GATT 服务、命令解析 |
| `mod_usb.c/h` | TinyUSB MSC（U 盘） |
| `mod_uac.c/h` | TinyUSB UAC1（USB 声卡） |

**依赖方向**：`mod_ui` → 调用其它所有 mod；其它 mod 互不直接调用 UI，只通过 `mod_ui_remote()` 反向通知。
`mod_*` 可以调用 `BSP/*`，**BSP 不允许反向依赖 mod**。

### 4.2 BSP 中我们改过的部分（重建 BSP 时要注意保留）

| 文件 | 改动 |
|---|---|
| `LCD/lcd.h` `LCD/lcd.c` | `lcd_buf` 由 150KB 静态数组改为 15KB 分块缓冲；`lcd_color_fill()` 重写为按像素总数正确分块 |
| `CAMERA/camera.c` | `camera_show()` 改为分块 memcpy + `lcd_write_data`，避免溢出 LCD 缓冲 |
| `I2S/i2s.c` | `I2S_CONFIG_DEFAULT()` 增加 `I2S_MODE_RX`（支持录音） |
| `SDIO/spi_sdcard.c` | 与 LCD 共用 SPI2，通过独立 CS(GPIO2) 复用总线 |

---

## 5. 运行时架构

### 5.1 初始化顺序（`main/main.c`，顺序不能乱）

```
NVS 初始化（失败则擦除重建）
→ LED / KEY(板载独立引脚) / I2C0 / SPI2 / XL9555 / AT24C02 / AP3216C / QMA6100P
→ ES8388 配置（DAC 开、ADC 关、喇叭功放先关） + I2S 初始化
→ LCD 初始化并清屏
→ RTC 读取（年份 < 2024 则设为 2026-01-01 12:00）
→ mod_settings_init()     读 EEPROM 参数并应用
→ mod_storage_init()      挂载 TF 卡（失败仅提示，不重启）
→ mod_audio_init()        创建音频任务
→ mod_input_init()        创建按键任务
→ mod_sensor_init()       创建传感器任务，注册摇一摇回调
→ mod_usb_init() / mod_net_init() / mod_ble_init()
→ mod_ui_init()           最后启动界面（远程队列必须已就绪）
```

### 5.2 任务一览

| 任务 | 优先级 | 栈 | 做什么 |
|---|---|---|---|
| `app_main` | 1 | 5KB(`CONFIG_ESP_MAIN_TASK_STACK_SIZE`) | 初始化后退出 |
| `audio_task` | 6 | 8KB | 读文件 → 解码/重采样 → 写 I2S；处理播放/暂停/停止/录音命令 |
| `ui_task` | 3 | 12KB | `lv_timer_handler()` + 按键事件 + 远程命令队列 |
| `input_task` | 4 | 3KB | 10ms 扫描按键，入队 |
| `sensor_task` | 2 | 4KB | 100ms 读加速度、控制 LED |
| `httpd` | - | 6KB | esp_http_server 自带任务 |
| `mod_uac` | - | 见 `UAC_TASK_STACK` | USB 声卡数据搬运（仅声卡模式存在） |
| NimBLE host / TinyUSB | - | 组件自带 | - |

### 5.3 三条控制通路（都最终汇到 UI 任务或音频引擎）

```
板载按键 → mod_input(事件队列) ─┐
网页 /api /play /set          ─┼→ mod_ui_remote()/mod_ui_remote_play() → UI 队列 → 统一处理
BLE 特征写入                  ─┘
```

这样做的原因：LVGL **不是线程安全的**，所有界面操作必须在 `ui_task` 里做；其它任务只能投递消息。

### 5.4 音频数据流

```
播放：FatFs f_read → (WAV: 解析头 → 24/32bit 转 16bit、单声道复制为双声道)
                    (MP3: helix 解码 → 16bit PCM)
     → i2s_channel_write → ES8388(DAC) → OUT1 耳机 / OUT2 喇叭功放(SPK_EN)

录音：ES8388(ADC) → i2s_channel_read → 写 WAV 头 + PCM 到 /record/REC_*.wav
     （录音期间关喇叭功放，防啸叫）
USB 声卡：TinyUSB ISO OUT → 环形缓冲(整帧对齐) → i2s_channel_write → ES8388
```

**统一 16bit 输出**是刻意设计：ES8388 在此板上按 16bit 模式配置最稳定，所以 24/32bit 源在软件里换算，而不是改 I2S 位宽。

---

## 6. 各模块要点（读代码时的路标）

### 6.1 音频 `mod_audio.c`（最复杂，务必先读）

- 状态机：`IDLE / PLAYING / PAUSED / RECORDING`，`mod_audio_state()` 查询。
- 播放是**异步**的：`mod_audio_play(path)` 只投递命令，立刻返回。
- 播放结束通过 `mod_audio_take_eof()` **一次性事件**通知 UI（读取后自动清零），UI 据此切下一首/循环。
- WAV 支持：`fmt==1(PCM)`，`bits ∈ {16,24,32}`，`channels ∈ {1,2}`，采样率任意（96k 也可）。
- MP3：helix 需要自己攒够一整帧；`AUDIO_MP3_MAX_FRAME=1500` 是单帧上限。**总时长是按首帧码率估算的**，VBR 文件进度条会有偏差。
- 音量 0~30 同时写 ES8388 耳机与喇叭音量寄存器。
- 输出通道：`mod_audio_apply_output_route()`，改动设置后立刻调用即可热生效。
- USB 声卡/U 盘模式下会禁止本地播放与录音（互斥）。

### 6.2 存储 `mod_storage.c`

- 挂载点固定 `0:`，目录约定：`0:/music`、`0:/record`、`0:/photo`、`0:/picture`。
- 扫描接口 `mod_storage_scan_xxx(files, max)` 返回条目数，按扩展名过滤，最多 `MOD_FILE_MAX_NUM=16`。
- 文件名 64 字节、路径 96 字节（**拼接请用 `strcpy/strcat`，用 `snprintf` 会触发 `-Wformat-truncation` 编译错误**）。
- 新增文件命名：`REC_YYYYMMDD_HHMMSS.wav` / `IMG_YYYYMMDD_HHMMSS.jpg`，重名自动加序号。

### 6.3 设置 `mod_settings.c`

```c
typedef struct {
    uint32_t magic;      // 0x4D504C31 ("MPL1")
    uint8_t  volume;     // 0~30
    uint8_t  play_mode;  // 0 列表 / 1 单曲 / 2 随机
    uint8_t  theme;      // 0 暗 / 1 亮
    uint8_t  auto_theme; // 1 环境光自动
    uint8_t  shake_next; // 1 摇一摇切歌
    uint8_t  key_beep;   // 1 按键音
    uint8_t  audio_out;  // 0 喇叭 / 1 耳机 / 2 两者
    uint8_t  reserved[1];
    uint16_t crc;
} mod_settings_t;
```

- 存在 AT24C02（256 字节）偏移 0，`magic` 不匹配或 CRC 错则用默认值。
- **CRC 计算范围必须是 `offsetof(mod_settings_t, crc)`**，不能用 `sizeof - sizeof(crc)`（结构体尾部对齐填充会把 crc 自身算进去，导致写入的值与校验值永远不一致、设置永不生效 —— 这里踩过坑）。
- 新增字段时优先复用 `reserved`，避免结构体尺寸变化导致旧设备参数失效。

### 6.4 界面 `mod_ui.c`（约 1500 行，单文件）

- 页面枚举：`PAGE_MENU / MUSIC / PLAYER / RECORDER / RECLIST / SETTINGS / PHOTO / NET / USB / ABOUT`。
- 每个页面一个 `page_xxx_build()`，`ui_render_page()` 分发重建；页面切换用 `ui_goto()`。
- 列表统一用 `lv_list` + `ui_list_add_row()`，高亮用 `list_highlight()`（改行背景色）。
- 设置页 8 行，回车执行 `settings_toggle()`：`0 音量 / 1 播放模式 / 2 输出通道 / 3 主题 / 4 自动主题 / 5 摇一摇 / 6 按键音 / 7 恢复默认`。
- 按键分发集中在 `ui_handle_key()`；**BOOT 键在函数最开头被全局拦截**为播放/暂停（USB 页除外）。
- 字体：`lv_font_montserrat_18`（英文）+ 编译选项保留 `LV_FONT_SIMSUN_16_CJK`（未实际用于界面）。
- `ui_safe_text()` 把非 ASCII 字符替换为 `?`，所有从文件名来的文本都要过一遍。

### 6.5 按键 `mod_input.c`

实际物理映射（以 `mod_input.c` 的扫描代码为准）：

| 逻辑键 | 物理键 | 板载丝印位置 |
|---|---|---|
| `MOD_KEY_UP` | KEY3（XL9555 0x1000） | 上 |
| `MOD_KEY_DOWN` | KEY1（0x4000） | 下 |
| `MOD_KEY_OK` | KEY0（0x8000） | 确认 |
| `MOD_KEY_BACK` | KEY2（0x2000） | 返回 |
| `MOD_KEY_PLAY` | BOOT（GPIO0） | 播放/暂停（全局） |

- 10ms 扫描，按下沿立即产生短按事件，按住 700ms 产生长按事件（长按只发一次）。
- 事件队列深度 16，`mod_input_get(evt, wait_ticks)` 阻塞取。

### 6.6 传感器 `mod_sensor.c`

- 100ms 读 QMA6100P；`|a - 9.8| > 6g` 且距上次触发 >1200ms 判为"摇一摇" → 回调 UI 切歌（受 `shake_next` 开关控制）。
- LED：录音常亮、播放慢闪、待机熄灭。
- `mod_sensor_beep(ms)` 通过 XL9555 BEEP 位响一声（按键音开关控制，注意它走 I2C 会阻塞十几毫秒，**不要放在渲染之前**）。

### 6.7 相册拍照 `mod_photo.c`

- 摄像头按需初始化，用 `mod_photo_camera_release()` 释放（进其它功能前调用，省内存）。
- 拍照：VGA(640×480) JPEG，帧缓冲 61440 字节。取帧后直接 `f_write` 到 `/photo`。
- 显示：`esp_jpg_decode` 输出的是 **RGB888**，必须逐像素转 **RGB565** 再写 LCD；相机是倒装的，显示时要**按行上下翻转**。
- `esp_jpg_decode` 的回调有两个坑（都已修，改这段代码时别破坏）：
  - writer/reader 会以 **`data == NULL`** 回调，表示"开始/结束"或"跳过该段"，reader 此时必须返回 `len` 而不是 0。
  - writer 收到的缓冲区是 RGB888，不是 RGB565。

### 6.8 网络 `mod_net.c`

- 启动流程：NVS 里读到 ssid/pass 就试 STA（15s 超时、最多 5 次），失败则开 SoftAP。
- SoftAP：SSID `ESP32S3-MusicBox`，密码 `12345678`，IP `192.168.4.1`。
- STA 连通后启动 SNTP（`ntp.aliyun.com` / `cn.pool.ntp.org`）。
- 所有 WiFi 调用用 `WIFI_CHECK` 宏（失败只打日志返回，**不能用 `ESP_ERROR_CHECK`，否则内存不足直接 abort 重启**）。

HTTP 路由表（都在 80 端口，返回 JSON 或内嵌 HTML）：

| 路由 | 方法 | 参数 | 作用 |
|---|---|---|---|
| `/` | GET | - | 内嵌控制网页（播放控制、文件管理、设置、WiFi 配置） |
| `/status` | GET | - | `state/song/vol/ip/sta/sd/mode/theme/auto/shake/beep/out` |
| `/files` | GET | `dir` | 目录文件列表 JSON |
| `/api` | GET | `cmd` | `pp / next / prev / vol+ / vol- / rec` |
| `/set` | GET | `k`,`v` | `k ∈ vol/mode/theme/auto/shake/beep/out` |
| `/play` | GET | `f` | 播放 `dir`(默认 music) 下指定文件 |
| `/delete` | GET | `dir`,`f` | 删除文件 |
| `/download` | GET | `dir`,`f` | 下载文件 |
| `/upload` | POST | 表单 `dir` + 文件 | 上传文件 |
| `/wifi` | POST | 表单 `ssid`/`pass` | 保存 WiFi 并重启连接 |

- USB 模式（U 盘或声卡）下，所有文件接口返回 **503**（TF 卡被电脑占用）。
- 浏览器请求头较长，`CONFIG_HTTPD_MAX_REQ_HDR_LEN=2048`（默认 512 会报 `Header fields are too long`）。

### 6.9 蓝牙 `mod_ble.c`

- 设备名 `ESP32S3-MusicBox`，NimBLE 外设，1 个连接。
- 自定义 128bit UUID：服务 `6e400001-b5a3-f393-e0a9-e50e24dcca9e`、RX(写) `...0002...`、TX(通知/读) `...0003...`。
- 命令（ASCII 文本，写到 RX）：`pp`/`play`、`next`、`prev`、`vol+`、`vol-`、`rec`、`status`；结果通过 TX 通知返回。
- 安全：Just Works + 绑定 + LE Secure Connections，`ble_store_config_init()` 把密钥存 NVS。
- **ESP32-S3 没有经典蓝牙**，只能用 BLE 调试工具（nRF Connect / LightBlue）测。
- 特征不强制加密，可不配对直接连接使用。

### 6.10 U 盘 `mod_usb.c`

- `mod_usb_enter()`：先停音频，再 `tinyusb_driver_install()`，MSC 回调直接读写 TF 卡扇区（不经 FatFs）。
- `mod_usb_exit()`：卸载 TinyUSB，`sd_spi_init()` 重新挂载 FatFs。
- 因为这个过程会卸载 FatFs，**U 盘模式下禁止一切文件操作**。

### 6.11 USB 声卡 `mod_uac.c`

- 手写 UAC1 描述符：48kHz / 16bit / 双声道，ISO OUT 端点，`CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=4096`。
- **关键**：`CFG_TUD_AUDIO*` 宏必须同时对 `__idf_espressif__tinyusb`、`__idf_espressif__esp_tinyusb`、`__idf_mod` 生效，否则不同编译单元对描述符/结构体布局理解不一致 → 运行期错乱。所以这些宏写在**顶层 `CMakeLists.txt`**。
- 输出任务只按 4 字节整帧搬运，积压超过约 20ms 时按整帧丢弃重对齐（修杂音的关键，别改成按字节丢）。
- 与 MSC 互斥：进入声卡前必须先退出 U 盘模式。

---

## 7. 存储布局与分区

`partitions-16MiB.csv`：

| 名称 | 类型 | 偏移 | 大小 | 用途 |
|---|---|---|---|---|
| nvs | data/nvs | 0x9000 | 24KB | WiFi 凭据、BLE 绑定、LVGL/系统 |
| phy_init | data/phy | 0xF000 | 4KB | RF 校准 |
| factory | app | 0x10000 | 3.9MB | 应用 |
| vfs | data/fat | 0x400000 | 12MB | 内部 FATFS 分区（`1:`，当前业务未使用） |

TF 卡上的目录约定：

```
/music    音乐（.wav/.mp3）
/record   录音（.wav）
/photo    相册（.jpg）
/picture  预留
```

---

## 8. 已知限制（不是 bug，别乱"修"）

| 现象 | 原因 | 结论 |
|---|---|---|
| 列表快速上下翻动时高亮框有拖影/轻微撕裂 | SPI 屏无 TE 同步，整块重绘约 18ms 期间面板仍在扫描 | **接受**。提 SPI 到 80MHz 实测无效，已回退 60MHz |
| 中文文件名在界面上显示为 `?` | FATFS codepage 437 + 英文字体 | 预期行为，见第 3.5 节 |
| MP3 进度条总时长略不准 | 按首帧码率估算，VBR 文件有偏差 | 可接受；要精确需完整扫描文件 |
| 一次性只能列 16 个文件（相册 32） | 内存限制 | 需要更多请调整 `MOD_FILE_MAX_NUM` 并评估内存 |
| 录音固定 44.1k/16bit/双声道 | 简化实现 | 如需改，同时改 WAV 头与 I2S 配置 |
| 设备重启 | 看串口 `boot: reset reason = N`：1 上电、4 崩溃、5 任务看门狗、9 欠压 | 先看这条日志再定位 |

---

## 9. 排障手册

| 症状 | 先看什么 |
|---|---|
| 构建报 `UnicodeDecodeError: 'gbk'` | `sdkconfig.defaults` 里混进了中文 |
| 构建报 `Cannot import module "click"` | PATH 里的 IDF Python 版本不对（要 3.11） |
| 组件下载 `PermissionError` | 没设 `IDF_COMPONENT_CACHE_PATH` |
| 构建卡在 ccache 不动 | 漏了 `--no-ccache` |
| 烧录 `No serial data received` | 见 2.4 |
| 开机反复重启 | 串口日志找 `reset reason` 与 panic 栈；重点怀疑 DRAM 不足（`Failed to allocate buf memory`）、`ESP_ERROR_CHECK` 用在可能失败的调用上 |
| 屏幕花屏/错位 | 先确认 `lcd_color_fill()` 的分块偏移逻辑没被改坏 |
| 没声音 | 1) 设置里输出通道 2) `SPK_EN_IO` 极性（0=开，1=关） 3) 串口有没有 `wav: fmt=... ` 打印 |
| 播放杂音 | 24bit 源是否走了转换路径；I2S 是否被固定为 16bit |
| 网页打不开 | 看串口 `mod_net` 日志：是 STA 成功（看获取的 IP）还是回落 SoftAP（连 `ESP32S3-MusicBox` 访问 192.168.4.1） |
| BLE 搜不到 | 用 BLE 工具而非经典蓝牙工具；看串口广播是否成功 |

调试小技巧：
- 串口日志落盘：`idf.py monitor | Tee-Object -FilePath serial.log`
- 崩溃栈看不懂时先看 `Guru Meditation` 的 `EXCVADDR`：`0` 基本都是空指针。

---

## 10. 编码约定

1. 业务代码只放 `components/mod/`，文件名 `mod_xxx.c/h`，对外接口放 `inc/`。
2. 每个模块一个静态 `TAG`，日志用 `ESP_LOGI/W/E(TAG, ...)`。
3. 跨任务不要直接调 UI 或音频的"立即执行"接口，用 `mod_ui_remote()` / 队列。
4. 字符串拼接路径一律 `strcpy/strcat`（`snprintf` 会触发 format-truncation 报错）。
5. 新增 Kconfig 项：`sdkconfig.defaults` + `sdkconfig` 同步，注释写英文。
6. 提交信息用中文 `type(scope): 摘要`，一个功能/一个修复一提交。

---

## 11. 建议的上手路线（约 5 天）

**Day 1 —— 跑起来**
按第 2 章搭环境，编译烧录，把 1.1 的功能表逐项手动点一遍，记录任何与你预期不符的行为。

**Day 2 —— 读控制流**
只读三个文件：`main/main.c`（初始化顺序）→ `mod_input.c`（按键从哪来）→ `mod_ui.c` 的 `ui_handle_key()` 与 `ui_task()`（按键怎么变成界面动作）。画出你自己版本的"按键 → 界面"流程图。

**Day 3 —— 读音频**
读 `mod_audio.c`：`audio_task` 主循环、`audio_begin_play`、`audio_feed_wav`、录音分支。理解 `take_eof` 一次性事件如何驱动下一首。

**Day 4 —— 加一个小功能**
推荐第一个练手任务（都很小、不碰内存热点）：
- 在设置页新增一行"背光亮度"，用 XL9555 的 `LCD_BL_IO` 或 ES8388 之外的 PWM 实现；
- 或给播放页加"当前播放模式"文字显示。

**Day 5 —— 改一个外围**
挑一个文档里标了"限制"的点去改（例如放宽文件数量上限、给 MP3 做精确时长），练手"需求 → 代码 → 烧录验证 → 提交"的完整闭环。

---

## 12. 提交历史（了解演进）

```
bc76921 feat(ui): 移除界面上的按键操作提示文字
26241ed fix(uac/photo/ble/ui): 修复 USB 声卡杂音、相册 JPG 崩溃与显示错乱、BLE 配对失败、状态栏重叠闪烁
4157a80 feat(usb-audio): 新增 USB 声卡(UAC1)模式与耳机/喇叭输出通道配置，并修复 MP3 与高位深 WAV 播放
...（更早为 M1~M6 里程碑：骨架/播放/录音/扩展交互/相册相机/网络与 USB）
```

---

## 13. 还不完善 / 可以接着做的事

| 项 | 说明 |
|---|---|
| 红外收发 | BSP 里有 `EMISSION`（RMT 收）与 `RENC`（NEC 发）驱动，但业务层未接入 |
| 内部 FAT 分区 `1:` | 分区表已留 12MB，未使用（可用于存放提示音/OTA 包） |
| OTA | 未实现 |
| 播放列表 | 只有"整个目录顺序播放"，没有自建歌单 |
| 录音增益/采样率 | 固定值，未做成可配置 |
| 界面中文 | 字体与 codepage 都需改造（`CONFIG_FATFS_CODEPAGE_936` + 中文字库），工作量大 |
| 电量显示 | 板载 ADC 驱动（`ADC/adc1.c`）已在，业务层未用 |
