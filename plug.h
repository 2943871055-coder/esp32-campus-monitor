/*
 * plug.h — 智能插座控制（易微联 zx 广播协议）
 * ---------------------------------------------------------------------------
 * 插座是「被动接收 BLE 厂商广播」的：ESP32 不需要连接它、不需要配对，
 * 只要把一帧 24 字节的加密广播发出去，插座就会执行开/关。
 *
 * 协议已通过 APK 逆向 + 7 个真实抓包样本逐字节验证（详见交付说明）。
 * 开关参数取自 APK 的 getAllOnOffDeviceDelaySetting：
 *   cmd=16, params=[1,255,0] 全开；[0,255,0] 全关；[2,0,0] 翻转。
 */
#pragma once

#include <Arduino.h>

// 初始化 BLE 广播（每次指令前按需初始化）
void plugInit();

// 只加载 NVS 里的已知电源状态（开机调用；深睡唤醒后 RAM 状态会丢）
void plugStateInit();

// 停用 BLE（释放 Bluedroid 主机内存，但保留控制器内存以便下次重新 init）
void plugRelease();

// 上电/进入 WAKE 模式时调用：把插座打开（受 PLUG_ON_AT_BOOT 控制）
void plugBootOn();

// 开 / 关 / 翻转。返回 true = 广播已发出（不代表插座一定收到）
bool plugOn();
bool plugOff();
bool plugToggle();

// 最近一次失败原因（成功时为空串）
const char* plugLastError();

// 最近已知的插座状态："ON" / "OFF" / "UNKNOWN"（仅代表本机发出的指令）
const char* plugStateName();

// 自检：初始化 BLE 后立即停用，不改插座状态。返回 BLE 是否可用。
bool plugSelfTest();

// 打印状态（count、是否已初始化、最近错误）
void plugDumpState();
