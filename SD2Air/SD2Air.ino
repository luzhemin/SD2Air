/*
 * SD2Air - 基于 ESP8266 (SD2 小电视硬件) 的空气质量显示
 * ----------------------------------------------------------
 * 数据来源 : Open-Meteo (air-quality-api + forecast), 小时级滚动更新
 *              (AQICN 站点实测会卡住数小时导致 AQI 长时间不变, 已弃用)
 * 显示区域 : 上海·浦东·张江  (geo 定位 31.21N, 121.58E)
 * 屏幕     : 1.3"/1.54" ST7789, 240x240, 引脚 CS=GND DC=D3 RST=D4 BL=D1 (SD2 原硬件配置)
 *
 * 功能:
 *  - 主视觉 : 当前 US AQI 大数字 + 等级色 + 主要污染物 (一眼可读)
 *  - 趋势区 : 过去 24 小时 US AQI 面积曲线 (Open-Meteo 小时级 PM2.5 换算,
 *              末端用实时 AQI 对齐; 拉取失败时保留上次缓存)
 *  - 明细区 : 各项污染物 (PM2.5/PM10/NO2/CO/SO2/O3) 浓度 + 温湿度卡片
 *
 * 配置:
 *  - 联网后访问 http://<设备IP>/ 打开内网管理页: 改 WiFi / 亮度 / 屏幕方向 /
 *    刷新间隔 / 经纬度 / 时区, 查看信号强度、内存、运行时长等状态, 支持 WiFi 扫描与 JSON 接口
 *  - 首次联网或改错 WiFi 时, 设备开热点 SD2Air-Config (192.168.4.1) 配网
 *  - 开机画面会显示一次 Web 管理页地址
 *
 * 烧录: 编译生成 .bin 后用 flash_download / Arduino IDE 烧录到地址 0x0
 */

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <DNSServer.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <SPI.h>
#include <EEPROM.h>

// =====================================================================
//  用户配置区 —— 烧录前请修改这里
// =====================================================================
const char* WIFI_SSID = "YOUR_WIFI_SSID";          // 你的 WiFi 名称
const char* WIFI_PASS = "YOUR_WIFI_PASS";          // 你的 WiFi 密码

// 实时与历史数据均来自 Open-Meteo 公共 API, 免注册、无 token。
// =====================================================================

// 定位: 上海浦东张江 (以下均为默认值, 运行时可通过 Web 配置页修改)
#define DEFAULT_LAT     "31.21"
#define DEFAULT_LON     "121.58"
#define CITY_LABEL "Pudong Zhangjiang"   // 屏幕显示名 (内置 ASCII 字体无法渲染中文)

// NTP 时钟
#define NTP_HOST  "ntp6.aliyun.com"
#define DEFAULT_TZ_HOURS 8         // 东八区

// 刷新策略 (默认值, 可通过 Web 配置页修改)
#define DEFAULT_REFRESH_SEC 600    // 实时数据/AQI/污染物刷新间隔: 10 分钟
#define REFRESH_SEC_MIN     60     // Web 配置允许的最小刷新间隔
#define REFRESH_SEC_MAX     3600   // Web 配置允许的最大刷新间隔
#define RETRY_SEC     30           // 拉取失败后的快速重试间隔
#define CURVE_SLOTS   48           // 历史曲线最大槽位 (Open-Meteo 小时级 24h)

// 固件版本 (Web 管理页与状态接口显示)
#define FW_VERSION "3.6"

// 屏幕背光 (SD2 硬件: LCDBL = GPIO5, 原固件 #define LCD_BL_PIN 5)
// 注意: 这块板的背光是低电平点亮! (原厂用 analogWrite(1023-..), 而 ESP8266 core 2.x
// 的 analogWrite 是高电平占空比取反的, 所以原厂实际输出的是"低电平为主" -> 背光亮)
#define BL_PIN 5                   // D1 = GPIO5 (注意: 不是 GPIO1!)
#define BL_ON  LOW                 // 低电平点亮背光
#define BL_OFF HIGH
#define BL_BRIGHTNESS_DEFAULT 20   // 背光亮度默认值 0-100 (20 = 20% 亮度)
#define ROTATION_DEFAULT 0         // 屏幕方向默认值 0-3 (TFT_eSPI setRotation)


// API 域名
#define OM_HOST        "air-quality-api.open-meteo.com"           // 实时污染物 + 24h 历史: 小时级 PM2.5
#define OM_WEATHER_HOST "api.open-meteo.com"                      // 实时温湿度 (15 分钟更新)

// 历史曲线刷新间隔 (秒): 拉一次即可缓存 24h, 不必每次刷屏都请求
#define HIST_SEC  3600

// ---- 内置字体编号 (TFT_eSPI 字体号: 1=GLCD 8px, 2=16px, 4=26px, 6=48px) ----
#define F_SMALL  1      // 8px
#define F_MED    2      // 16px
#define F_BIG    4      // 26px
#define F_HUGE   6      // 当前 AQI 大数字 (48px, 数字宽 27px, 三位数仅 81px)

// ---- 颜色 (TFT_eSPI RGB565; 括号内为等价 24bit 色值) ----
#define C_BG       0x0021          // #05070A 背景
#define C_PANEL    0x10C4          // #101820 卡片
#define C_PANEL2   0x08A3          // #0D141B 状态条
#define C_BORDER   0x1967          // #1E2E3A 描边/网格
#define C_WHITE    0xFFFF          // 主文字
#define C_GRAY     0x6BF1          // #6B7F8C 次要文字
#define C_DARKGRAY 0x21A7          // #26343D 弱化文字
#define C_LINE     0x36BC          // #35D6E0 曲线主线 (青)
#define C_AREA     0x0946          // #0B2A30 曲线填充
#define C_ACCENT   0x36BC          // 温湿度指示条

// US AQI 色带 (EPA 标准: 0-50/51-100/101-150/151-200/201-300/300+)
#define C_GOOD     0x0720          // #00E400 绿
#define C_MOD      0xFF40          // #FFE800 黄
#define C_USG      0xFBE0          // #FF7E00 橙
#define C_UNH      0xF985          // #FF312E 红
#define C_VUNH     0x9A77          // #9B4FBF 紫
#define C_HAZ      0x7804          // #7E0023 酒红

TFT_eSPI tft = TFT_eSPI();

// =====================================================================
//  数据结构
// =====================================================================
struct CurData {
  bool  valid;
  int   aqi;                                // US AQI (EPA 标准, 各污染物分指数取最大)
  char  aqiText[8];
  float pm25, pm10, no2, co, so2, o3;       // 各污染物 iAQI 分指数 (Open-Meteo 浓度换算)
  int   temp, humi, wind, pres;
  // 各项污染物浓度: PM2.5/PM10/NO2/SO2/O3 = ug/m3, CO = mg/m3
  float cPm25, cPm10, cNo2, cCo, cSo2, cO3;
  char  timeStr[20];     // "HH:MM" 本地数据时间
  uint32_t timeTs;       // 数据观测时间 (标准 UTC epoch)
  char  city[40];
};
static CurData cur;

// 曲线显示缓存 (数据类型须定义在所有函数之前, 否则 Arduino 自动生成的函数原型会看不到它)
struct CurvePoint { uint32_t ts; uint16_t aqi; };
// EPA 分段线性断点 (iAQI -> 浓度反算用); 同样必须放在所有函数之前
struct AqiBP { float cLo, cHi; int aLo, aHi; };

// HTTP 请求统一走 HTTPClient (见 httpGet), 每次请求内部新建 WiFiClient
ESP8266WebServer webServer;   // AP 配网 + STA 内网管理共用
static bool gApMode = false;  // true = 热点配网页, false = 内网管理页
unsigned long lastFetch = 0;
static uint32_t lastOkTs = 0;     // 数据观测时间 (unix, UTC), 用于 UPD 显示
static uint32_t gNtpBase = 0;     // 最近一次 NTP 时间基准 (unix, UTC), Web 页据此推算当前时间
static unsigned long gNtpAt = 0;  // 取到 gNtpBase 时的 millis()
static String lastErr = "boot";   // 最近一次拉取结果 (Web 页与串口共用)
int fetchFails = 0;

// ---- 温湿度独立状态 (来源与空气质量不同 host, 单独记录成败) ----
static bool          wxValid   = false;   // 是否拿到过有效温湿度
static String        lastWxErr = "boot";  // 最近一次温湿度拉取结果
static int           wxFails   = 0;       // 连续失败次数
static unsigned long lastWxTry = 0;       // 上次温湿度请求时刻 (millis)
static unsigned long gWxAt     = 0;       // 非 0 = 预约在该 millis 时刻发起温湿度请求

// ---- 配网存储 (EEPROM, 断电不丢; 不用 SPIFFS, 避免首次格式化耗时触发看门狗) ----
struct NetCfg {
  char ssid[33];
  char pass[65];
};
static NetCfg netCfg = { "", "" };
#define EE_WIFI_MAGIC_ADDR 505          // 标志字节地址
#define EE_WIFI_MAGIC_VAL  0xA7         // 标志值
#define EE_WIFI_SSID  512            // 33 字节 (512..544)
#define EE_WIFI_PASS  545            // 65 字节 (545..609)

// ---- 系统配置 (EEPROM 620 起, 与上面 WiFi 区段不重叠) ----
// 独立 magic: 老设备升级后没有这个标志, 自动落到默认值, 不会读到垃圾。
struct SysCfg {
  uint8_t  brightness;     // 背光亮度 0-100
  uint8_t  rotation;       // 屏幕方向 0-3
  uint16_t refreshSec;     // 实时数据刷新间隔 (秒)
  int8_t   tzHours;        // 时区偏移 (小时, -12..14)
  char     lat[16];        // 纬度字符串
  char     lon[16];        // 经度字符串
};
static SysCfg gCfg;
#define EE_SYS_MAGIC_ADDR 620
#define EE_SYS_MAGIC_VAL  0xB5
#define EE_SYS_DATA_ADDR  621       // 621..657 共 37 字节

// 填默认值 (首次上电 / EEPROM 无有效配置)
static void sysCfgDefaults()
{
  gCfg.brightness = BL_BRIGHTNESS_DEFAULT;
  gCfg.rotation   = ROTATION_DEFAULT;
  gCfg.refreshSec = DEFAULT_REFRESH_SEC;
  gCfg.tzHours    = DEFAULT_TZ_HOURS;
  strncpy(gCfg.lat, DEFAULT_LAT, sizeof(gCfg.lat) - 1);
  gCfg.lat[sizeof(gCfg.lat) - 1] = 0;
  strncpy(gCfg.lon, DEFAULT_LON, sizeof(gCfg.lon) - 1);
  gCfg.lon[sizeof(gCfg.lon) - 1] = 0;
}

static bool loadSysCfg()
{
  if (EEPROM.read(EE_SYS_MAGIC_ADDR) != EE_SYS_MAGIC_VAL) return false;
  int b = EE_SYS_DATA_ADDR;
  SysCfg c;
  c.brightness = EEPROM.read(b + 0);
  c.rotation   = EEPROM.read(b + 1);
  c.refreshSec = (uint16_t)(EEPROM.read(b + 2) | (EEPROM.read(b + 3) << 8));
  c.tzHours    = (int8_t)EEPROM.read(b + 4);
  for (int i = 0; i < 15; i++) { c.lat[i] = (char)EEPROM.read(b + 5 + i); if (!c.lat[i]) break; }
  c.lat[15] = 0;
  for (int i = 0; i < 15; i++) { c.lon[i] = (char)EEPROM.read(b + 21 + i); if (!c.lon[i]) break; }
  c.lon[15] = 0;
  // 范围校验: 任一字段越界就整体回落到默认值, 避免坏数据把屏幕调全黑
  if (c.brightness > 100 || c.rotation > 3 ||
      c.refreshSec < REFRESH_SEC_MIN || c.refreshSec > REFRESH_SEC_MAX ||
      c.tzHours < -12 || c.tzHours > 14 ||
      c.lat[0] == 0 || c.lon[0] == 0) return false;
  gCfg = c;
  return true;
}

static void saveSysCfg()
{
  int b = EE_SYS_DATA_ADDR;
  EEPROM.write(b + 0, gCfg.brightness);
  EEPROM.write(b + 1, gCfg.rotation);
  EEPROM.write(b + 2, (uint8_t)(gCfg.refreshSec & 0xFF));
  EEPROM.write(b + 3, (uint8_t)((gCfg.refreshSec >> 8) & 0xFF));
  EEPROM.write(b + 4, (uint8_t)gCfg.tzHours);
  for (int i = 0; i < 16; i++) EEPROM.write(b + 5 + i, (i < (int)strlen(gCfg.lat)) ? (uint8_t)gCfg.lat[i] : 0);
  for (int i = 0; i < 16; i++) EEPROM.write(b + 21 + i, (i < (int)strlen(gCfg.lon)) ? (uint8_t)gCfg.lon[i] : 0);
  EEPROM.write(EE_SYS_MAGIC_ADDR, EE_SYS_MAGIC_VAL);
  EEPROM.commit();
}

