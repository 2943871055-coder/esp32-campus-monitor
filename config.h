/*
 * config.h — 终极 ESP32 工程：公告检测 + 校园网自动登录 + 智能插座 + NTFY
 * ---------------------------------------------------------------------------
 * 合并来源：
 *   1) CAMPUS_ESP32S3_v2   —— 公告检测（附件/验证码 OCR/邮件）、校园网认证
 *   2) BLE_Plug_Ctrl    —— 易微联 zx 广播协议控制智能插座 + NTFY 指令通道
 *
 * 双模式（SLEEP 只在本次运行有效，复位/断电回 WAKE）：
 *   WAKE  —— 上电默认。常在线，9:00~21:00 每 30 分钟扫描一次公告并推送；
 *            实时轮询 NTFY，可直接开关插座。
 *   SLEEP —— 平时深睡：不联网、不收 NTFY、蓝牙关闭、任何输入无反应。
 *            每天只在 18:00 醒来一次：公告检测 + 推送，并在窗口内收 NTFY
 *            （只认 WAKE / SLEEP 两个模式指令，插座指令一律拒绝）。
 *
 * 所有可调项都在本文件，其余模块不要改。
 */
#pragma once

#include <stdint.h>

// ===========================================================================
// 一、开发板与串口
// ===========================================================================
// ESP32-S3-DevKitC-1 / N16R8（16MB Flash + 8MB OPI PSRAM）
//   Board            : ESP32S3 Dev Module
//   Flash Size       : 16MB (128Mb)
//   PSRAM            : OPI PSRAM
//   Partition Scheme : 自定义（见 partitions.csv，nvs 必须 256KB）
//   USB CDC On Boot  : Disabled（日志走 UART0；CDC 会收不到串口）
#define SERIAL_BAUD              115200

// ===========================================================================
// 二、校园网账号
// ===========================================================================
#define CAMPUS_USERNAME          "PUT_YOUR_STUDENT_ID"
#define CAMPUS_PASSWORD          "PUT_YOUR_PASSWORD"
#define CAMPUS_SUFFIX            ""     // 宽带用户填 "@yd"/"@dx"/"@lt"，校园网留空

// ===========================================================================
// 三、校园网门户
// ===========================================================================
#define PORTAL_HOST              "netlogin.campus.edu.cn"
#define PORTAL_SERVERS           "10.0.0.101,10.0.0.102"
#define PORTAL_PORT              80
#define PORTAL_EPORTAL_PORT      801
#define PORTAL_MODE              "eportal"
#define PORTAL_TIMEOUT_MS        8000

// ===========================================================================
// 四、WiFi
// ===========================================================================
#define WIFI_SSID                "CampusNet"
#define WIFI_PASS                ""     // 开放网络
#define WIFI_CONNECT_TIMEOUT_MS  20000
#define WIFI_RETRY_MAX           3
#define WIFI_RETRY_GAP_MS        4000

// ===========================================================================
// 五、双模式与调度（★ 本工程核心）
// ===========================================================================
// 首次烧录（NVS 里没有 mode 键）默认进哪个模式：1=WAKE  0=SLEEP
#define RUNMODE_DEFAULT          1

// ---- WAKE 模式 ----
// 扫描窗口：9:00 ~ 21:00（当天 0:00 起的第几分钟）
#define WAKE_SCAN_START_MIN      540    // 09:00
#define WAKE_SCAN_END_MIN        1260   // 21:00（含这一分钟）
// 扫描间隔（秒）。默认每 30 分钟一次；运行时可用 NTFY 的 INTERVAL 指令改（5~240 分钟）
#define WAKE_SCAN_INTERVAL_SEC   1800
#define SCAN_INTERVAL_MIN_MIN    5
#define SCAN_INTERVAL_MIN_MAX    240
// WAKE 模式网络保活间隔（秒）：每分钟确认一次校园网在线
#define WAKE_KEEPALIVE_SEC       60
// WAKE 模式 NTP 重新对时间隔（秒）：防止内部 RTC 漂移
#define WAKE_NTP_RESYNC_SEC      (6UL * 3600UL)
// WAKE 模式主循环空转间隔（毫秒）
#define WAKE_LOOP_DELAY_MS       200

