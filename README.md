# SD2Air — SD2 小电视空气质量显示屏

把 SD2 小电视硬件（ESP8266 + ST7789 240×240 方屏）改造成桌面 **US AQI 空气质量屏**。
默认显示上海浦东张江，可在设备网页里切换监测点。

- **数据源**：Open-Meteo 公共 API，**免注册、无 API Key / token**
- **实时数据**（默认每 10 分钟刷新，失败 30 秒快速重试）：
  - 空气质量：`air-quality-api.open-meteo.com` 的 `current`，6 项污染物浓度 → 按 US EPA 公式换算各自分指数 → **US AQI 取最大值**
  - 温湿度：`api.open-meteo.com/v1/forecast` 的 `current`（15 分钟更新），与空气质量请求错开 1.5 秒发起，最多重试 3 次，失败保留上次有效值；从未成功时显示 `--`
- **24h 曲线**：Open-Meteo 小时级 PM2.5 → 本地换算 US AQI；每小时刷新并缓存，末端用实时 AQI 对齐；失败时保留上次缓存
- **污染物显示浓度**：PM2.5 / PM10 / O3 / NO2 / SO2 = µg/m³，CO = mg/m³
- **`UPD` 显示数据观测时间**，与本次数据同源
- **监测点可切换**：`/config` 内置 20 个预设（上海 16 区 + 浦东惠南/川沙 + 苏州/杭州），也可手填经纬度
- **配网**：AP 热点 `SD2Air-Config`（`http://192.168.4.1`）+ captive portal，自动弹出配置页
- **内网 Web 管理页**（`http://<设备IP>/`，开机时屏幕会显示地址）：状态仪表盘、系统资源、WiFi 扫描、配置修改、JSON 接口、手动刷新与重启
- **背光**：GPIO5 P-MOS **低电平点亮**，1 kHz PWM 调光，默认 **20%** 亮度

> 界面预览：用浏览器打开 [`tools/ui_preview.html`](tools/ui_preview.html)（240×240 屏幕布局）和 [`tools/web_preview.html`](tools/web_preview.html)（Web 管理页）。

## 硬件接线（SD2 原硬件）

| 屏脚 | ESP8266 | 说明 |
|---|---|---|
| CS | GND | 屏幕片选直接接地（TFT_eSPI 配置里的 D8 实际未接） |
| DC | D3 (GPIO0) | 数据/命令 |
| RST | D4 (GPIO2) | 复位 |
| BL | D1 (GPIO5) | 背光，**低电平点亮**（P-MOS AO3415A） |
| MOSI | D7 (GPIO13) | SPI 数据 |
| SCK | D5 (GPIO14) | SPI 时钟 |

- 屏幕驱动：ST7789 240×240，使用 TFT_eSPI `ST7789_2_DRIVER`、27 MHz SPI、`setRotation(0)`、`invertDisplay(true)`
- 背光必须输出低电平才亮；亮度 0 = 全灭，100 = 全亮

## 快速开始

### 1. 编译

环境要求：Arduino IDE（或 `arduino-cli`）+ ESP8266 core。
`SD2Air/libraries/` 已内置裁剪后的 ArduinoJson 与 TFT_eSPI（含定制 `User_Setup.h`）。

```powershell
# 编译并打包，产物：dist/SD2Air_v3.6_flash.bin
powershell -ExecutionPolicy Bypass -File .\compile_final.ps1
```

脚本会优先使用 `ARDUINO_CLI` 环境变量、PATH 中的 `arduino-cli`，或 Arduino IDE 自带版本。
编译目标：`esp8266:esp8266:generic:eesz=4M1M`（4MB Flash / 1MB FS）。
编译失败时脚本直接退出，不会打包旧镜像。

### 2. 烧录

```powershell
# 烧录到 0x0（COM 口按实际修改，CH340 常见 COM3）
python -m esptool --port COM3 --baud 460800 write-flash `
  --flash-size 4MB --flash-mode dout 0x0 dist\SD2Air_v3.6_flash.bin
```

- 烧录参数：**Generic ESP8266 Module / Flash Size = 4MB (FS:1MB OTA:~1019KB)**
- EEPROM 位于 flash 偏移 **0x3FB000**（4M1M 布局）
- 从原厂固件切过来时建议先整片擦除：`python -m esptool --port COM3 erase-flash`

### 3. 配网

1. 首次上电（或未保存可用 WiFi）自动进入 AP 模式
2. 手机/电脑连接热点 **`SD2Air-Config`**（无密码），通常会自动弹出配置页；否则访问 `http://192.168.4.1`
3. 填写 WiFi 名称与密码并保存，设备自动重启并连接
4. 连接成功后屏幕会显示 Web 管理页地址 `http://192.168.x.x`