// ---- 监测站点预设 ----
// 数据来自 Open-Meteo 的网格模式 (CAMS), 所以这里的"站点"等于一个监测点坐标:
// 换站点 = 换经纬度。名称只做展示, 由坐标反查得到, 因此不占 EEPROM
// (老设备升级后经纬度仍是张江, 会自动正确显示成"浦东张江")。
struct SitePreset {
  const char* name;
  const char* lat;
  const char* lon;
};
static const SitePreset SITE_LIST[] = {
  { "浦东张江",   "31.21", "121.58" },
  { "浦东惠南",   "31.05", "121.75" },
  { "浦东川沙",   "31.19", "121.70" },
  { "徐汇上师大", "31.17", "121.42" },
  { "静安",       "31.23", "121.45" },
  { "黄浦",       "31.23", "121.48" },
  { "虹口",       "31.26", "121.50" },
  { "杨浦",       "31.27", "121.52" },
  { "普陀",       "31.25", "121.40" },
  { "长宁",       "31.22", "121.42" },
  { "闵行莘庄",   "31.11", "121.38" },
  { "宝山",       "31.40", "121.49" },
  { "嘉定",       "31.38", "121.25" },
  { "松江",       "31.03", "121.22" },
  { "青浦",       "31.15", "121.12" },
  { "奉贤南桥",   "30.92", "121.47" },
  { "金山",       "30.74", "121.34" },
  { "崇明城桥",   "31.62", "121.40" },
  { "苏州",       "31.30", "120.60" },
  { "杭州",       "30.27", "120.16" },
};
#define SITE_COUNT ((int)(sizeof(SITE_LIST) / sizeof(SITE_LIST[0])))

// 当前坐标命中哪个预设; 返回 -1 表示自定义坐标
static int siteCurrentIndex()
{
  for (int i = 0; i < SITE_COUNT; i++) {
    if (strcmp(gCfg.lat, SITE_LIST[i].lat) == 0 &&
        strcmp(gCfg.lon, SITE_LIST[i].lon) == 0) return i;
  }
  return -1;
}

static const char* siteCurrentName()
{
  int i = siteCurrentIndex();
  return (i >= 0) ? SITE_LIST[i].name : "自定义坐标";
}

// 经纬度字符串校验: 只允许可选负号 + 数字 + 最多一个小数点
// (手填错坐标会让 Open-Meteo 一直返回 400, 表现为永远失败)
static bool coordOk(const String& s)
{
  if (!s.length() || s.length() >= 15) return false;
  int dots = 0;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '-' && i == 0) continue;
    if (c == '.') { if (++dots > 1) return false; continue; }
    if (c < '0' || c > '9') return false;
  }
  return true;
}

static bool loadCfg()
{
  if (EEPROM.read(EE_WIFI_MAGIC_ADDR) != EE_WIFI_MAGIC_VAL) return false;  // 没存过配置
  int i;
  for (i = 0; i < 32; i++) { char c = (char)EEPROM.read(EE_WIFI_SSID + i); netCfg.ssid[i] = c; if (!c) break; }
  netCfg.ssid[i] = 0;
  for (i = 0; i < 64; i++) { char c = (char)EEPROM.read(EE_WIFI_PASS + i); netCfg.pass[i] = c; if (!c) break; }
  netCfg.pass[i] = 0;
  return netCfg.ssid[0] != 0;
}

// 没有存储配置时, 用代码顶部的 WIFI_SSID/WIFI_PASS 作为首次默认值
static void seedDefaultCfg()
{
  if (netCfg.ssid[0] != 0) return;            // 已有存储配置
  if (strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) return;  // 未填默认值 -> 直接走热点配网
  strncpy(netCfg.ssid, WIFI_SSID, 32);
  strncpy(netCfg.pass, WIFI_PASS, 64);
}

static void saveCfg()
{
  int sl = (int)strlen(netCfg.ssid);
  int pl = (int)strlen(netCfg.pass);
  for (int i = 0; i < 33; i++) EEPROM.write(EE_WIFI_SSID + i, (i < sl) ? (uint8_t)netCfg.ssid[i] : 0);
  for (int i = 0; i < 65; i++) EEPROM.write(EE_WIFI_PASS + i, (i < pl) ? (uint8_t)netCfg.pass[i] : 0);
  EEPROM.write(EE_WIFI_MAGIC_ADDR, EE_WIFI_MAGIC_VAL);
  EEPROM.commit();
}

// AP 模式配网页
static DNSServer dnsServer;
#define DNS_PORT 53

static void handleRoot()
{
  String html =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width, initial-scale=1'>"
    "<title>SD2Air 配网</title>"
    "<style>body{font-family:-apple-system,sans-serif;margin:20px;max-width:420px}"
    "label{display:block;margin-top:14px;color:#444}input{width:100%;padding:10px;"
    "font-size:16px;box-sizing:border-box;border:1px solid #bbb;border-radius:6px}"
    "button{margin-top:20px;width:100%;padding:12px;font-size:17px;border:0;"
    "border-radius:8px;background:#0a84ff;color:#fff}</style></head>"
    "<body><h2>SD2Air 配网</h2>"
    "<form method='POST' action='/save'>"
    "<label>WiFi 名称 (SSID)</label>"
    "<input type='text' name='ssid' maxlength='32' required>"
    "<label>WiFi 密码</label>"
    "<input type='password' name='pass' maxlength='64'>"
    "<button type='submit'>保存并连接</button>"
    "</form><p style='color:#888;font-size:13px'>热点: SD2Air-Config · 192.168.4.1</p>"
    "</body></html>";
  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(200, "text/html; charset=utf-8", html);
}

// 所有未匹配请求都 302 到配置页:
// 手机/电脑的"验证网络"探测请求 (generate_204 / hotspot-detect.html /
// connecttest.txt ...) 会因此弹出登录页, 实现连上热点自动打开浏览器。
static void handlePortal()
{
  webServer.sendHeader("Cache-Control", "no-store");
  webServer.sendHeader("Location", "http://192.168.4.1/", true);
  webServer.send(302, "text/html; charset=utf-8",
                 "<meta http-equiv='refresh' content='0;url=http://192.168.4.1/'>");
}

static bool cfgReceived = false;
static void handleSave()
{
  bool ok = webServer.hasArg("ssid") && webServer.hasArg("pass");
  if (ok) {
    String a = webServer.arg("ssid");
    String b = webServer.arg("pass");
    a.toCharArray(netCfg.ssid, 33);
    b.toCharArray(netCfg.pass, 65);
    saveCfg();
    cfgReceived = true;
  }
  String html = String("<!DOCTYPE html><html><head><meta charset='utf-8'>") +
                "<meta name='viewport' content='width=device-width, initial-scale=1'>" +
                "<meta http-equiv='refresh' content='8;url=/'>" +
                "<style>body{font-family:-apple-system,sans-serif;margin:40px 20px;text-align:center}</style>"
                "</head><body><h2>" +
                (ok ? "已保存，设备正在连接新 WiFi…" : "缺少参数，请返回重填") +
                "</h2><p style='color:#888'>请用新 WiFi 查看设备屏幕上的 IP</p>"
                "</body></html>";
  webServer.send(200, "text/html; charset=utf-8", html);
  if (ok) { delay(1500); ESP.restart(); }   // 保存后重启, 从 EEPROM 读取新配置
}

// 进入 AP 配网: 开热点 + WebServer, 等待配网
static void enterAPMode()
{
  Serial.println("[SD2Air] enter AP mode");
  tft.fillScreen(C_BG);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString("AP SETUP", 8, 8, F_MED);
  tft.setTextColor(C_MOD, C_BG);
  tft.drawString("Connect to WiFi:", 8, 50, F_SMALL);
  tft.setTextColor(C_GOOD, C_BG);
  tft.drawString("SD2Air-Config", 8, 70, F_MED);
  tft.setTextColor(C_GRAY, C_BG);
  tft.drawString("Open browser:", 8, 100, F_SMALL);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString("http://192.168.4.1", 8, 120, F_MED);
  tft.setTextColor(C_GRAY, C_BG);
  tft.drawString("Enter your WiFi", 8, 150, F_SMALL);
  tft.drawString("MAC " + WiFi.macAddress(), 8, 170, F_SMALL);
  Serial.println("[SD2Air] AP screen drawn");
  Serial.flush();

  WiFi.mode(WIFI_AP);
  Serial.println("[SD2Air] WiFi.mode(AP) done");
  Serial.flush();
  IPAddress ip(192, 168, 4, 1);
  WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
  WiFi.softAP("SD2Air-Config");
  Serial.println("[SD2Air] softAP started");
  Serial.flush();

  // DNS 劫持: 所有域名都解析到 192.168.4.1 -> 触发手机/电脑的"登录网络"自动弹窗
  dnsServer.start(DNS_PORT, "*", IPAddress(192, 168, 4, 1));

  cfgReceived = false;
  gApMode = true;
  webServer.begin();                 // 切到 AP 模式后原 STA 监听已失效, 必须重新 listen
  Serial.println("[SD2Air] AP mode, IP " + WiFi.softAPIP().toString());

  // 等待配网 (循环服务 + 响应屏幕, 直到拿到配置; 10 分钟无操作则重启重试)
  uint32_t last = millis();
  uint32_t tStart = millis();
  uint32_t lastSer = millis();
  while (!cfgReceived) {
    webServer.handleClient();
    dnsServer.processNextRequest();
    if (millis() - last > 500) {
      last = millis();
      tft.setTextColor(C_DARKGRAY, C_BG);
      tft.drawRightString("clients=" + String(WiFi.softAPgetStationNum()), 236, 240 - 14, F_SMALL);
    }
    if (millis() - lastSer > 10000) {
      lastSer = millis();
      Serial.printf("[SD2Air] AP waiting, clients=%d, heap=%u\n", WiFi.softAPgetStationNum(), ESP.getFreeHeap());
    }
    if (millis() - tStart > 600000UL) {   // 10 分钟无人配网 -> 重启, 重新尝试已存 WiFi
      dnsServer.stop();
      delay(200);
      ESP.restart();
    }
  }
  gApMode = false;
  dnsServer.stop();
}

// 曲线显示缓存: 每次刷新时填好, 用于画图
static CurvePoint disp[CURVE_SLOTS];
int nDisp = 0;

// =====================================================================
//  内网 Web 管理服务
//  - AP 模式 (gApMode=true) : 走原来的配网页, 供首次联网使用
//  - STA 模式 (gApMode=false): 状态仪表盘 / 配置 / WiFi 扫描 / JSON / 重启
//  路由只注册一次 (setupWebServer), 两种模式共用, 处理函数内按标志分发。
// =====================================================================
static bool gNeedRedraw = false;   // Web 改了亮度/方向后置位, 由 loop 重绘
static bool gNeedFetch  = false;   // Web 点了"立即刷新", 由 loop 去拉数据 (避免阻塞 HTTP 响应)
static bool gForceHist = false;   // 换了监测站点 -> 24h 曲线缓存作废, 下次重绘立即重拉

// ---- 运行时利用率统计 (系统页 / JSON 用) ----
// ESP8266 没有 CPU 占用率寄存器, 用"主循环执行频率"近似反映 CPU 负载:
// 空转时 loop 每秒可跑几万次, 拉数据/刷屏时会明显下降。
static uint32_t gBootHeap = 0;           // 开机时空闲堆, 作为 RAM 余量基准
static uint32_t gHeapLow  = 0xFFFFFFFF;  // 运行至今最低空闲堆 (峰值内存压力)
static uint32_t gLoopCnt  = 0;           // 一秒内的 loop 次数
static uint16_t gLoopHz   = 0;           // 主循环频率 (Hz)
static uint32_t gLoopT0   = 0;           // 上次统计窗口起点 (millis)

static void updateUtilStats()
{
  uint32_t f = ESP.getFreeHeap();
  if (f < gHeapLow) gHeapLow = f;
  gLoopCnt++;
  uint32_t ms = millis();
  if (gLoopT0 == 0) gLoopT0 = ms;
  uint32_t dt = ms - gLoopT0;
  if (dt >= 1000) {
    gLoopHz  = (uint16_t)((uint64_t)gLoopCnt * 1000ULL / dt);
    gLoopCnt = 0;
    gLoopT0  = ms;
  }
}

static void redirectTo(const char* path)
{
  webServer.sendHeader("Location", path, true);
  webServer.send(302, "text/plain", "");
}

// ---------- 格式化小工具 ----------
static String esc(const String& s)          // HTML 转义
{
  String o; o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '&':  o += "&amp;";  break;
      case '<':  o += "&lt;";   break;
      case '>':  o += "&gt;";   break;
      case '"':  o += "&quot;"; break;
      case '\'': o += "&#39;";  break;
      default:   o += c;
    }
  }
  return o;
}

static String jesc(const String& s)         // JSON 字符串转义
{
  String o; o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { o += ' '; }
    else o += c;
  }
  return o;
}

static String fmtF(float v, int dec)
{
  char b[20];
  snprintf(b, sizeof(b), "%.*f", dec, v);
  return String(b);
}

// 字节 -> "12.3 KB" (系统资源展示用)
static String fmtKB(uint32_t b, int dec = 1)
{
  char s[20];
  snprintf(s, sizeof(s), "%.*f KB", dec, b / 1024.0);
  return String(s);
}

// 占用率: part/total -> "37%"
static String fmtPct(uint32_t part, uint32_t total)
{
  if (!total) return String("--");
  char s[10];
  snprintf(s, sizeof(s), "%u%%", (unsigned)(part * 100.0 / total + 0.5));
  return String(s);
}

// 占用率配色: 越高越红 (用于进度条)
static const char* pctColor(int pct)
{
  if (pct >= 85) return "#ff312e";
  if (pct >= 65) return "#ff7e00";
  if (pct >= 40) return "#ffe800";
  return "#00e400";
}

