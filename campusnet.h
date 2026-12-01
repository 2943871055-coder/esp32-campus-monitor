/*
 * campusnet.h — 校园网自动登录（移植 campus_login.py）
 * ---------------------------------------------------------------------------
 * 认证系统：Dr.COM 城市热点（DrcomServer1.0）
 *
 * 原 Python 程序用「绑定源 IP」的方式在双网卡机器上选对出口；
 * ESP32 只有一张 WiFi 网卡，所以「选网卡」这层逻辑整体删掉，
 * 只需要：连上校园网 WiFi → 用 WiFiClient 直接发 HTTP 请求即可。
 *
 * 已探明的接口（与原项目 README 的实测结论一致）：
 *   状态查询  GET http://<server>/drcom/chkstatus?callback=drXXXX&_=<ts>
 *             result == 1 表示在线
 *   登录(生效) GET http://<server>:801/eportal/?c=ACSetting&a=Login&url=drappall
 *                              &DDDDD=<账号>&upass=<密码>&ver=1.0&_<ts>
 *             成功标志：响应里出现 "LoginID_3" 或 "succeed"
 *   登录(备选) GET http://<server>:80/drcom/login?callback=drXXXX&DDDDD=..&upass=..
 *                              &0MKKey=123456&R1=0&R2=0&R3=0&R6=0&para=00&v6ip=&_=<ts>
 *             本校不生效（返回 ldap auth error），但保留自动回退。
 *
 * 掉线自动重连：本模块的 ensureOnline() 会先确认 WiFi 已连接（否则重连），
 * 再查认证状态，未认证则登录，登录后再复核一次。
 */
#pragma once

#include <Arduino.h>

// 连接 WiFi（带超时与重试）。返回是否成功。
bool wifiConnect();

// WiFi 是否已连接（不阻塞）
bool wifiIsConnected();

// 断开 WiFi（进深睡前调用）
void wifiDisconnect();

// 把认证请求用到的服务器 IP 列表准备好（可能有多个，依次尝试）
// 返回可用服务器数量
uint8_t campusPrepareServers();

// 查询当前认证状态。返回 true=已在线（result==1）
bool campusCheckStatus(char* outRaw = nullptr, size_t rawLen = 0);

// 执行登录（先 eportal 后 drcom 自动回退）。返回 (是否成功, 提示信息)
bool campusLogin(char* msgOut = nullptr, size_t msgLen = 0);

// 一步到位：确保 WiFi 已连接且校园网已认证。
// 返回 true 表示「已在线」（本来就是 / 这次登录成功）。
bool campusEnsureOnline();

// 取当前连接的 IP（点分十进制），失败返回 "0.0.0.0"
void campusLocalIP(char* out, size_t len);