也可以直接在 `SD2Air/SD2Air.ino` 顶部的 `WIFI_SSID` / `WIFI_PASS` 填默认值；建议留空占位符，用热点配网。

### 4. 抓串口日志

```powershell
python tools\serial_capture.py COM3 60
```

115200 波特率、自动复位、默认抓 60 秒，同时写入项目根目录 `_serial.log`（已被 `.gitignore` 忽略）。

## 内网 Web 管理页

| 路径 | 方法 | 说明 |
|---|---|---|
| `/` | GET | 状态仪表盘（每 30 秒自动刷新）：概览卡 + 系统资源 + 系统详情 + 网络 + 空气质量 |
| `/config` | GET | 配置页：亮度、方向、刷新间隔、监测站点、时区、WiFi |
| `/save` | POST | 保存配置；仅亮度/方向等参数变更时立即生效，改 WiFi 会自动重启 |
| `/wifi` | GET | 扫描周边 WiFi（SSID / 信号 / 信道 / 加密） |
| `/json` | GET | 机器可读状态，便于 Home Assistant、脚本轮询 |
| `/refresh` | POST | 立即拉取一次数据 |
| `/reboot` | POST | 重启设备 |
| `/style.css` | GET | 页面样式（缓存 1 天） |

- 配置存 EEPROM：WiFi 在 505–609，系统配置在 620–657（独立 magic，老设备升级自动回落默认值）
- 服务无认证，**仅限可信内网使用，不要做端口映射**

## 目录结构

| 路径 | 内容 |
|---|---|
| `SD2Air/` | **主固件**：`SD2Air.ino` + 裁剪后的 `libraries/` + 固件说明 |
| `SD2AirTFTTest/` | 屏幕彩色自检固件（红/绿/蓝/白循环） |
| `compile_final.ps1` | 编译并打包交付镜像到 `dist/` |
| `tools/serial_capture.py` | 串口日志抓取 |
| `tools/ui_preview.html` | 240×240 屏幕 UI 静态预览 |
| `tools/web_preview.html` | Web 管理页三页即时预览 |
| `CHANGELOG.md` | 完整版本历史（v1.1 → 当前） |

本地旧镜像、原厂参考资料和调试文件统一归档在 `_archive/`，已被 `.gitignore` 忽略，不随仓库上传。

## 版本历史（最近）

| 版本 | 说明 |
|---|---|
| **v3.6** | 修复 AQI 大数字背景填充越过卡片下边框 2px：改为透明背景文字 |
| **v3.5** | 修复温度恒为 0：温湿度改为独立请求，3 次重试 + 兜底写法，失败保留上次有效值 |
| **v3.4** | 配置页新增监测站点切换（20 预设 + 自定义经纬度），换站后曲线缓存作废并立即拉取 |
| **v3.3** | 状态页新增系统资源（固件占用 / RAM / 堆碎片 / CPU 主频与主循环频率）与完整系统详情 |
| **v3.2** | 新增内网 Web 管理页：状态仪表盘、配置页、WiFi 扫描、JSON 接口、手动刷新与重启 |
| **v3.1** | 实时数据源整体切换到 Open-Meteo，AQI 由 6 项污染物浓度按 EPA 分指数取最大值 |
| **v3.0** | 删除 EEPROM 曲线采样，仅保留 WiFi 配网存储；刷新间隔改为 10 分钟；`UPD` 显示数据观测时间 |

更早版本（v1.1–v3.0）见 [`CHANGELOG.md`](CHANGELOG.md)。

## 数据来源与说明

- 空气质量、温湿度、24h 历史均来自 [Open-Meteo](https://open-meteo.com/)（CAMS 空气质量网格 + 天气预报），免费且无需密钥
- Open-Meteo 空气质量是约 11 km 分辨率的网格数据，不是单个物理监测站；切换"监测点"实际是切换经纬度
- US AQI 按美国 EPA 分段线性公式由各污染物浓度换算，取 6 项分指数最大值
- 气体单位换算：O3 µg/m³ → ppm ÷1963、NO2 µg/m³ → ppb ÷1.881、SO2 µg/m³ → ppb ÷2.618、CO mg/m³ → ppm ÷1.145（25°C、1 atm）
- 本仓库不含任何 API Key、WiFi 密码或设备凭据；WiFi 配置仅保存在设备自身 EEPROM

## 许可

本项目采用 [MIT License](LICENSE) 开源，Copyright (c) 2026 luzhemin。

第三方库（ArduinoJson、TFT_eSPI）遵循各自目录中的许可文件。