// 带进度条的指标卡
static String metricBar(const char* title, const String& value, const char* sub, int pct, const char* color)
{
  String s;
  s.reserve(220);
  s += F("<div class='metric'><div class='t'>"); s += title;
  s += F("</div><div class='n'>"); s += value;
  s += F("</div><div class='bar'><i style='width:");
  s += String(pct < 0 ? 0 : (pct > 100 ? 100 : pct));
  s += "%;background:"; s += color;
  s += F("'></i></div><div class='t'>"); s += sub; s += F("</div></div>");
  return s;
}

// 固件 MD5: 需要把整片 sketch 从 flash 读出来算一遍 (~200ms), 所以只在
// 第一次访问时算, 之后用缓存, 避免每 30 秒自动刷新都卡一下。
static String gFwMd5;
static const String& fwMd5Short()
{
  if (gFwMd5.length() == 0) {
    gFwMd5 = ESP.getSketchMD5();
    if (gFwMd5.length() > 12) gFwMd5 = gFwMd5.substring(0, 12);
  }
  return gFwMd5;
}

static String fmtUptime()
{
  uint32_t s = millis() / 1000UL;
  uint32_t d = s / 86400UL; s %= 86400UL;
  uint32_t h = s / 3600UL;  s %= 3600UL;
  uint32_t m = s / 60UL;    s %= 60UL;
  char b[32];
  if (d) snprintf(b, sizeof(b), "%u 天 %02u:%02u:%02u", (unsigned)d, (unsigned)h, (unsigned)m, (unsigned)s);
  else   snprintf(b, sizeof(b), "%02u:%02u:%02u", (unsigned)h, (unsigned)m, (unsigned)s);
  return String(b);
}

// unix UTC -> 本地时间字符串 (自行做公历换算, 不依赖 time.h 与系统时区)
static String fmtLocalTime(uint32_t utc)
{
  int32_t local = (int32_t)utc + (int32_t)gCfg.tzHours * 3600;
  int32_t days  = local / 86400;
  int32_t rem   = local % 86400;
  if (rem < 0) { rem += 86400; days -= 1; }
  int hh = rem / 3600, mi = (rem % 3600) / 60, ss = rem % 60;
  // civil_from_days (Howard Hinnant)
  int32_t z    = days + 719468;
  int32_t era  = (z >= 0 ? z : z - 146096) / 146097;
  uint32_t doe = (uint32_t)(z - era * 146097);
  uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int32_t y    = (int32_t)yoe + era * 400;
  uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint32_t mp  = (5 * doy + 2) / 153;
  uint32_t dd  = doy - (153 * mp + 2) / 5 + 1;
  uint32_t mm  = mp + (mp < 10 ? 3 : -9);
  y += (mm <= 2);
  char b[24];
  snprintf(b, sizeof(b), "%04d-%02u-%02u %02d:%02d:%02d",
           (int)y, (unsigned)mm, (unsigned)dd, hh, mi, ss);
  return String(b);
}

static uint32_t nowUnix()
{
  if (gNtpBase == 0) return cur.timeTs;
  return gNtpBase + (uint32_t)((millis() - gNtpAt) / 1000UL);
}

static int rssiPercent(int rssi)
{
  if (rssi <= -100) return 0;
  if (rssi >= -50)  return 100;
  return 2 * (rssi + 100);
}

static const char* wifiStatusText(int s)
{
  switch (s) {
    case WL_IDLE_STATUS:     return "空闲";
    case WL_NO_SSID_AVAIL:   return "找不到该 WiFi";
    case WL_CONNECTED:       return "已连接";
    case WL_CONNECT_FAILED:  return "连接失败";
    case WL_CONNECTION_LOST: return "连接断开";
    case WL_DISCONNECTED:    return "未连接";
    case WL_SCAN_COMPLETED:  return "扫描完成";
    default:                 return "未知";
  }
}

static const char* aqiColorHex(int aqi)
{
  if (aqi <= 50)  return "#00e400";
  if (aqi <= 100) return "#ffe800";
  if (aqi <= 150) return "#ff7e00";
  if (aqi <= 200) return "#ff312e";
  if (aqi <= 300) return "#9b4fbf";
  return "#7e0023";
}

// 公共样式: 深色, 与设备屏幕的配色一致
static const char WEB_CSS[] =
  ":root{--bg:#070a0d;--card:#101a22;--bd:#1e2e3a;--fg:#e6f0f6;--mut:#7d919e;--ac:#35d6e0}"
  "*{box-sizing:border-box}"
  "body{margin:0;background:var(--bg);color:var(--fg);"
  "font:14px/1.55 -apple-system,'Segoe UI',Roboto,'PingFang SC','Microsoft YaHei',sans-serif}"
  ".wrap{max-width:780px;margin:0 auto;padding:16px}"
  "header{display:flex;align-items:center;gap:10px;padding:13px 16px;background:var(--card);"
  "border:1px solid var(--bd);border-radius:14px;margin-bottom:14px;flex-wrap:wrap}"
  ".brand{font-weight:700;letter-spacing:.4px}"
  ".brand small{display:block;color:var(--mut);font-weight:400;font-size:11.5px;"
  "font-family:ui-monospace,Consolas,monospace}"
  "nav{margin-left:auto;display:flex;gap:8px;flex-wrap:wrap}"
  "nav a{color:var(--mut);text-decoration:none;padding:6px 12px;border:1px solid var(--bd);"
  "border-radius:8px;font-size:13px}"
  "nav a.on,nav a:hover{color:#04121a;background:var(--ac);border-color:var(--ac);font-weight:600}"
  "section{background:var(--card);border:1px solid var(--bd);border-radius:14px;"
  "padding:14px 16px;margin-bottom:14px}"
  "h2{margin:0 0 8px;font-size:12px;letter-spacing:1.2px;color:var(--mut);font-weight:600}"
  ".row{display:flex;justify-content:space-between;gap:14px;padding:7px 0;"
  "border-bottom:1px dashed #16242e;font-size:13.5px}"
  ".row:last-child{border:0}.row .k{color:var(--mut);white-space:nowrap}"
  ".row .v{font-family:ui-monospace,Consolas,monospace;text-align:right;word-break:break-all}"
  ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(148px,1fr));gap:10px}"
  ".metric{background:#0c141b;border:1px solid var(--bd);border-radius:10px;padding:10px 12px}"
  ".metric .t{font-size:11px;color:var(--mut);letter-spacing:.5px}"
  ".metric .n{font-size:19px;font-weight:700;margin-top:3px;"
  "font-family:ui-monospace,Consolas,monospace}"
  ".metric .n.big{font-size:34px;line-height:1.15}"
  ".bar{height:6px;border-radius:3px;background:#16242e;overflow:hidden;margin-top:7px}"
  ".bar i{display:block;height:100%;border-radius:3px}"
  "label{display:block;margin:13px 0 6px;color:var(--mut);font-size:12.5px}"
  "input,select{width:100%;padding:10px;background:#0c141b;border:1px solid var(--bd);"
  "color:var(--fg);border-radius:8px;font-size:15px;font-family:inherit}"
  "input[type=range]{padding:0;height:28px}"
  "button{margin-top:16px;padding:11px 20px;border:0;border-radius:9px;background:var(--ac);"
  "color:#04121a;font-size:15px;font-weight:700;cursor:pointer}"
  "button.ghost{background:transparent;color:var(--fg);border:1px solid var(--bd);font-weight:500}"
  ".flex2{display:grid;grid-template-columns:1fr 1fr;gap:12px}"
  ".note{color:var(--mut);font-size:12.5px;margin-top:10px}"
  ".dot{display:inline-block;width:8px;height:8px;border-radius:50%;margin-right:6px;vertical-align:1px}"
  "table{width:100%;border-collapse:collapse;font-size:13px}"
  "th,td{text-align:left;padding:8px 6px;border-bottom:1px solid #16242e}"
  "th{color:var(--mut);font-weight:500;font-size:12px}"
  "td.mono{font-family:ui-monospace,Consolas,monospace}"
  "@media(max-width:520px){.flex2{grid-template-columns:1fr}}";

static String pageShell(const char* title, const char* active)
{
  String h;
  h.reserve(900);
  h += F("<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>");
  h += "<title>"; h += title; h += " · SD2Air</title>";
  // 样式走独立路由 /style.css 并缓存, 避免每页都带 2KB CSS 挤占本就紧张的堆
  h += F("<link rel='stylesheet' href='/style.css'>");
  h += F("</head><body><div class='wrap'><header><div class='brand'>SD2Air<small>");
  h += FW_VERSION;
  h += " · ";
  h += siteCurrentName();          // 当前监测站点, 换站后页头能立刻看出来
  h += " · ";
  h += WiFi.localIP().toString();
  h += F("</small></div><nav>");
  struct { const char* href; const char* name; } tabs[] = {
    { "/", "状态" }, { "/config", "配置" }, { "/wifi", "WiFi" }, { "/json", "JSON" }
  };
  for (int i = 0; i < 4; i++) {
    h += F("<a href='"); h += tabs[i].href; h += "'";
    if (strcmp(active, tabs[i].href) == 0) h += F(" class='on'");
    h += ">"; h += tabs[i].name; h += "</a>";
  }
  h += F("</nav></header>");
  return h;
}

static String htmlRow(const char* k, const String& v)
{
  String s;
  s.reserve(strlen(k) + v.length() + 48);
  s += F("<div class='row'><span class='k'>"); s += k;
  s += F("</span><span class='v'>"); s += v; s += F("</span></div>");
  return s;
}