// ---- SLEEP 模式（每天 18:00 单次窗口）----
// 平时深睡：不联网、不收 NTFY、蓝牙不初始化、任何输入无反应（CPU 睡着，
// 物理上收不到）。每天 18:00 醒来一次：联网 → 公告检测 → 推送 →
// 窗口内收 NTFY（只认 WAKE / SLEEP）→ 睡到次日 18:00。
#define SLEEP_WINDOW_HOUR        18     // 窗口开始：小时
#define SLEEP_WINDOW_MINUTE      0      // 窗口开始：分钟
// 提前多少秒醒来对时（保证 18:00 准点开窗；时间已有效时只影响等待时长）
#define SLEEP_WINDOW_PREWAKE_SEC 60
// 动态窗口：检测+推送不足 5 分钟时，继续等到 18:05 再关窗；
// 检测+推送超过 5 分钟，推送完成即关窗。
#define SLEEP_WINDOW_MIN_KEEP_SEC 300
// 窗口最晚开窗小时：若因故障拖到这个时间之后才醒，当天不再补做
#define SLEEP_WINDOW_LATEST_HOUR 20

// 唤醒时刻表（沿用 v2 的语义：18:00。schedPastFirstWindow 等仍用它）
#define WAKE_MINUTES_LIST        1080
static const uint16_t WAKE_MINUTES[] = { WAKE_MINUTES_LIST };
static const uint8_t WAKE_MIN_COUNT = sizeof(WAKE_MINUTES) / sizeof(WAKE_MINUTES[0]);

// 单次唤醒的最长在线预算（秒）。30 分钟一轮扫描，预算必须小于间隔，
// 否则附件/邮件会把下一轮扫描挤掉。25 分钟是折中。
#define AWAKE_BUDGET_SEC         1500
// 每天检测次数上限（仅 schedDecide 使用；WAKE 模式不再受它限制）
#define MAX_CHECKS_PER_DAY       30

// 每日心跳（默认关闭；需要"设备还活着"时可开）
#define DAILY_HEARTBEAT          0
// 故障告警：连续 N 轮检测完全失败 / 进入安全模式时发 QQ 告警
#define ALERT_ON_FAILURE         1
#define ALERT_AFTER_FAILS        3
// 时间未同步时的兜底轮询周期（分钟）
#define FALLBACK_POLL_MIN        30
// 单次深睡的硬上限（分钟）
#define MAX_SLEEP_MIN            1500
// 单段深睡上限（秒）。1800 秒 = 30 分钟，正好对齐 SLEEP 的 :00/:30 周期；
// 1.8e9 微秒远低于 2^32，不会触发 v2 里「超长睡眠值睡不住」的问题。
#define SLEEP_CHUNK_SEC          1800

// ===========================================================================
// 六、公告监测站点（17 个，与 v2 完全一致）
// ===========================================================================
struct SiteDef {
  const char* id;    // 短标识，仅用于日志
  const char* name;  // 显示名，会出现在推送里
  const char* url;   // 列表页地址
};

static const SiteDef SITES[] = {
  {"main",    "教学管理",     "https://main.campus.edu.cn/index/tzgg.htm"},
  {"dept6",    "电子学院",     "https://dept.campus.edu.cn/index/tzgg.htm"},
  {"cs",      "计算机学院", "https://dept.campus.edu.cn/index/xygg.htm"},
  {"dept7",     "理学院",               "https://dept.campus.edu.cn/2022/imagelist.jsp?urltype=tree.TreeTempUrl&wbtreeid=4546"},
  {"dept1", "学生工作部",       "https://dept.campus.edu.cn/tzgg/tzgg.htm"},
  {"dept1_notice", "学生工作部·工作通报", "https://dept.campus.edu.cn/gztb/gztb.htm"},
  {"dept1_news", "学生工作部·学工动态", "https://dept.campus.edu.cn/xgdt/xgdt.htm"},
  {"dept8",     "宣传部(校园要闻)", "https://dept.campus.edu.cn/ylxc/xgyw.htm"},
  {"dept9",     "文学院",               "https://dept.campus.edu.cn/xyzx/tzgg.htm"},
  {"dept10",    "机电工程学院",         "https://dept.campus.edu.cn/xydt/xygg.htm"},
  {"dept2",    "机电学院",             "https://dept.campus.edu.cn/index/tzgg.htm"},
  {"dept3",   "人文学院",       "https://dept.campus.edu.cn/tzgg.htm"},
  {"dept11",     "设计学院",             "https://dept.campus.edu.cn/xyzx/tzgg.htm"},
  {"dept12",    "管理学院",         "https://mgmt.campus.edu.cn/index/tzgg.htm"},
  {"dept13",     "外国语学院", "https://dept.campus.edu.cn/index/xygg.htm"},
  {"dept14",     "艺术学院",         "https://dept.campus.edu.cn/zwbs/tzgg.htm"},
  {"dept15",    "体育学院",             "https://dept.campus.edu.cn/tzgg/tzgg.htm"},
  {"dept4",  "土木学院",         "https://dept.campus.edu.cn/index/tzgg.htm"},
  {"dept5",    "化工学院",       "https://dept.campus.edu.cn/xydt/tzgg1.htm"},
};
static const uint8_t SITE_COUNT = sizeof(SITES) / sizeof(SITES[0]);

