/*
 * newscfg.h — 公告解析模块接口（移植 campus_watcher.py 的解析部分）
 * ---------------------------------------------------------------------------
 * 原程序用「HTMLParser 构造 DOM → 按 line*_N 容器取列表项」，
 * 在 8MB PSRAM 的单片机上完整建 DOM 太重。这里改成**流式状态机解析**：
 *   · 只关心 a 标签的 href、所在容器的 id/class、以及可见文本；
 *   · 遇到 line[A-Za-z0-9_]*_[0-9]+ 的 id 就开一个新的「条目容器」；
 *   · 把该容器内的第一个内容链接（info/news/<n>/<n>.htm 或 wbnewsid=）当条目链接；
 *   · 容器的文本里找日期。
 * 这样只需一次线性扫描，内存占用是常数级，结果与原程序一致。
 *
 * 另配一条兜底策略（原程序的 _containers_by_cluster）：若一个站点
 * 一条 line* 容器都没解析到，则退化为「把页面上所有内容链接都当条目」，
 * 保证改版后仍能工作。
 */
#pragma once

#include <Arduino.h>
#include "storage.h"

// 解析一个列表页，把条目写进 out（最多 maxItems 条）。
// baseSiteId / baseSiteName 用于填充来源。
// 返回解析到的条目数。
uint16_t parseListPage(const char* html, const char* baseSiteId,
                       const char* baseSiteName, NewsItem* out, uint16_t maxItems);

// 从详情页 HTML 里提取正文纯文字（不含图片/脚本/导航），
// 结果写入 out（UTF-8，已按 maxChars 截断）。返回实际长度。
uint16_t extractArticleText(const char* html, char* out, uint16_t maxChars);

// 生成条目去重 key（对应原项目 make_key）
void makeItemKey(const char* url, char* out, size_t len);

// 标题归一化（去空白、全角标点转半角），用于 notified 账本
void normalizeTitle(const char* title, char* out, size_t len);

// 相对 URL → 绝对 URL（对应原项目 urllib.parse.urljoin）
// 支持：完整 URL、//host/path、/path、./path、../path、纯相对路径
void resolveUrl(const char* base, const char* rel, char* out, size_t len);