// ---------------- 状态仪表盘 ----------------
static void handleStatus()
{
  if (gApMode) { handleRoot(); return; }

  int rssi = WiFi.RSSI();
  int pct  = rssiPercent(rssi);
  bool online = (WiFi.status() == WL_CONNECTED);
  const char* sigColor = (pct >= 60) ? "#00e400" : (pct >= 35 ? "#ffe800" : "#ff312e");

  String h = pageShell("设备状态", "/");
  h.reserve(7600);

  // ---- 概览 ----
  h += F("<section><h2>概览</h2><div class='grid'>");
  h += F("<div class='metric'><div class='t'>US AQI</div><div class='n big' style='color:");
  h += (cur.valid ? aqiColorHex(cur.aqi) : "#7d919e");
  h += "'>";
  h += (cur.valid ? String(cur.aqi) : String("--"));
  h += F("</div><div class='t'>");
  h += (cur.valid ? aqiText(cur.aqi) : "无数据");
  h += F("</div></div>");

  h += F("<div class='metric'><div class='t'>WiFi 信号</div><div class='n'>");
  h += String(rssi); h += F(" dBm</div><div class='bar'><i style='width:");
  h += String(pct); h += "%;background:"; h += sigColor;
  h += F("'></i></div><div class='t'>"); h += String(pct); h += F("%</div></div>");

  h += F("<div class='metric'><div class='t'>空闲内存</div><div class='n'>");
  h += String(ESP.getFreeHeap() / 1024); h += F(" KB</div><div class='t'>碎片 ");
  h += String(ESP.getHeapFragmentation()); h += F("%</div></div>");

  h += F("<div class='metric'><div class='t'>运行时长</div><div class='n' style='font-size:16px'>");
  h += fmtUptime(); h += F("</div><div class='t'>固件 v"); h += FW_VERSION; h += F("</div></div>");
  h += F("</div></section>");

  // ---- 系统资源 (CPU / RAM / Flash 占用) ----
  uint32_t freeHeap = ESP.getFreeHeap();
  uint32_t maxBlk   = ESP.getMaxFreeBlockSize();
  uint8_t  frag     = ESP.getHeapFragmentation();
  uint32_t sketch   = ESP.getSketchSize();
  uint32_t skFree   = ESP.getFreeSketchSpace();
  uint32_t skTotal  = sketch + skFree;
  int sketchPct = skTotal ? (int)((uint64_t)sketch * 100ULL / skTotal) : 0;
  // RAM 余量: 以开机时的空闲堆为基准, 能直观看出跑久了有没有泄漏
  int ramPct = gBootHeap ? (int)((uint64_t)freeHeap * 100ULL / gBootHeap) : 100;
  if (ramPct > 100) ramPct = 100;

  h += F("<section><h2>系统资源</h2><div class='grid'>");
  h += metricBar("固件占用", fmtKB(sketch, 0),
                 (fmtPct(sketch, skTotal) + " · 共 " + fmtKB(skTotal, 0)).c_str(),
                 sketchPct, pctColor(sketchPct));
  h += metricBar("RAM 余量", fmtKB(freeHeap),
                 (String("最低 ") + fmtKB(gHeapLow)).c_str(),
                 ramPct, pctColor(100 - ramPct));
  h += metricBar("堆碎片", String(frag) + "%",
                 (String("最大连续 ") + fmtKB(maxBlk)).c_str(),
                 frag, pctColor(frag));
  h += F("<div class='metric'><div class='t'>CPU</div><div class='n'>");
  h += String(ESP.getCpuFreqMHz()); h += F(" MHz</div><div class='t'>主循环 ");
  h += (gLoopHz >= 1000 ? String(gLoopHz / 1000) + "." + String((gLoopHz % 1000) / 100) + " kHz"
                        : String(gLoopHz) + " Hz");
  h += F("</div></div></div></section>");

  // ---- WiFi ----
  h += F("<section><h2>网络连接</h2>");
  h += htmlRow("连接状态",
               String(online ? "<span class='dot' style='background:#00e400'></span>已连接"
                             : "<span class='dot' style='background:#ff312e'></span>未连接"));
  h += htmlRow("WiFi 名称", esc(WiFi.SSID()));
  h += htmlRow("信号强度", String(rssi) + " dBm (" + String(pct) + "%, " + wifiStatusText(WiFi.status()) + ")");
  h += htmlRow("IP 地址", WiFi.localIP().toString());
  h += htmlRow("网关 / 掩码", WiFi.gatewayIP().toString() + " / " + WiFi.subnetMask().toString());
  h += htmlRow("DNS", WiFi.dnsIP().toString());
  h += htmlRow("信道 / BSSID", String(WiFi.channel()) + " / " + WiFi.BSSIDstr());
  h += htmlRow("MAC 地址", WiFi.macAddress());
  h += F("</section>");

  // ---- 系统详情 ----
  const char* fmode = "?";
  switch (ESP.getFlashChipMode()) {
    case FM_QIO:  fmode = "QIO";  break;
    case FM_QOUT: fmode = "QOUT"; break;
    case FM_DIO:  fmode = "DIO";  break;
    case FM_DOUT: fmode = "DOUT"; break;
    default: break;
  }
  h += F("<section><h2>系统详情</h2>");
  h += htmlRow("当前时间", nowUnix() ? (fmtLocalTime(nowUnix()) + " (UTC" +
               String(gCfg.tzHours >= 0 ? "+" : "") + String((int)gCfg.tzHours) + ")")
               : String("尚未同步 NTP"));
  h += htmlRow("运行时长", fmtUptime());

  // CPU
  h += htmlRow("CPU 主频", String(ESP.getCpuFreqMHz()) + " MHz");
  h += htmlRow("主循环频率", String(gLoopHz) + " Hz（最近 1 秒，越高说明越空闲）");

  // RAM
  h += htmlRow("RAM 空闲", String(freeHeap) + " B（" + fmtKB(freeHeap) + "）");
  h += htmlRow("RAM 最低", String(gHeapLow) + " B（" + fmtKB(gHeapLow) +
               "，开机 " + fmtKB(gBootHeap) + "）");
  h += htmlRow("最大连续块", String(maxBlk) + " B（" + fmtKB(maxBlk) + "）");
  h += htmlRow("堆碎片", String(frag) + "%");
  h += htmlRow("连续栈余量", String(ESP.getFreeContStack()) + " B");

  // Flash
  h += htmlRow("Flash 芯片", String(ESP.getFlashChipSize() / 1048576UL) + " MB" +
               "（物理 " + String(ESP.getFlashChipRealSize() / 1048576UL) + " MB, " +
               String(ESP.getFlashChipSpeed() / 1000000UL) + " MHz " + fmode + "）");
  h += htmlRow("固件占用", fmtKB(sketch, 0) + " / " + fmtKB(skTotal, 0) +
               "（" + fmtPct(sketch, skTotal) + "）");
  h += htmlRow("程序空间余量", fmtKB(skFree, 0));
  h += htmlRow("固件 MD5", fwMd5Short());

  // 运行环境
  h += htmlRow("SDK / Core", String(ESP.getSdkVersion()) + " / " + ESP.getCoreVersion());
  h += htmlRow("启动版本", "boot v" + String(ESP.getBootVersion()));
  h += htmlRow("复位原因", ESP.getResetReason());
  char chip[16];
  snprintf(chip, sizeof(chip), "%08X", (unsigned)ESP.getChipId());
  h += htmlRow("芯片 ID", String(chip));
  h += F("</section>");

  // ---- 空气质量 ----
  h += F("<section><h2>空气质量</h2>");
  h += htmlRow("数据时间", cur.valid ? String(cur.timeStr) : String("无数据"));
  h += htmlRow("PM2.5 / PM10", fmtF(cur.cPm25, 1) + " / " + fmtF(cur.cPm10, 1) + " µg/m³");
  h += htmlRow("NO2 / O3", fmtF(cur.cNo2, 1) + " / " + fmtF(cur.cO3, 1) + " µg/m³");
  h += htmlRow("SO2 / CO", fmtF(cur.cSo2, 1) + " µg/m³ / " + fmtF(cur.cCo, 3) + " mg/m³");
  h += htmlRow("温度 / 湿度", wxValid ? (String(cur.temp) + " °C / " + String(cur.humi) + " %")
                                      : String("无有效数据"));
  h += htmlRow("数据源状态", esc(lastErr) + "（连续失败 " + String(fetchFails) + " 次）");
  h += htmlRow("温湿度状态", esc(lastWxErr) + "（连续失败 " + String(wxFails) + " 次）");
  h += F("</section>");

  // ---- 显示 ----
  h += F("<section><h2>显示与采集</h2>");
  h += htmlRow("屏幕亮度", String(gCfg.brightness) + " %");
  h += htmlRow("屏幕方向", "rotation " + String(gCfg.rotation));
  h += htmlRow("刷新间隔", String(gCfg.refreshSec) + " 秒");
  h += htmlRow("监测站点", String(siteCurrentName()) + "（" + String(gCfg.lat) + ", " + String(gCfg.lon) + "）");
  h += F("</section>");

  h += F("<section><h2>操作</h2>"
         "<form method='POST' action='/refresh' style='display:inline'>"
         "<button type='submit'>立即刷新数据</button></form>"
         "<form method='POST' action='/reboot' style='display:inline;margin-left:10px'>"
         "<button type='submit' class='ghost'>重启设备</button></form>"
         "<p class='note'>页面每 30 秒自动刷新。服务仅监听内网且无认证, 请勿暴露到公网。</p>"
         "</section><script>setTimeout(function(){location.reload()},30000)</script>");
  h += F("</div></body></html>");

  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(200, "text/html; charset=utf-8", h);
}

// ---------------- 配置页 ----------------
static void handleConfigPage()
{
  if (gApMode) { redirectTo("/"); return; }

  String h = pageShell("配置", "/config");
  h.reserve(6800);
  h += F("<form method='POST' action='/save'>");

  h += F("<section><h2>显示</h2><label>屏幕亮度 <b id='bv'>");
  h += String(gCfg.brightness);
  h += F("%</b></label><input type='range' name='brightness' min='0' max='100' value='");
  h += String(gCfg.brightness);
  h += F("' oninput=\"document.getElementById('bv').textContent=this.value+'%'\">");
  h += F("<p class='note'>0 = 熄灭, 100 = 最亮。低亮度更护眼也更省电。</p>");

  h += F("<div class='flex2'><div><label>屏幕方向</label><select name='rotation'>");
  static const char* rotName[4] = { "0 · 默认", "1 · 旋转 90°", "2 · 旋转 180°", "3 · 旋转 270°" };
  for (int i = 0; i < 4; i++) {
    h += F("<option value='"); h += String(i); h += "'";
    if (gCfg.rotation == i) h += F(" selected");
    h += ">"; h += rotName[i]; h += "</option>";
  }
  h += F("</select></div>");

  h += F("<div><label>刷新间隔 (秒)</label><input type='number' name='refresh' min='");
  h += String(REFRESH_SEC_MIN);
  h += F("' max='");
  h += String(REFRESH_SEC_MAX);
  h += F("' value='");
  h += String(gCfg.refreshSec);
  h += F("'></div></div></section>");

  int curSite = siteCurrentIndex();
  h += F("<section><h2>监测站点</h2><label>站点</label>"
         "<select name='site' onchange=\"sitePick(this)\">");
  for (int i = 0; i < SITE_COUNT; i++) {
    h += F("<option value='"); h += String(i);
    h += F("' data-lat='"); h += SITE_LIST[i].lat;
    h += F("' data-lon='"); h += SITE_LIST[i].lon;
    h += F("'");
    if (curSite == i) h += F(" selected");
    h += ">"; h += SITE_LIST[i].name; h += F(" · ");
    h += SITE_LIST[i].lat; h += F(", "); h += SITE_LIST[i].lon;
    h += F("</option>");
  }
  h += F("<option value='-1'");
  if (curSite < 0) h += F(" selected");
  h += F(">自定义坐标（手动填下面的经纬度）</option></select>");
  h += F("<div class='flex2'><div><label>纬度</label><input name='lat' value='");
  h += esc(gCfg.lat);
  h += F("'></div><div><label>经度</label><input name='lon' value='");
  h += esc(gCfg.lon);
  h += F("'></div></div>");
  h += F("<label>时区偏移 (小时, 东八区填 8)</label>"
         "<input type='number' name='tz' min='-12' max='14' value='");
  h += String((int)gCfg.tzHours);
  h += F("'><p class='note'>选站点会直接替换经纬度; 保存后立刻按新坐标拉数据并重画 24h 曲线。"
         "数据来自 Open-Meteo 网格模式 (约 11 km 分辨率), 相邻区的差别会被平滑。</p>"
         "<script>function sitePick(s){if(!s)return;var o=s.options[s.selectedIndex];"
         "var la=o.getAttribute('data-lat'),lo=o.getAttribute('data-lon');"
         "var A=document.getElementsByName('lat')[0],B=document.getElementsByName('lon')[0];"
         "if(la){A.value=la;B.value=lo;}A.readOnly=!!la;B.readOnly=!!la;}</script></section>");

  h += F("<section><h2>WiFi</h2><label>SSID</label><input name='ssid' value='");
  h += esc(netCfg.ssid);
  h += F("'><label>密码</label><input type='password' name='pass' placeholder='留空表示不修改'>"
         "<p class='note'>修改 SSID 或填入密码后设备会重启并重新连接。</p></section>");

  h += F("<button type='submit'>保存设置</button>"
         "<button type='submit' formaction='/reboot' formmethod='post' "
         "class='ghost' style='margin-left:10px'>重启设备</button>");
  // 首屏按当前选中项同步经纬度输入框的只读状态
  h += F("<script>sitePick(document.getElementsByName('site')[0])</script>");
  h += F("</form></div></body></html>");

  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(200, "text/html; charset=utf-8", h);
}

// ---------------- 保存配置 ----------------
static void handleSaveCfg()
{
  if (gApMode) { handleSave(); return; }

  if (webServer.hasArg("brightness")) {
    int v = webServer.arg("brightness").toInt();
    if (v >= 0 && v <= 100) gCfg.brightness = (uint8_t)v;
  }
  if (webServer.hasArg("rotation")) {
    int v = webServer.arg("rotation").toInt();
    if (v >= 0 && v <= 3) gCfg.rotation = (uint8_t)v;
  }
  if (webServer.hasArg("refresh")) {
    long v = webServer.arg("refresh").toInt();
    if (v < REFRESH_SEC_MIN) v = REFRESH_SEC_MIN;
    if (v > REFRESH_SEC_MAX) v = REFRESH_SEC_MAX;
    gCfg.refreshSec = (uint16_t)v;
  }
  if (webServer.hasArg("tz")) {
    int v = webServer.arg("tz").toInt();
    if (v >= -12 && v <= 14) gCfg.tzHours = (int8_t)v;
  }
  // 监测站点: 下拉框索引优先 (预设坐标), -1 才用输入框里的经纬度
  bool coordChanged = false;
  String lat = webServer.arg("lat"); lat.trim();
  String lon = webServer.arg("lon"); lon.trim();
  if (webServer.hasArg("site")) {
    int idx = webServer.arg("site").toInt();
    if (idx >= 0 && idx < SITE_COUNT) {          // 合法预设: 以预设坐标为准
      lat = SITE_LIST[idx].lat;
      lon = SITE_LIST[idx].lon;
    }
  }
  float latF = lat.toFloat();
  float lonF = lon.toFloat();
  if (coordOk(lat) && latF >= -90 && latF <= 90 && lat != String(gCfg.lat)) {
    lat.toCharArray(gCfg.lat, sizeof(gCfg.lat));
    coordChanged = true;
  }
  if (coordOk(lon) && lonF >= -180 && lonF <= 180 && lon != String(gCfg.lon)) {
    lon.toCharArray(gCfg.lon, sizeof(gCfg.lon));
    coordChanged = true;
  }

  // WiFi: SSID 变了, 或密码非空才更新; 只调亮度时不会把密码清空
  bool wifiChanged = false;
  String ssid = webServer.arg("ssid"); ssid.trim();
  String pass = webServer.arg("pass");
  if (ssid.length() && ssid != String(netCfg.ssid)) {
    ssid.toCharArray(netCfg.ssid, 33);
    wifiChanged = true;
  }
  if (pass.length()) {
    pass.toCharArray(netCfg.pass, 65);
    wifiChanged = true;
  }
  if (wifiChanged) saveCfg();
  saveSysCfg();

  setBacklight(gCfg.brightness);        // 亮度立即生效
  tft.setRotation(gCfg.rotation);       // 方向立即生效

  if (wifiChanged) {
    String h = pageShell("正在重启", "/config");
    h.reserve(1200);
    h += F("<section><h2>已保存</h2><p>WiFi 配置已更新，设备正在重启并连接新网络。</p>"
           "<p class='note'>若 30 秒后仍无法访问, 请连接热点 SD2Air-Config 重新配网。</p>"
           "</section><script>setTimeout(function(){location.href='/'},15000)</script>"
           "</div></body></html>");
    webServer.send(200, "text/html; charset=utf-8", h);
    delay(400);
    ESP.restart();
    return;
  }

  // 先回响应, 屏幕重绘交给 loop (refreshScreen 要同步 NTP + 拉历史, 会阻塞数秒)
  gNeedRedraw = true;
  if (coordChanged) {
    gForceHist = true;      // 换站了, 24h 曲线缓存已失效
    gNeedFetch = true;      // 立即按新坐标拉一次实时数据
    Serial.printf("[SD2Air] site -> %s (%s, %s)\n", siteCurrentName(), gCfg.lat, gCfg.lon);
  }
  redirectTo("/");
}