#define SITE_MAX_ITEMS           48
#define SITE_SEEN_KEEP           160
// 每轮最多抓取多少条新公告的正文摘要（Qmsg 是「标题 + 摘要」推送）
#define BODY_ITEMS_MAX           32
#define BODY_CHARS_MAX           200
#define STALE_DAYS               7

// ===========================================================================
// 七、推送通道（Qmsg -> Server酱）
// ===========================================================================
#define QMSG_URL                 "https://qmsg.zendee.cn/v3/send/PUT_YOUR_QMSG_KEY"
#define QMSG_QQ                  "PUT_YOUR_QQ"
#define SERVERCHAN_URL           "https://sctapi.ftqq.com/PUT_YOUR_SERVERCHAN_KEY.send"

#define QMSG_MSG_LIMIT           1000
#define QMSG_MSG_LIMIT_BYTES     3200
#define SERVERCHAN_LIMIT         3900
#define QMSG_GAP_MS              5500
#define QMSG_RETRY_MAX           3
#define QMSG_RETRY_WAIT_MS       6000
#define QMSG_VERIFY_WAIT_MS      45000
#define QMSG_VERIFY_MAX          3
#define PUSH_RETRY_MAX           5
#define PUSH_RETRY_BACKOFF_MS    60000
#define QMSG_STATUS_BASE         "https://qmsg.zendee.cn/v3/msg/status/"

#define HTTP_TIMEOUT_MS          20000
#define HTTP_USER_AGENT          "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36"

// ===========================================================================
// 七·五、邮件通道（QQ 邮箱 SMTP）
// ===========================================================================
#define MAIL_HOST                "smtp.qq.com"
#define MAIL_PORT                465
#define MAIL_USER                "you@example.com"
#define MAIL_PASS                "PUT_YOUR_MAIL_AUTH_CODE"
#define MAIL_TO                  "you@example.com"
#define MAIL_FROM_NAME           "CAMPUS-ESP32"
#define MAIL_SMTP_SIZE_LIMIT     (70UL * 1024 * 1024)
#define MAIL_ALL_SITES           0

// ===========================================================================
// 七·六、附件下载（流式）
// ===========================================================================
#define ATT_MAX_BYTES            (50UL * 1024 * 1024)
#define ATT_STREAM_BUF           8192
// 邮件重试队列单轮预算（秒）：防止补发附件把整次 30 分钟扫描挤掉
#define MAIL_RETRY_BUDGET_SEC    600
#define ATT_DOWNLOAD_TIMEOUT_SEC 1200
#define ATT_PER_NOTICE_MAX       6
#define ATT_RETRY_MAX            2
#define MAIL_RETRY_MAX_PER_DAY   3
#define ATT_VERIFY_TRAILER       1

// ===========================================================================
// 七·七、无人值守自愈
// ===========================================================================
#define BOOTLOOP_LIMIT           5
#define SAFE_MODE_SLEEP_MIN      360
#define HEAL_LEVEL_UP_AFTER      3
#define WDT_TIMEOUT_SEC          120

// ===========================================================================
// 八、NTFY 指令通道（远程控制）
// ===========================================================================
// 可用指令（发到 topic，大小写不敏感）：
//   WAKE  SLEEP 窗口内生效（切到 WAKE；复位后本来就是 WAKE）
//   SLEEP WAKE 模式生效（只本次运行有效；复位/断电后回 WAKE）
//   EOPEN 开插座 / EOFF 关插座 / ETOG 翻转
//         （WAKE 即时；SLEEP 不执行，回「请先切 WAKE」）
//   EFLIP / FLIP 为 ETOG 的兼容别名
//   STATUS 查询当前状态（回应走 status topic，供安卓 App 显示）
// ---------------------------------------------------------------------------
// 服务器：官方 https://ntfy.sh；自建填自己的域名
#define NTFY_SERVER_HOST         "ntfy.sh"
#define NTFY_SERVER_PORT         443
// ★ 订阅 topic（相当于密码，改长一点、别人猜不到）
#define NTFY_TOPIC               "campus-plug-a1b2c3d4e5f60718"
// ★ 状态回执 topic：安卓 App 只订阅这个 topic 显示状态与回执。
//   控制指令回执不再走 QQ，全部发到这里（QQ 只保留新公告推送）。
#define NTFY_STATUS_ENABLE       1
#define NTFY_STATUS_TOPIC        "campus-plug-a1b2c3d4e5f60718-status"
// ★ 可选访问令牌：公开 topic 留空；私有 topic 填 tk_xxxxxxxx
#define NTFY_AUTH_TOKEN          ""
// 首次连接回溯多久的消息（防止把历史指令当新指令执行）
#define NTFY_SINCE_FIRST         "30s"
// 轮询间隔（毫秒）。ntfy.sh 匿名访问有限流，不要低于 3000
#define NTFY_POLL_INTERVAL_MS    5000
// 单次 HTTP 超时（毫秒）
#define NTFY_HTTP_TIMEOUT_MS     12000

