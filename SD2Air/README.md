# SD2Air 固件说明

ESP8266 + ST7789 240×240（1.3"/1.54" 方屏）空气质量显示屏，当前固件版本 **v3.6**。
完整项目说明、数据策略、Web 管理页和故障排查见仓库根目录 [`../README.md`](../README.md)。

## 屏幕布局（240×240）

```
+---------------------------+
|  US AQI                   |  主视觉卡：当前 US AQI 大数字 + 等级色胶囊
|  MAIN: PM2.5(贡献最大项)   |  + 主要污染物 + UPD 数据观测时间
+---------------------------+
|  [24h US AQI 面积趋势图]   |  网格 + 趋势面积/曲线 + 最低/最高标记
+---------------------------+
| PM2.5  PM10 | NO2   CO   |  2×4 指标卡片：污染物浓度 + 温湿度
| SO2    O3   | T     H    |  PM2.5/PM10/O3/NO2/SO2 = µg/m³，CO = mg/m³
+---------------------------+
```

- 数值为**浓度**（Open-Meteo 原始浓度 / 单位换算），US AQI 由 6 项污染物按 EPA 分段线性公式取最大分指数
- `UPD` 是数据观测时间（与本次数据同源）；无数据时显示 `--`
- 主视觉卡文字使用透明背景，避免 48px 字体包围盒覆盖卡片边框

## 硬件配置

- 驱动：TFT_eSPI `ST7789_2_DRIVER`，240×240，RGB，SPI 27 MHz，`setRotation(0)`，`invertDisplay(true)`
- 引脚（见 `libraries/TFT_eSPI/User_Setup.h`）：
  - CS 直接接地（板上已接 GND；库配置的 D8 实际未使用）
  - DC = D3 (GPIO0)，RST = D4 (GPIO2)，BL = D1 (GPIO5)，MOSI = D7 (GPIO13)，SCK = D5 (GPIO14)
- 背光：GPIO5 经 1K 驱动 P-MOS AO3415A，**低电平点亮**；1 kHz PWM，默认 20% 亮度

## 编译

```powershell
powershell -ExecutionPolicy Bypass -File ..\compile_final.ps1
# 产物：..\dist\SD2Air_v3.6_flash.bin
```

- 开发板：`esp8266:esp8266:generic:eesz=4M1M`（4MB Flash / 1MB FS）
- 依赖库已内置并裁剪：
  - `libraries/ArduinoJson/`：仅保留 `src/`、`ArduinoJson.h`、许可与说明
  - `libraries/TFT_eSPI/`：保留核心、字体、驱动、处理器支持与定制 `User_Setup.h`，移除 examples/Tools
- 也可用 Arduino IDE 打开 `SD2Air.ino` 编译；工具菜单选择 **Generic ESP8266 Module**、Flash Size **4MB (FS:1MB OTA:~1019KB)**

## 配网与配置

- 首次上电或没有可用 WiFi：自动开热点 `SD2Air-Config`（`192.168.4.1`），captive portal 自动弹出配网页面
- WiFi 配置写入 EEPROM 505–609，系统配置（亮度/方向/刷新间隔/站点/时区）写入 620–657
- 顶部 `WIFI_SSID` / `WIFI_PASS` 只是首次开机默认值，仓库中为占位符；推荐使用热点配网
- 联网后访问 `http://<设备IP>/` 进入内网管理页（无认证，仅限可信内网）

## 串口日志

115200 波特率，常用日志：

```
[SD2Air] backlight=20% (GPIO5 PWM)
[SD2Air] feed ok ...
[SD2Air] history ok points=...
[SD2Air] refresh aqi=... time=...
```

抓取命令：`python ..\tools\serial_capture.py COM3 60`（自动复位，输出同时写入 `../_serial.log`）

## 故障排查

| 现象 | 可能原因 / 解决 |
|---|---|
| 黑屏 | 背光为低电平点亮；确认 `BL_PIN 5`、供电与排线；先烧 `SD2AirTFTTest` 自检 |
| 配网页打不开 | 连接热点 `SD2Air-Config` 后访问 `http://192.168.4.1` |
| 温度/湿度显示 `--` | 温湿度独立接口请求失败，设备会 30 秒重试并保留上次值；看串口 `[SD2Air] wx` 日志 |
| 数据一直不更新 | 检查 WiFi 信号与串口 `refresh fail`；确认能访问 `api.open-meteo.com` / `air-quality-api.open-meteo.com` |
| 曲线为空或只有少量点 | Open-Meteo 小时级历史请求失败会保留缓存；检查串口 `history` 日志 |
| 屏幕数值与网页不同 | 设备显示的是 Open-Meteo 网格数据，不是单个物理站；可在 `/config` 切换站点坐标 |
| 编译失败 | 确认已安装 ESP8266 core 与 `arduino-cli`；编译脚本失败时不会打包旧镜像 |

## 第三方库许可

- ArduinoJson：见 `libraries/ArduinoJson/LICENSE.md`
- TFT_eSPI：见 `libraries/TFT_eSPI/license.txt`