// ---------------- WiFi 扫描 ----------------
static void handleWifiScan()
{
  if (gApMode) { redirectTo("/"); return; }

  int n = WiFi.scanNetworks(false, true);     // 同步扫描, 含隐藏网络
  String h = pageShell("WiFi 扫描", "/wifi");
  h.reserve(4600);
  h += F("<section><h2>周边 WiFi</h2>");
  if (n <= 0) {
    h += F("<p class='note'>未发现网络, 请稍后重试。</p>");
  } else {
    h += F("<table><tr><th>SSID</th><th>信号</th><th>信道</th><th>加密</th></tr>");
    for (int i = 0; i < n && i < 30; i++) {
      String ssid = WiFi.SSID(i);
      if (!ssid.length()) ssid = "(隐藏网络)";
      h += F("<tr><td>"); h += esc(ssid);
      if (WiFi.status() == WL_CONNECTED && ssid == WiFi.SSID())
        h += F(" <span style='color:#35d6e0;font-size:12px'>· 已连接</span>");
      h += F("</td><td class='mono'>"); h += String(WiFi.RSSI(i));
      h += F(" dBm</td><td class='mono'>"); h += String(WiFi.channel(i));
      h += F("</td><td>");
      h += (WiFi.encryptionType(i) == (uint8_t)ENC_TYPE_NONE ? "开放" : "加密");
      h += F("</td></tr>");
    }
    h += F("</table>");
  }
  WiFi.scanDelete();
  h += F("<p class='note'>共发现 "); h += String(n > 0 ? n : 0);
  h += F(" 个网络。扫描时射频会被短暂占用, 屏幕数据不受影响。</p>"
         "<p><a href='/config' style='color:#35d6e0'>去配置页修改 WiFi →</a></p></section>"
         "</div></body></html>");
  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(200, "text/html; charset=utf-8", h);
}

// ---------------- JSON 状态 ----------------
static void handleJson()
{
  if (gApMode) { redirectTo("/"); return; }

  String j;
  j.reserve(1500);
  j += F("{\"fw\":\""); j += FW_VERSION;
  j += F("\",\"uptime\":"); j += String(millis() / 1000UL);
  j += F(",\"time\":\""); j += fmtLocalTime(nowUnix());

  j += F("\",\"wifi\":{\"status\":\""); j += wifiStatusText(WiFi.status());
  j += F("\",\"ssid\":\""); j += jesc(WiFi.SSID());
  j += F("\",\"rssi\":"); j += String(WiFi.RSSI());
  j += F(",\"signal\":"); j += String(rssiPercent(WiFi.RSSI()));
  j += F(",\"ip\":\""); j += WiFi.localIP().toString();
  j += F("\",\"gw\":\""); j += WiFi.gatewayIP().toString();
  j += F("\",\"mask\":\""); j += WiFi.subnetMask().toString();
  j += F("\",\"dns\":\""); j += WiFi.dnsIP().toString();
  j += F("\",\"channel\":"); j += String(WiFi.channel());
  j += F(",\"bssid\":\""); j += jesc(WiFi.BSSIDstr());
  j += F("\",\"mac\":\""); j += WiFi.macAddress();

  j += F("\"},\"system\":{\"cpu\":"); j += String(ESP.getCpuFreqMHz());
  j += F(",\"loopHz\":"); j += String(gLoopHz);
  j += F(",\"flash\":"); j += String(ESP.getFlashChipSize());
  j += F(",\"flashReal\":"); j += String(ESP.getFlashChipRealSize());
  j += F(",\"flashSpeed\":"); j += String(ESP.getFlashChipSpeed());
  j += F(",\"heap\":"); j += String(ESP.getFreeHeap());
  j += F(",\"heapLow\":"); j += String(gHeapLow);
  j += F(",\"heapBoot\":"); j += String(gBootHeap);
  j += F(",\"maxBlock\":"); j += String(ESP.getMaxFreeBlockSize());
  j += F(",\"frag\":"); j += String(ESP.getHeapFragmentation());
  j += F(",\"contStack\":"); j += String(ESP.getFreeContStack());
  j += F(",\"sketch\":"); j += String(ESP.getSketchSize());
  j += F(",\"sketchFree\":"); j += String(ESP.getFreeSketchSpace());
  j += F(",\"sketchPct\":"); j += String(
        (ESP.getSketchSize() + ESP.getFreeSketchSpace())
          ? (unsigned)((uint64_t)ESP.getSketchSize() * 100ULL /
                       (ESP.getSketchSize() + ESP.getFreeSketchSpace())) : 0);
  j += F(",\"md5\":\""); j += fwMd5Short();
  j += F("\",\"reset\":\""); j += jesc(ESP.getResetReason());
  j += F("\",\"sdk\":\""); j += jesc(ESP.getSdkVersion());
  j += F("\",\"core\":\""); j += jesc(ESP.getCoreVersion());

  j += F("\"},\"air\":{\"valid\":"); j += (cur.valid ? "true" : "false");
  j += F(",\"aqi\":"); j += String(cur.valid ? cur.aqi : 0);
  j += F(",\"level\":\""); j += (cur.valid ? aqiText(cur.aqi) : "no data");
  j += F("\",\"pm25\":"); j += fmtF(cur.cPm25, 1);
  j += F(",\"pm10\":"); j += fmtF(cur.cPm10, 1);
  j += F(",\"no2\":"); j += fmtF(cur.cNo2, 1);
  j += F(",\"o3\":"); j += fmtF(cur.cO3, 1);
  j += F(",\"so2\":"); j += fmtF(cur.cSo2, 1);
  j += F(",\"co\":"); j += fmtF(cur.cCo, 3);
  j += F(",\"temp\":"); j += String(cur.temp);
  j += F(",\"humi\":"); j += String(cur.humi);
  j += F(",\"wxValid\":"); j += (wxValid ? "true" : "false");
  j += F(",\"wxErr\":\""); j += jesc(lastWxErr); j += '"';
  j += F(",\"time\":\""); j += jesc(cur.timeStr);
  j += F("\"},\"source\":{\"last\":\""); j += jesc(lastErr);
  j += F("\",\"fails\":"); j += String(fetchFails);

  j += F("},\"display\":{\"brightness\":"); j += String(gCfg.brightness);
  j += F(",\"rotation\":"); j += String(gCfg.rotation);
  j += F(",\"refresh\":"); j += String(gCfg.refreshSec);
  j += F(",\"site\":\""); j += jesc(String(siteCurrentName()));
  j += F("\",\"lat\":\""); j += jesc(gCfg.lat);
  j += F("\",\"lon\":\""); j += jesc(gCfg.lon);
  j += F("\",\"tz\":"); j += String((int)gCfg.tzHours);
  j += F("}}");

  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(200, "application/json; charset=utf-8", j);
}

// ---------------- 公共样式表 ----------------
static void handleCss()
{
  webServer.sendHeader("Cache-Control", "public, max-age=86400");
  webServer.send(200, "text/css; charset=utf-8", WEB_CSS);
}

// 状态页每 30 秒自动刷新, favicon 直接 204, 省掉一次整页重传
static void handleFavicon()
{
  webServer.send(204, "text/plain", "");
}

// ---------------- 手动刷新 / 重启 ----------------
static void handleRefreshNow()
{
  if (gApMode) { redirectTo("/"); return; }
  // 只置标志, 真正的拉取交给 loop: 单线程下在请求处理里同步拉数据会让浏览器干等
  gNeedFetch = true;
  redirectTo("/");
}

static void handleReboot()
{
  webServer.send(200, "text/html; charset=utf-8",
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>重启中</title><style>body{background:#070a0d;color:#e6f0f6;margin:0;"
    "font-family:-apple-system,sans-serif;display:flex;height:100vh;"
    "align-items:center;justify-content:center}</style></head><body><div "
    "style='text-align:center'><h2>设备正在重启…</h2>"
    "<p style='color:#7d919e'>约 15 秒后可重新访问</p></div></body></html>");
  delay(500);
  ESP.restart();
}

// ---------------- 路由分发 ----------------
static void handleRootDispatch()
{
  if (gApMode) handleRoot(); else handleStatus();
}

static void handleSaveDispatch()
{
  if (gApMode) handleSave(); else handleSaveCfg();
}

static void handleNotFound()
{
  if (gApMode) handlePortal(); else redirectTo("/");
}

static void setupWebServer()
{
  webServer.on("/", HTTP_GET, handleRootDispatch);
  webServer.on("/status", HTTP_GET, handleRootDispatch);
  webServer.on("/save", HTTP_POST, handleSaveDispatch);
  webServer.on("/config", HTTP_GET, handleConfigPage);
  webServer.on("/wifi", HTTP_GET, handleWifiScan);
  webServer.on("/json", HTTP_GET, handleJson);
  webServer.on("/style.css", HTTP_GET, handleCss);
  webServer.on("/favicon.ico", HTTP_GET, handleFavicon);
  webServer.on("/refresh", HTTP_POST, handleRefreshNow);
  webServer.on("/reboot", HTTP_POST, handleReboot);
  webServer.onNotFound(handleNotFound);
  webServer.begin();
  Serial.println("[SD2Air] web server on :80");
}


// =====================================================================
//  网络 / 配网 / 时间
// =====================================================================
// 用 netCfg 尝试 STA 连接, 成功返回 true
static bool trySTA()
{
  if (netCfg.ssid[0] == 0) return false;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  WiFi.persistent(false);
  if (netCfg.pass[0])
    WiFi.begin(netCfg.ssid, netCfg.pass);
  else
    WiFi.begin(netCfg.ssid);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    tft.print(".");
    delay(150);
  }
  bool ok = (WiFi.status() == WL_CONNECTED);
  if (ok) webServer.begin();   // AP->STA 切换后 socket 需重建, 否则管理页连不上
  return ok;
}

static void showConnecting(const char* which)
{
  tft.fillScreen(C_BG);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString("SD2Air", 8, 8, F_MED);
  tft.setTextColor(C_GRAY, C_BG);
  tft.drawString("Connecting...", 8, 50, F_SMALL);
  tft.setTextColor(C_GOOD, C_BG);
  tft.drawString(which, 8, 70, F_SMALL);
}

// 连上 WiFi 后停留 3 秒, 把 Web 管理页地址亮出来;
// 否则用户只能靠路由器或串口去找 IP。
static void showConnected()
{
  tft.fillScreen(C_BG);
  tft.setTextColor(C_GOOD, C_BG);
  tft.drawString("WiFi connected", 8, 60, F_MED);
  tft.setTextColor(C_GRAY, C_BG);
  tft.drawString(netCfg.ssid, 8, 90, F_SMALL);
  tft.drawString("Web console:", 8, 120, F_SMALL);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString("http://" + WiFi.localIP().toString(), 8, 138, F_SMALL);
  tft.setTextColor(C_DARKGRAY, C_BG);
  tft.drawString("AP: SD2Air-Config if lost", 8, 170, F_SMALL);
  delay(3000);
  tft.fillScreen(C_BG);
}

static void setupWiFi()
{
  loadCfg();
  seedDefaultCfg();   // 没配过 -> 用代码里默认的 WIFI_SSID/WIFI_PASS

  // 1) 有配置 -> 用它连
  if (netCfg.ssid[0] != 0) {
    Serial.printf("[SD2Air] using stored SSID '%s'\n", netCfg.ssid);
    showConnecting(netCfg.ssid);
    if (trySTA()) {
      showConnected();
      return;
    }
  }

  // 2) 没有 / 连不上 -> 进 AP 配网 (拿新配置并保存)
  enterAPMode();

  // 3) 配网拿到新 SSID, 再试连
  loadCfg();
  if (netCfg.ssid[0] != 0) {
    showConnecting(netCfg.ssid);
    if (trySTA()) {
      showConnected();
      return;
    }
  }

  // 4) 仍失败: 重新进 AP, 让用户重配
  tft.fillScreen(C_BG);
  tft.setTextColor(C_UNH, C_BG);
  tft.drawString("Connect failed, re-enter AP", 8, 80, F_MED);
  delay(500);
  enterAPMode();
}

// 获取 unix 时间戳 (UTC), 失败返回 0
static uint32_t getNtpTime()
{
  WiFiUDP udp;
  if (!udp.begin(2390)) return 0;

  uint8_t pkt[48];
  memset(pkt, 0, 48);
  pkt[0] = 0b00100011;  // LI=0 VN=4 Mode=3

  if (!udp.beginPacket(NTP_HOST, 123)) { udp.stop(); return 0; }
  udp.write(pkt, 48);
  udp.endPacket();

  uint32_t t0 = millis();
  uint32_t secs = 0;
  while (millis() - t0 < 1500) {
    int n = udp.parsePacket();
    if (n >= 48) {
      udp.read(pkt, 48);
      secs = ((uint32_t)pkt[40] << 24) | ((uint32_t)pkt[41] << 16) |
             ((uint32_t)pkt[42] << 8)  |  (uint32_t)pkt[43];
      secs -= 2208988800UL;   // NTP 纪元 1900 -> unix 1970
      break;
    }
    delay(10);
  }
  udp.stop();
  return secs;
}