// ===========================================================================
// 八·五、传输通道：MQTT（替代 ntfy 免费频道）
// ---------------------------------------------------------------------------
// ntfy.sh 免费档是「60 条突发 + 每 5 分钟回补 1 条」，回执高峰期必然 429，
// 靠重试治不好。改成 MQTT 长连接后：指令即时到达、回执即时推送、无配额。
// 公共 broker 是裸奔的，所以 topic 里带一段随机串（相当于密码，别外传）。
// ===========================================================================
#define MQTT_ENABLE              1
#define MQTT_HOST                "broker.emqx.io"
// ESP32 侧默认走明文 1883：TLS 握手在校园网下经常超时（rc=-2），
// 还要多占 ~45KB 堆；手机端照旧用 8883，两端口连的是同一个 broker。
#define MQTT_USE_TLS             0
#define MQTT_PORT                1883              // 明文
#define MQTT_PORT_TLS            8883              // TLS（MQTT_USE_TLS=1 时启用）
#define MQTT_TOPIC_BASE          "campus-plug-a1b2c3d4e5f60718"
#define MQTT_TOPIC_CMD           MQTT_TOPIC_BASE "/cmd"
#define MQTT_TOPIC_STATUS        MQTT_TOPIC_BASE "/status"
#define MQTT_CLIENT_ID           "campus-esp32-plug"
#define MQTT_BUF_SIZE            1024              // 状态 JSON 最长约 520 字节

// ===========================================================================
// 九、智能插座（易微联 zx 广播协议，无需 GATT 连接/配对）
// ===========================================================================
// 协议要点（逆向自易微联 APK + 真实抓包，详见交接文件）：
//   · 手机作为 BLE 广播方，companyId=0x00FF，载荷 24 字节
//   · 24B = 6B 固定头 + 16B 循环 XOR 密文 + 2B CRC16(CCITT, init 0x5555)
//   · 无需连接、无需认证；count 为防重放计数器，必须比插座见过的大
//   · 开关指令：cmd=16，参数 [1,255,0]=全开  [0,255,0]=全关  [2,0,0]=翻转
#define ENABLE_PLUG              1
// 上电（或切换到 WAKE 模式）后默认把插座打开
#define PLUG_ON_AT_BOOT          1
// 每次指令重复广播多少遍（APP 实测连发 10~15 次提高到达率）
#define PLUG_ADV_BURST           10
// 每遍之间的间隔（毫秒）
#define PLUG_ADV_GAP_MS          120
// 指令发完后等待多久再返回（毫秒）
#define PLUG_WAIT_AFTER_MS       300
// 1 = 用显式全开/全关参数；0 = 退回 toggle（只能翻转，不知道当前状态）
#define PLUG_USE_EXPLICIT        1
// BLE 广播设备名（仅本机标识，不影响协议）
#define PLUG_BLE_NAME            "ESP32-Plug"
// count 起始值（首次运行）。真实插座会拒绝比它见过的小的 count，
// 所以留一个较大的起点，并在每次开机后再 +64。
#define PLUG_COUNT_START         200

// ===========================================================================
// 九·五、定时开关（存 ESP32，App 关掉也执行；只在 WAKE 生效）
// ===========================================================================
#define TIMER_MAX_SLOTS          12      // 每日定时组上限
#define TIMER_ONESHOT_MAX_MIN    1440    // 一次性倒计时上限（分钟，24 小时）

// ===========================================================================
// 十、调试开关
// ===========================================================================
// 1 = 上电立即执行一次完整检测并打印大量日志（联调完请改回 0）
#define DEBUG_FORCE_RUN          0
#define DEBUG_VERBOSE_SITES      1
#define DEBUG_VERBOSE            1
