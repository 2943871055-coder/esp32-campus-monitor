// 校园网附件验证码识别（纯整数，无动态内存，ESP32-S3 可用）
// 输入：60x20 灰度图（每像素 1 字节，0=黑 255=白）
// 输出：4 位数字字符串
//
// 算法：均值阈值二值化 -> 固定四等分（字符等距，间隙清晰）-> 与 60 个原型
//       做 ±2 像素平移下的汉明距离匹配 -> 取最小距离的数字
//
// 资源：Flash 2.4KB（模板）+ 栈约 400B，无堆分配
// 算力：4 字符 x 10 数字 x 6 原型 x 25 平移 x 300 像素 ≈ 180 万次比较
//       ESP32-S3 @240MHz 约 0.1 秒

#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAP_W 60
#define CAP_H 20

// 识别失败（灰度图全黑/全白等异常）返回 false
bool captchaRecognize(const uint8_t* gray, char* out4);

#ifdef __cplusplus
}
#endif