// =====================================================================
//  HTTP 请求助手: 改用 ESP8266 官方 HTTPClient
//  之前手写的接收代码在弱网/分段到达时会截断正文 (日志里的 IncompleteInput),
//  导致 5 分钟刷新失败、屏幕一直显示旧数据。HTTPClient 内部已正确处理
//  Content-Length / chunked / 连接管理, 不再自己造轮子。
//  返回 HTTP 状态码; 连接/超时失败返回负数。
// =====================================================================
static int httpGet(const char* host, const String& path, String& body, int timeoutMs)
{
  body = "";
  WiFiClient wc;                      // 每次请求独立连接, 避免复用留下的脏状态
  HTTPClient http;
  http.setTimeout(timeoutMs);         // 读超时 (ms)
  http.setReuse(false);               // 不做 keep-alive 复用
  String url = String("http://") + host + path;
  if (!http.begin(wc, url)) return -1;
  http.addHeader("Accept-Encoding", "identity");   // 明确不要 gzip
  http.addHeader("User-Agent", "SD2Air/2.0");
  int code = http.GET();
  if (code > 0) {
    body = http.getString();          // 库内部已处理 chunked
  } else {
    lastErr = http.errorToString(code);
  }
  http.end();
  return code;
}

// =====================================================================
//  EPA 分段线性断点表 + 浓度<->AQI 正反变换
//  现在浓度直接来自 Open-Meteo current; 断点表用于把浓度换算成分指数
//  (concToAqi), 其中气体需先从 ug/m3 换成断点表用的 ppm/ppb 单位。
//  iAqiToConc / computeConcentrations 保留备用 (旧 AQICN 数据路径)。
// =====================================================================
static const AqiBP BP_PM25[] = {   // ug/m3 (24h)
  {0.0f, 12.0f, 0, 50}, {12.1f, 35.4f, 51, 100}, {35.5f, 55.4f, 101, 150},
  {55.5f, 150.4f, 151, 200}, {150.5f, 250.4f, 201, 300},
  {250.5f, 350.4f, 301, 400}, {350.5f, 500.4f, 401, 500}
};
static const AqiBP BP_PM10[] = {   // ug/m3 (24h)
  {0, 54, 0, 50}, {55, 154, 51, 100}, {155, 254, 101, 150},
  {255, 354, 151, 200}, {355, 424, 201, 300},
  {425, 504, 301, 400}, {505, 604, 401, 500}
};
static const AqiBP BP_O3[] = {     // ppm (8h)
  {0.000f, 0.054f, 0, 50}, {0.055f, 0.070f, 51, 100}, {0.071f, 0.085f, 101, 150},
  {0.086f, 0.105f, 151, 200}, {0.106f, 0.200f, 201, 300}
};
static const AqiBP BP_NO2[] = {    // ppb (1h)
  {0, 53, 0, 50}, {54, 100, 51, 100}, {101, 360, 101, 150},
  {361, 649, 151, 200}, {650, 1249, 201, 300},
  {1250, 1649, 301, 400}, {1650, 2049, 401, 500}
};
static const AqiBP BP_SO2[] = {    // ppb (1h)
  {0, 35, 0, 50}, {36, 75, 51, 100}, {76, 185, 101, 150},
  {186, 304, 151, 200}, {305, 604, 201, 300},
  {605, 804, 301, 400}, {805, 1004, 401, 500}
};
static const AqiBP BP_CO[] = {     // ppm (8h)
  {0.0f, 4.4f, 0, 50}, {4.5f, 9.4f, 51, 100}, {9.5f, 12.4f, 101, 150},
  {12.5f, 15.4f, 151, 200}, {15.5f, 30.4f, 201, 300},
  {30.5f, 40.4f, 301, 400}, {40.5f, 50.4f, 401, 500}
};

// PM2.5 浓度 (ug/m3) -> US EPA AQI (Open-Meteo 24h 历史换算用)
static int usAqiFromPm25(float c)
{
  if (c <= 0) return 0;
  static const float cLo[7] = {0.0f, 12.1f, 35.5f, 55.5f, 150.5f, 250.5f, 350.5f};
  static const float cHi[7] = {12.0f, 35.4f, 55.4f, 150.4f, 250.4f, 350.4f, 500.4f};
  static const int   aLo[7] = {0, 51, 101, 151, 201, 301, 401};
  static const int   aHi[7] = {50, 100, 150, 200, 300, 400, 500};
  for (int i = 0; i < 7; i++) {
    if (c <= cHi[i]) {
      int a = aLo[i] + (int)((aHi[i] - aLo[i]) * (c - cLo[i]) / (cHi[i] - cLo[i]) + 0.5f);
      return (a < 0) ? 0 : a;
    }
  }
  return 500;
}

static float iAqiToConc(float aqi, const AqiBP* bp, int n)
{
  if (aqi <= 0) return 0;
  for (int i = 0; i < n; i++) {
    if (aqi <= bp[i].aHi) {
      return bp[i].cLo + (aqi - bp[i].aLo) * (bp[i].cHi - bp[i].cLo) / (float)(bp[i].aHi - bp[i].aLo);
    }
  }
  return bp[n - 1].cHi;
}

// 浓度 -> US EPA AQI (分段线性正向变换), Open-Meteo 实时浓度换算用
static int concToAqi(float c, const AqiBP* bp, int n)
{
  if (c <= 0) return 0;
  for (int i = 0; i < n; i++) {
    if (c <= bp[i].cHi) {
      int a = bp[i].aLo + (int)((bp[i].aHi - bp[i].aLo) * (c - bp[i].cLo) / (bp[i].cHi - bp[i].cLo) + 0.5f);
      if (a < 0) a = 0;
      if (a > 500) a = 500;
      return a;
    }
  }
  return 500;
}

// 把 feed 里的 iAQI 换算成浓度 (气体再按 25C/1atm 从 ppb/ppm 换成 ug/m3、mg/m3)
static void computeConcentrations()
{
  cur.cPm25 = iAqiToConc(cur.pm25, BP_PM25, 7);                    // ug/m3
  cur.cPm10 = iAqiToConc(cur.pm10, BP_PM10, 7);                    // ug/m3
  cur.cO3   = iAqiToConc(cur.o3,   BP_O3,   5) * 1000.0f * 1.963f; // ppm -> ug/m3
  cur.cNo2  = iAqiToConc(cur.no2,  BP_NO2,  7) * 1.881f;           // ppb -> ug/m3
  cur.cSo2  = iAqiToConc(cur.so2,  BP_SO2,  7) * 2.618f;           // ppb -> ug/m3
  cur.cCo   = iAqiToConc(cur.co,   BP_CO,   7) * 1.145f;           // ppm -> mg/m3
}

// =====================================================================
//  温湿度: 独立请求 (api.open-meteo.com, 与空气质量不同 host)
//  为什么单独拆出来:
//   1. 紧跟在大请求后面发第二个连接时, 经常连不上/超时 -> 温度恒为 0;
//      现在由 loop 延迟 1.5s 单独发起, 两个连接不挤在一起。
//   2. 失败时不再把 0 写进 cur.temp, 保留上一次的有效值;
//      从没成功过则显示 "--", 不再假装 0 度。
//   3. 两套接口写法互为兜底: current=... (默认) / current_weather=true (旧写法)。
//   4. 解析不建 JSON 文档 (响应只有 ~370 字节, 直接找字段), 既不占堆也不受
//      过滤器/文档容量影响 —— 之前"数据源 ok 但温度 0"就是解析这一步悄悄失败。
// =====================================================================
// 取 "key": 后面的数值; 字段缺失、值为 null/字符串 时返回 NAN
static float wxNumAfter(const String& body, int from, const char* key)
{
  String pat = String("\"") + key + "\":";
  int p = body.indexOf(pat, from);
  if (p < 0) return NAN;
  p += (int)pat.length();
  int n = (int)body.length();
  while (p < n && (body[p] == ' ' || body[p] == '\t')) p++;
  if (p >= n) return NAN;
  char c = body[p];
  if (c != '-' && c != '+' && c != '.' && (c < '0' || c > '9')) return NAN;  // null / "°C" / 对象
  char buf[16];
  int k = 0;
  while (p < n && k < 15 &&
         ((body[p] >= '0' && body[p] <= '9') || body[p] == '-' || body[p] == '+' ||
          body[p] == '.' || body[p] == 'e' || body[p] == 'E'))
    buf[k++] = body[p++];
  buf[k] = 0;
  return atof(buf);
}

static bool fetchWeather()
{
  lastWxTry = millis();
  if (WiFi.status() != WL_CONNECTED) { lastWxErr = "wifi down"; return false; }

  for (int attempt = 0; attempt < 3; attempt++) {
    bool legacy = (attempt >= 2);        // 第 3 次换成 current_weather 旧写法
    String path = String("/v1/forecast?latitude=") + gCfg.lat + "&longitude=" + gCfg.lon;
    if (legacy) path += F("&current_weather=true");
    else        path += F("&current=temperature_2m,relative_humidity_2m&timezone=UTC&timeformat=unixtime");

    String body;
    int code = httpGet(OM_WEATHER_HOST, path, body, 10000);
    Serial.printf("[SD2Air] WX try%d(%s) http=%d len=%u\n",
                  attempt, legacy ? "cw" : "cur", code, (unsigned)body.length());

    if (code == 200 && body.length() > 0) {
      // current_units 里也有同名字段但值是字符串, 所以从 "current": 之后开始找
      int base = body.indexOf(legacy ? "\"current_weather\":" : "\"current\":");
      float t = NAN, hu = NAN;
      if (base >= 0) {
        t  = wxNumAfter(body, base, legacy ? "temperature" : "temperature_2m");
        hu = wxNumAfter(body, base, "relative_humidity_2m");
      }
      // 合理性校验: null / 缺字段 / 异常值都不采纳
      if (!isnan(t) && t > -60.0f && t < 60.0f) {
        cur.temp = (int)(t >= 0 ? t + 0.5f : t - 0.5f);
        if (!isnan(hu) && hu >= 1.0f && hu <= 100.0f)
          cur.humi = (int)(hu + 0.5f);
        wxValid = true; wxFails = 0; lastWxErr = "ok";
        Serial.printf("[SD2Air] WX ok T=%.1f H=%.1f -> %d/%d\n",
                      t, hu, cur.temp, cur.humi);
        return true;
      }
      lastWxErr = "wx field missing";
      Serial.printf("[SD2Air] WX no value, body=%.140s\n", body.c_str());
    } else {
      lastWxErr = String("wx http ") + String(code);
    }
    delay(1200);
  }

  wxFails++;
  Serial.printf("[SD2Air] WX FAILED: %s (keep last %d/%d valid=%d)\n",
                lastWxErr.c_str(), cur.temp, cur.humi, (int)wxValid);
  return false;
}

// =====================================================================
//  实时数据: 改用 Open-Meteo current (按小时滚动更新, 不像 AQICN 站点会卡住)
//  - air-quality current: 6 项污染物浓度 (ug/m3) -> 各自 iAQI -> US AQI 取最大值
//  - weather current: 温度/湿度 (15 分钟更新)
//  - AQICN 的 time.v 是"墙上时间当 epoch", Open-Meteo 的 unixtime 是标准 UTC epoch,
//    时间轴与曲线本就按标准 epoch 处理, 数据源统一后不必再换算。
// =====================================================================
static bool fetchRealtime()
{
  // ---- 1. 空气质量 current ----
  String aqPath = String("/v1/air-quality?latitude=") + gCfg.lat + "&longitude=" + gCfg.lon
                  + "&current=pm10,pm2_5,carbon_monoxide,nitrogen_dioxide,sulphur_dioxide,ozone"
                  + "&timezone=UTC&timeformat=unixtime";
  String body;
  int code = 0;
  for (int attempt = 0; attempt < 3; attempt++) {
    code = httpGet(OM_HOST, aqPath, body, 15000);
    if (code > 0 && body.indexOf("\"pm2_5\"") >= 0) break;
    Serial.printf("[SD2Air] AQ current try%d http=%d len=%u\n",
                  attempt, code, (unsigned)body.length());
    delay(1200);
  }
  if (code <= 0 || body.indexOf("\"pm2_5\"") < 0) {
    lastErr = "aq current failed";
    fetchFails++;
    Serial.printf("[SD2Air] AQ current FAILED: %s\n", lastErr.c_str());
    return false;
  }

  DynamicJsonDocument aqFilter(256);
  aqFilter["current"]["time"] = true;
  aqFilter["current"]["pm2_5"] = true;
  aqFilter["current"]["pm10"] = true;
  aqFilter["current"]["carbon_monoxide"] = true;
  aqFilter["current"]["nitrogen_dioxide"] = true;
  aqFilter["current"]["sulphur_dioxide"] = true;
  aqFilter["current"]["ozone"] = true;
  DynamicJsonDocument doc(1024);
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(aqFilter));
  if (err) {
    lastErr = err.c_str(); fetchFails++;
    Serial.printf("[SD2Air] AQ json error: %s\n", lastErr.c_str());
    return false;
  }

  JsonObject aq = doc["current"];
  float pm25 = aq["pm2_5"] | -1.0f;
  if (pm25 < 0) { lastErr = "no pm2_5"; fetchFails++; return false; }

  // Open-Meteo 浓度单位: pm2_5/pm10/NO2/SO2/O3 = ug/m3, CO = ug/m3 (屏幕显示 mg/m3)
  cur.cPm25 = pm25;
  cur.cPm10 = aq["pm10"] | 0.0f;
  cur.cO3   = aq["ozone"] | 0.0f;
  cur.cNo2  = aq["nitrogen_dioxide"] | 0.0f;
  cur.cSo2  = aq["sulphur_dioxide"] | 0.0f;
  cur.cCo   = (aq["carbon_monoxide"] | 0.0f) / 1000.0f;   // ug/m3 -> mg/m3

  // 各污染物分指数 (dominantPollutant 用): 气体先从 ug/m3 换回 EPA 断点表单位
  //   O3 ppm  = ug/m3 / 1963 ; NO2 ppb = ug/m3 / 1.881
  //   SO2 ppb = ug/m3 / 2.618 ; CO ppm = mg/m3 / 1.145
  cur.pm25 = (float)concToAqi(cur.cPm25, BP_PM25, 7);
  cur.pm10 = (float)concToAqi(cur.cPm10, BP_PM10, 7);
  cur.o3   = (float)concToAqi(cur.cO3  / 1963.0f, BP_O3,  5);
  cur.no2  = (float)concToAqi(cur.cNo2 / 1.881f, BP_NO2, 7);
  cur.so2  = (float)concToAqi(cur.cSo2 / 2.618f, BP_SO2, 7);
  cur.co   = (float)concToAqi(cur.cCo  / 1.145f, BP_CO,  7);

  // US AQI = 各分指数最大值 (EPA 定义)
  int aqi = (int)cur.pm25;
  if (cur.pm10 > aqi) aqi = (int)cur.pm10;
  if (cur.o3   > aqi) aqi = (int)cur.o3;
  if (cur.no2  > aqi) aqi = (int)cur.no2;
  if (cur.so2  > aqi) aqi = (int)cur.so2;
  if (cur.co   > aqi) aqi = (int)cur.co;
  cur.aqi = (aqi > 500) ? 500 : aqi;
  snprintf(cur.aqiText, sizeof(cur.aqiText), "%d", cur.aqi);
  strncpy(cur.city, CITY_LABEL, sizeof(cur.city) - 1);
  cur.city[sizeof(cur.city) - 1] = 0;

  // 数据时间 = Open-Meteo current.time (标准 UTC epoch, 当前整点)
  cur.timeTs = aq["time"] | 0UL;
  uint32_t localTs = cur.timeTs + gCfg.tzHours * 3600UL;
  snprintf(cur.timeStr, sizeof(cur.timeStr), "%02d:%02d",
           (int)((localTs / 3600UL) % 24), (int)((localTs / 60UL) % 60));

  // ---- 2. 温湿度单独走 fetchWeather(): 与空气质量请求错开执行 ----
  // 之前在这里紧接着发第二个请求, 经常拿不到数据 -> 温度恒显示 0。
  // 现在只预约, 由 loop 稍后（1.5s）单独发起, 并带重试与 last-good 保留。
  gWxAt = millis() + 1500;

  cur.valid = true;
  fetchFails = 0;
  lastErr = "ok";
  // UPD 显示数据观测时间, 保证"时间"和"数据"始终来自同一次请求
  lastOkTs = cur.timeTs;
  Serial.printf("[SD2Air] AQ ok aqi=%d pm25=%.1fug o3=%.0fug T=%d H=%d time=%s\n",
                cur.aqi, cur.cPm25, cur.cO3, cur.temp, cur.humi, cur.timeStr);
  return true;
}

// =====================================================================
//  24h 历史曲线: Open-Meteo 小时级 PM2.5 -> US AQI
//  开机直接拉取过去 24 小时数据, 不用等本机攒满 24h。末端一个点用实时
//  AQI 覆盖, 保证曲线右端与大数字一致; 拉取失败时保留上次缓存。
// =====================================================================
static bool fetchHistory(CurvePoint* out, int* n, uint32_t nowTs)
{
  *n = 0;
  if (nowTs == 0) return false;

  String path = String("/v1/air-quality?latitude=") + gCfg.lat + "&longitude=" + gCfg.lon
                + "&hourly=pm2_5&past_hours=25&forecast_hours=1&timezone=UTC";

  for (int attempt = 0; attempt < 3; attempt++) {
    String body;
    int code = httpGet(OM_HOST, path, body, 20000);
    Serial.printf("[SD2Air] history try%d http=%d len=%u\n",
                  attempt, code, (unsigned)body.length());
    if (code <= 0 || body.length() == 0) { delay(1500); continue; }
    if (body.indexOf("\"pm2_5\"") < 0) {
      Serial.printf("[SD2Air] history: no pm2_5, body=%.40s\n", body.c_str());
      return false;
    }

    DynamicJsonDocument filter(256);
    filter["hourly"]["pm2_5"] = true;
    DynamicJsonDocument doc(2048);
    DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
    if (err) {
      Serial.printf("[SD2Air] history json error: %s\n", err.c_str());
      delay(1500);
      continue;
    }

    JsonArray arr = doc["hourly"]["pm2_5"];
    int total = arr.size();
    if (total <= 0) {
      Serial.println("[SD2Air] history: empty array");
      delay(1500);
      continue;
    }

    uint32_t base = nowTs - (nowTs % 3600UL);   // 对齐到整点
    int cnt = 0;
    for (int i = 0; i < total && cnt < CURVE_SLOTS; i++) {
      if (arr[i].isNull()) continue;
      float pm = arr[i].as<float>();
      if (pm < 0) continue;
      long ts = (long)base - (long)(total - 1 - i) * 3600L;
      out[cnt].ts = (uint32_t)ts;
      out[cnt].aqi = (uint16_t)usAqiFromPm25(pm);
      cnt++;
    }
    if (cnt == 0) { delay(1500); continue; }
    *n = cnt;
    Serial.printf("[SD2Air] history ok points=%d (raw=%d)\n", cnt, total);
    return true;
  }
  Serial.println("[SD2Air] history FAILED");
  return false;
}

// 24h 历史曲线缓存: 每小时拉一次 Open-Meteo, 失败则保留旧缓存
static CurvePoint apiCurve[CURVE_SLOTS];
static int apiCurveN = 0;
static unsigned long lastHistTry = 0;
static bool histTried = false;

static int tryApiHistory(uint32_t nowTs)
{
  unsigned long now = millis();
  if (gForceHist || !histTried || now - lastHistTry >= (unsigned long)HIST_SEC * 1000) {
    gForceHist = false;
    histTried = true;
    lastHistTry = now;
    int n = 0;
    if (fetchHistory(apiCurve, &n, nowTs)) apiCurveN = n;
    // 失败时保留旧缓存; 若从未成功则曲线为空, 不再回退 EEPROM
  }
  if (apiCurveN <= 0) { nDisp = 0; return 0; }
  memcpy(disp, apiCurve, sizeof(CurvePoint) * apiCurveN);
  nDisp = apiCurveN;
  // 末端对齐实时 AQI: 曲线右端 = 顶部大数字
  if (cur.valid) {
    disp[nDisp - 1].ts = cur.timeTs ? cur.timeTs : nowTs;
    disp[nDisp - 1].aqi = (uint16_t)cur.aqi;
  }
  return nDisp;
}

// =====================================================================
//  UI 绘制
// =====================================================================
static uint16_t aqiColor(int aqi)
{
  if (aqi <= 50)  return C_GOOD;
  if (aqi <= 100) return C_MOD;
  if (aqi <= 150) return C_USG;
  if (aqi <= 200) return C_UNH;
  if (aqi <= 300) return C_VUNH;
  return C_HAZ;
}

static const char* aqiText(int aqi)
{
  if (aqi <= 50)  return "Good";
  if (aqi <= 100) return "Moderate";
  if (aqi <= 150) return "Sensitive";
  if (aqi <= 200) return "Unhealthy";
  if (aqi <= 300) return "V.Unhealthy";
  return "Hazardous";
}

// 按比例把等级色调进卡片底色, 用于等级胶囊等弱背景
static uint16_t mixColor(uint16_t base, uint16_t tint, uint8_t pct)
{
  int ar = (base >> 11) & 0x1F, ag = (base >> 5) & 0x3F, ab = base & 0x1F;
  int br = (tint >> 11) & 0x1F, bg = (tint >> 5) & 0x3F, bb = tint & 0x1F;
  int r = ar + (br - ar) * pct / 100;
  int g = ag + (bg - ag) * pct / 100;
  int b = ab + (bb - ab) * pct / 100;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static uint16_t dimColor(uint16_t c, uint8_t pct)
{
  int r = ((c >> 11) & 0x1F) * pct / 100;
  int g = ((c >> 5) & 0x3F) * pct / 100;
  int b = (c & 0x1F) * pct / 100;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static void drawCard(int x, int y, int w, int h, uint16_t border)
{
  tft.fillRoundRect(x, y, w, h, 4, C_PANEL);
  tft.drawRoundRect(x, y, w, h, 4, border);
}

// 找贡献最大的污染物 (按 iAQI 分指数), 用于主视觉卡片和明细高亮
static void dominantPollutant(char* out, size_t len)
{
  static const char* names[6] = { "PM2.5", "PM10", "NO2", "SO2", "O3", "CO" };
  float vals[6] = { cur.pm25, cur.pm10, cur.no2, cur.so2, cur.o3, cur.co };
  int best = 0;
  if (!cur.valid) { out[0] = 0; return; }
  for (int i = 1; i < 6; i++) if (vals[i] > vals[best]) best = i;
  strncpy(out, names[best], len - 1);
  out[len - 1] = 0;
}

// 顶部状态条: 城市 + 新鲜度指示点 + 本地时间
static void drawHeader(uint32_t nowTs)
{
  tft.fillRect(0, 0, 240, 22, C_PANEL2);
  tft.drawLine(0, 22, 240, 22, C_BORDER);

  tft.setTextColor(C_GRAY, C_PANEL2);
  tft.drawString("SH / ZHANGJIANG", 8, 7, F_SMALL);

  uint16_t dot = C_GOOD;                                  // 绿: 数据新鲜
  if (!cur.valid) dot = C_UNH;                            // 红: 无数据
  else if (cur.timeTs && nowTs > cur.timeTs + 3600UL) dot = C_MOD;  // 黄: 超过 1h
  tft.fillCircle(180, 10, 3, dot);

  uint32_t local = nowTs + gCfg.tzHours * 3600UL;
  int hh = (int)(local / 3600UL) % 24;
  int mm = (int)(local / 60UL) % 60;
  char s[8];
  snprintf(s, sizeof(s), "%02d:%02d", hh, mm);
  tft.setTextColor(C_WHITE, C_PANEL2);
  tft.drawRightString(s, 232, 7, F_SMALL);
}

// 主视觉卡: 48px AQI 数字 + 等级胶囊 + 主要污染物
static void drawHero()
{
  uint16_t col = cur.valid ? aqiColor(cur.aqi) : C_GRAY;
  drawCard(6, 28, 228, 60, C_BORDER);
  tft.fillRect(6, 28, 4, 60, col);                        // 左侧等级色条

  char big[8];
  if (cur.valid) snprintf(big, sizeof(big), "%d", cur.aqi);
  else snprintf(big, sizeof(big), "--");
  // 数字单独下移 4px; 右对齐到 x=100 (1~3 位数右边缘一致), 其余元素位置不变
  tft.setTextColor(C_GRAY, C_PANEL);
  tft.drawString("US AQI", 18, 29, F_SMALL);
  // 背景必须透明: TFT_eSPI 带背景色的文字会按字体包围盒(48px)整块填充,
  // y=42 时填充到 y=89, 而卡片边框底边在 y=87 -> 多涂出边框 2 像素。
  // 卡片本身已铺 C_PANEL, 单参数 setTextColor 即透明背景, 位置保持 y=42 不变。
  tft.setTextColor(col);
  tft.drawRightString(big, 100, 42, F_HUGE);              // 48px 大数字, 底边 y=90

  uint16_t pillBg = mixColor(C_PANEL, col, 22);
  tft.fillRoundRect(112, 38, 116, 22, 5, pillBg);
  tft.drawRoundRect(112, 38, 116, 22, 5, col);
  tft.setTextColor(col, pillBg);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(cur.valid ? aqiText(cur.aqi) : "no data", 170, 49, F_MED);
  tft.setTextDatum(TL_DATUM);

  char mainName[8];
  dominantPollutant(mainName, sizeof(mainName));
  tft.setTextColor(C_GRAY, C_PANEL);
  if (cur.valid) {
    char s[16];
    snprintf(s, sizeof(s), "MAIN %s", mainName);
    tft.drawString(s, 112, 65, F_SMALL);
  } else {
    tft.drawString("no data", 112, 65, F_SMALL);
  }
  // 显示数据观测时间, 与本次数据同源, 不再出现"时间新、数据旧"
  {
    char s[14];
    if (lastOkTs) {
      uint32_t local = lastOkTs + gCfg.tzHours * 3600UL;
      snprintf(s, sizeof(s), "UPD %02d:%02d",
               (int)(local / 3600UL) % 24, (int)(local / 60UL) % 60);
    } else {
      snprintf(s, sizeof(s), "UPD --:--");
    }
    tft.drawString(s, 112, 74, F_SMALL);   // 单独上移 4px, 与 MAIN 行间距更舒展
  }
}

// 趋势卡: 24h 面积曲线 + 最低/最高摘要
static void drawTrend(uint32_t nowTs, int n, int maxAqi)
{
  drawCard(6, 92, 228, 72, C_BORDER);
  tft.setTextColor(C_WHITE, C_PANEL);
  tft.drawString("24H TREND", 12, 95, F_SMALL);
  // 不显示数据来源提示 / MIN / MAX / 纵坐标数值, 只表达趋势

  const int x0 = 12, x1 = 228, yTop = 110, yBot = 152;
  const int cw = x1 - x0, ch = yBot - yTop;
  int step = (maxAqi > 300) ? 100 : 50;
  int yCap = (maxAqi + step - 1) / step * step;
  if (yCap < 50) yCap = 50;
  if (yCap > 500) { yCap = 500; step = 100; }

  // 仅保留横向参考线, 不标注纵坐标数值
  for (int g = 0; g <= yCap; g += step) {
    int yy = yBot - (int)((long)g * ch / yCap);
    tft.drawLine(x0, yy, x1, yy, g == 0 ? C_BORDER : dimColor(C_BORDER, 80));
  }
  int xm = (x0 + x1) / 2;
  tft.drawLine(xm, yTop, xm, yBot, dimColor(C_BORDER, 70));

  tft.setTextColor(C_GRAY, C_PANEL);
  tft.drawString("-24h", x0, 154, F_SMALL);
  tft.drawString("-12h", xm - 12, 154, F_SMALL);
  tft.drawRightString("NOW", x1, 154, F_SMALL);

  // 横轴映射到 24h 窗口; 超出窗口的旧采样直接跳过, 不再堆在左边缘
  uint32_t win0 = nowTs - 24 * 3600UL;
  auto xOf = [&](uint32_t ts) -> int {
    if (ts < win0) return x0;
    if (ts > nowTs) return x1;
    return x0 + (int)((long)(ts - win0) * cw / (nowTs - win0));
  };
  auto yOf = [&](uint16_t a) -> int {
    int yy = yBot - (int)((long)a * ch / yCap);
    if (yy < yTop) yy = yTop;
    return yy;
  };

  int prevX = -1, prevY = -1;
  for (int i = 0; i < n; i++) {
    if (disp[i].ts < win0 || disp[i].ts > nowTs + 60UL) continue;
    int xx = xOf(disp[i].ts);
    int yy = yOf(disp[i].aqi);
    if (prevX >= 0) {
      tft.fillTriangle(prevX, prevY, xx, yy, prevX, yBot, C_AREA);
      tft.fillTriangle(xx, yy, prevX, yBot, xx, yBot, C_AREA);
      tft.drawLine(prevX, prevY, xx, yy, C_LINE);
    }
    tft.fillCircle(xx, yy, 1, C_WHITE);
    prevX = xx; prevY = yy;
  }
}

// 明细卡: 2x4 网格, 贡献最大的污染物描边高亮, 底部细条表示相对强度
struct Tile {
  const char* name;
  float val;
  const char* unit;
  int dec;
  float iaqi;      // <0 表示温湿度, 无 AQI 等级色
  float frac;      // 0..1, 底部指示条长度
};

static void drawDetail()
{
  // 浓度直接来自 Open-Meteo current:
  // PM2.5/PM10/O3/NO2/SO2 = ug/m3, CO = mg/m3
  Tile tile[8] = {
    { "PM2.5", cur.cPm25,       "ug", 1, cur.pm25, cur.pm25 / 150.0f },
    { "PM10",  cur.cPm10,       "ug", 0, cur.pm10, cur.pm10 / 150.0f },
    { "NO2",   cur.cNo2,        "ug", 0, cur.no2,  cur.no2  / 150.0f },
    { "SO2",   cur.cSo2,        "ug", 0, cur.so2,  cur.so2  / 150.0f },
    { "O3",    cur.cO3,         "ug", 0, cur.o3,   cur.o3   / 150.0f },
    { "CO",    cur.cCo,         "mg", 2, cur.co,   cur.co   / 150.0f },
    { "TEMP",  (float)cur.temp, "C",  0, -1.0f,    cur.temp / 40.0f  },
    { "HUM",   (float)cur.humi, "%",  0, -1.0f,    cur.humi / 100.0f }
  };

  int worst = -1;
  if (cur.valid) {
    float wv = 0;
    for (int i = 0; i < 6; i++) {
      if (tile[i].iaqi > wv) { wv = tile[i].iaqi; worst = i; }
    }
    if (wv <= 0) worst = -1;
  }

  for (int i = 0; i < 8; i++) {
    int x = 8 + (i % 4) * 58;
    int y = 168 + (i / 4) * 36;
    bool hot = (i == worst);
    uint16_t tc = (i < 6) ? aqiColor((int)tile[i].iaqi) : C_ACCENT;

    tft.fillRoundRect(x, y, 54, 32, 3, C_PANEL);
    tft.drawRoundRect(x, y, 54, 32, 3, hot ? tc : C_BORDER);

    tft.setTextColor(C_GRAY, C_PANEL);
    tft.drawString(tile[i].name, x + 5, y + 3, F_SMALL);

    char s[16];
    // 温湿度有独立有效标志: 没拿到就显示 "--", 不显示假的 0
    bool hasVal = (i >= 6) ? wxValid : cur.valid;
    if (hasVal) snprintf(s, sizeof(s), "%.*f", tile[i].dec, tile[i].val);
    else snprintf(s, sizeof(s), "--");
    tft.setTextColor(hot ? tc : C_WHITE, C_PANEL);
    tft.drawString(s, x + 5, y + 14, F_MED);

    tft.setTextColor(C_GRAY, C_PANEL);
    tft.drawString(tile[i].unit, x + 40, y + 21, F_SMALL);

    float f = tile[i].frac;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    tft.fillRect(x, y + 30, (int)(f * 54), 2, tc);
  }
}

static void refreshScreen()
{
  tft.fillScreen(C_BG);
  // 时间基准: 优先 NTP, 失败则用数据时间 (保证曲线横轴与采样点一致)
  uint32_t ntp = getNtpTime();
  if (ntp) { gNtpBase = ntp; gNtpAt = millis(); }   // Web 页据此推算当前时间, 不必再发 NTP 包
  uint32_t nowTs = ntp;
  if (nowTs == 0) nowTs = cur.timeTs;
  if (nowTs == 0) nowTs = millis() / 1000 + 1796600000UL;

  // 曲线: Open-Meteo 24h 历史 (末端用实时 AQI 对齐), 失败保留上次缓存
  int n = tryApiHistory(nowTs);

  // 求曲线最大 AQI 用于 y 轴
  int maxAqi = 0;
  for (int i = 0; i < n; i++) if (disp[i].aqi > maxAqi) maxAqi = disp[i].aqi;
  if (cur.aqi > maxAqi) maxAqi = cur.aqi;
  if (maxAqi < 50) maxAqi = 50;
  if (maxAqi > 500) maxAqi = 500;     // US AQI 上限, 防止纵轴被异常值撑爆

  drawHeader(nowTs);
  drawHero();
  drawTrend(nowTs, n, maxAqi);
  drawDetail();
}

// =====================================================================
//  setup / loop
// =====================================================================
// 设置背光亮度(百分比)。背光由 P-MOS 低电平点亮, 所以 PWM 高电平占空比 = 100% - 亮度。
// 与原厂 analogWrite(5, 1023 - LCD_BL_PWM*10) 同一套换算关系。
// 注: 必须放在自定义类型(CurvePoint 等)声明之后, 否则 Arduino 自动生成的
// 函数原型会被插到类型声明之前而编译失败。
static void setBacklight(uint8_t percent)
{
  if (percent > 100) percent = 100;
  pinMode(BL_PIN, OUTPUT);
  if (percent == 0)   { digitalWrite(BL_PIN, BL_OFF); return; }   // 全灭
  if (percent >= 100) { digitalWrite(BL_PIN, BL_ON);  return; }   // 全亮
  analogWriteFreq(1000);                                          // 1kHz, 避免可见闪烁
  analogWriteRange(1023);
  analogWrite(BL_PIN, (uint32_t)(1023 - percent * 10));
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("[SD2Air] start");
  // 打印上次复位原因 / 崩溃现场, 便于定位重启循环
  Serial.printf("[SD2Air] reset reason: %s\n", ESP.getResetReason().c_str());
  {
    struct rst_info* ri = ESP.getResetInfoPtr();
    Serial.printf("[SD2Air] rst=%u exccause=%u epc1=0x%08x epc2=0x%08x epc3=0x%08x excvaddr=0x%08x depc=0x%08x\n",
                  (unsigned)ri->reason, (unsigned)ri->exccause,
                  (unsigned)ri->epc1, (unsigned)ri->epc2, (unsigned)ri->epc3,
                  (unsigned)ri->excvaddr, (unsigned)ri->depc);
  }
  Serial.printf("[SD2Air] free heap=%u\n", ESP.getFreeHeap());
  Serial.flush();

  // EEPROM: WiFi 配网信息 + 系统配置 (亮度/方向/刷新间隔/定位) 共用。
  // 必须早于背光与 TFT 初始化, 因为这两者都要用到配置值。
  EEPROM.begin(1024);
  Serial.println("[SD2Air] eeprom ok");
  if (!loadSysCfg()) {                  // 首次上电 / 老固件升级 -> 写默认值
    sysCfgDefaults();
    saveSysCfg();
    Serial.println("[SD2Air] syscfg defaulted");
  }
  Serial.flush();

  setBacklight(gCfg.brightness);        // 背光 PWM 调光
  Serial.printf("[SD2Air] backlight=%u%% (GPIO%d PWM)\n", gCfg.brightness, BL_PIN);

  tft.init();
  Serial.println("[SD2Air] tft init done");
  tft.setRotation(gCfg.rotation);   // 屏幕方向 (可在 Web 配置页调整)
  tft.invertDisplay(1); // 与原固件一致: ST7789 面板需要反色, 否则黑底显示成白底

  // 启动自检: 先闪一块亮色, 用来确认背光/屏幕/固件确实在运行
  tft.fillScreen(0x02E0);            // 亮青绿
  tft.setTextColor(0xFFFF, 0x02E0);
  tft.drawString("SD2Air", 30, 60, F_BIG);
  tft.drawString("booting...", 30, 110, F_MED);
  Serial.println("[SD2Air] splash drawn");
  Serial.flush();
  delay(1000);
  tft.fillScreen(C_BG);
  Serial.println("[SD2Air] splash done");
  Serial.flush();

  setupWebServer();                  // 注册路由并启动 (AP 配网 / STA 管理共用)
  setupWiFi();
  Serial.println("[SD2Air] setupWiFi returned");
  Serial.flush();
  lastFetch = millis();

  // 首次拉取
  fetchRealtime();
  refreshScreen();

  // RAM 余量基准: 取 WiFi + Web 服务 + 首屏都就绪后的空闲堆,
  // 之后如果持续下降就说明有泄漏 (系统页会显示"最低")
  gBootHeap = ESP.getFreeHeap();
  gHeapLow  = gBootHeap;
  gLoopT0   = millis();
  Serial.printf("[SD2Air] ready, aqi=%d valid=%d\n", cur.aqi, cur.valid);
}

void loop()
{
  unsigned long now = millis();

  updateUtilStats();     // 记录最低空闲堆 / 主循环频率 (系统页用)

  // 内网管理页: 每次 loop 都要服务, 否则请求会超时
  webServer.handleClient();

  // Web 配置页改了亮度/方向 -> 在这里重绘, 不阻塞 HTTP 响应
  if (gNeedRedraw) {
    gNeedRedraw = false;
    refreshScreen();
  }

  // Web 点了"立即刷新" -> 在这里拉取 (含失败重试, 可能耗时数秒)
  if (gNeedFetch) {
    gNeedFetch = false;
    if (fetchRealtime()) {
      lastFetch = millis();
      gNeedRedraw = true;
    }
  }

  // 温湿度: 与空气质量请求错开 1.5s 单独发起 (fetchRealtime 里已预约)
  if (gWxAt && (int32_t)(millis() - gWxAt) >= 0) {
    gWxAt = 0;
    if (fetchWeather()) gNeedRedraw = true;
  }
  // 一直没取到过温湿度 -> 每 5 分钟补一次, 避免整屏永远 "--"
  else if (!gWxAt && !wxValid && !gApMode && WiFi.status() == WL_CONNECTED &&
           millis() - lastWxTry > 300000UL) {
    gWxAt = millis() + 1500;
  }

  // 心跳: 串口每 5s 打一次, 判断固件是否还活着
  static unsigned long lastBeat = 0;
  if (now - lastBeat >= 5000) {
    lastBeat = now;
    Serial.printf("[SD2Air] alive, heap=%u\n", ESP.getFreeHeap());
  }

  // 定期刷新实时数据
  if (now - lastFetch >= (unsigned long)gCfg.refreshSec * 1000UL) {
    lastFetch = now;
    bool ok = fetchRealtime();
    if (ok) {
      refreshScreen();
      Serial.printf("[SD2Air] refresh aqi=%d pm25=%.1fug time=%s\n",
                    cur.aqi, cur.cPm25, cur.timeStr);
    } else {
      // 拉取失败: 保留上次数据, 在状态条显示 RETRY, 并把下次重试提前到 30 秒后
      lastFetch = now - (unsigned long)gCfg.refreshSec * 1000UL + RETRY_SEC * 1000UL;
      tft.fillRect(136, 4, 40, 14, C_PANEL2);
      tft.setTextColor(C_UNH, C_PANEL2);
      tft.drawString("RETRY", 140, 7, F_SMALL);
      Serial.printf("[SD2Air] refresh fail: %s (retry in %ds)\n", lastErr.c_str(), RETRY_SEC);
    }
  }
}
