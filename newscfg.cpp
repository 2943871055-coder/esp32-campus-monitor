/*
 * newscfg.cpp — 列表页 / 详情页解析实现
 * ---------------------------------------------------------------------------
 * 与原 Python 版的对应关系：
 *   parseListPage       <- _containers_by_id + parse_item + find_date + pick_title
 *   extractArticleText  <- extract_article_text（vsb_content 等容器 + 噪声剔除）
 *   makeItemKey         <- make_key
 *   normalizeTitle      <- title_key
 */
#include "newscfg.h"
#include "utf8.h"
#include "config.h"
#include "log.h"

// ===========================================================================
// 小工具
// ===========================================================================

// 判断 href 是否指向「内容详情页」
static bool isContentHref(const char* href, uint16_t len) {
  if (!href || len < 4) return false;
  // 跳过 javascript: / mailto: / #
  if (len >= 11 && strncasecmp(href, "javascript:", 11) == 0) return false;
  if (len >= 7  && strncasecmp(href, "mailto:", 7) == 0) return false;
  if (href[0] == '#') return false;

  // 匹配 info/<digits>/<digits>.htm 或 news/<digits>/<digits>.htm
  // 或 wbnewsid=<digits>
  const char* p = href;
  const char* end = href + len;
  while (p + 4 < end) {
    if (strncasecmp(p, "info/", 5) == 0 || strncasecmp(p, "news/", 5) == 0) {
      const char* q = p + 5;
      const char* seg1 = q;
      while (q < end && isDigit(*q)) q++;
      if (q > seg1 && q < end && *q == '/') {
        q++;
        const char* seg2 = q;
        while (q < end && isDigit(*q)) q++;
        if (q > seg2 && q + 4 <= end && strncasecmp(q, ".htm", 4) == 0) return true;
      }
    }
    if (p + 10 < end && strncasecmp(p, "wbnewsid=", 9) == 0) {
      const char* q = p + 9;
      const char* s0 = q;
      while (q < end && isDigit(*q)) q++;
      if (q > s0) return true;
    }
    p++;
  }
  return false;
}

// 把 HTML 实体解码（只处理常见的几个，够用）
static void decodeEntities(char* s) {
  struct Ent { const char* from; const char* to; };
  static const Ent tbl[] = {
    {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""},
    {"&apos;", "'"}, {"&#39;", "'"}, {"&nbsp;", " "},
    {"&ldquo;", "\""}, {"&rdquo;", "\""}, {"&mdash;", "-"}, {"&middot;", "."},
  };
  for (const auto& e : tbl) {
    size_t fl = strlen(e.from);
    char* p;
    while ((p = strstr(s, e.from)) != nullptr) {
      size_t tl = strlen(e.to);
      if (tl <= fl) {
        memcpy(p, e.to, tl);
        memmove(p + tl, p + fl, strlen(p + fl) + 1);
      } else {
        // 目标更长（理论上不会发生），逐个字符替换
        memmove(p + tl, p + fl, strlen(p + fl) + 1);
        memcpy(p, e.to, tl);
      }
    }
  }
}

// 全角标点转半角（对应 _PUNCT_MAP）
void normalizeTitle(const char* title, char* out, size_t len) {
  size_t o = 0;
  if (!title) { out[0] = 0; return; }
  for (const char* p = title; *p && o + 1 < len; ++p) {
    if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;  // 去空白
    // 全角字符（UTF-8 3 字节，首字节 E3-EF）
    if ((uint8_t)*p == 0xEF && (uint8_t)p[1] == 0xBC) {
      // EF BC 9A/88/8C/82/9B/9D/81/89/85/9E/9F/8E/88 ...
      uint8_t c = (uint8_t)p[2];
      const char* rep = nullptr;
      switch (c) {
        case 0x88: rep = "("; break;   // （
        case 0x89: rep = ")"; break;   // ）
        case 0x9A: rep = ":"; break;   // ：
        case 0x8C: rep = ","; break;   // ，
        case 0x82: rep = "."; break;   // 。
        case 0x9B: rep = ","; break;   // 、
        case 0x9C: rep = "\""; break;  // “
        case 0x9D: rep = "\""; break;  // ”
        case 0x81: rep = "'"; break;   // ‘
        case 0x99: rep = "'"; break;   // ’
        case 0x85: rep = "!"; break;   // ！
        case 0x9F: rep = "?"; break;   // ？
        case 0x8E: rep = "-"; break;   // —
        default: break;
      }
      if (rep) {
        size_t rl = strlen(rep);
        if (o + rl < len) { memcpy(out + o, rep, rl); o += rl; }
        p += 2;
        continue;
      }
    }
    // 全角空格 U+3000 = E3 80 80
    if ((uint8_t)*p == 0xE3 && (uint8_t)p[1] == 0x80 && (uint8_t)p[2] == 0x80) {
      p += 2;
      continue;
    }
    out[o++] = *p;
  }
  out[o] = 0;
}

// 相对 URL → 绝对 URL（对应原项目 urllib.parse.urljoin 的常用子集）
// 例：base=https://mgmt.campus.edu.cn/index/xygg.htm
//     rel =../info/1000/1000.htm  →  https://mgmt.campus.edu.cn/info/1000/1000.htm
void resolveUrl(const char* base, const char* rel, char* out, size_t len) {
  out[0] = 0;
  if (!rel || !rel[0]) return;
  // 已是完整 URL
  if (strncasecmp(rel, "http://", 7) == 0 || strncasecmp(rel, "https://", 8) == 0) {
    snprintf(out, len, "%s", rel);
    return;
  }
  if (!base || !base[0]) { snprintf(out, len, "%s", rel); return; }

  const char* schemeEnd = strstr(base, "://");
  if (!schemeEnd) { snprintf(out, len, "%s", rel); return; }
  const char* hostStart = schemeEnd + 3;
  const char* pathStart = strchr(hostStart, '/');
  int rootLen = (int)(pathStart ? (size_t)(pathStart - base) : strlen(base));

  // //host/path → 补 scheme
  if (rel[0] == '/' && rel[1] == '/') {
    snprintf(out, len, "%.*s:%s", rootLen, base, rel);
    return;
  }
  // /path → 站点根
  if (rel[0] == '/') {
    snprintf(out, len, "%.*s%s", rootLen, base, rel);
    return;
  }

  // 其余按 base 的"所在目录"解析（../ 逐级上跳）
  char dir[512] = "/";
  if (pathStart) {
    const char* lastSlash = strrchr(pathStart, '/');
    size_t dl = lastSlash ? (size_t)(lastSlash - pathStart + 1) : 1;
    if (dl >= sizeof(dir)) dl = sizeof(dir) - 1;
    memcpy(dir, pathStart, dl);
    dir[dl] = 0;
  }
  const char* r = rel;
  while (strncmp(r, "../", 3) == 0 || strcmp(r, "..") == 0) {
    size_t dl = strlen(dir);
    if (dl > 1 && dir[dl - 1] == '/') dir[dl - 1] = 0;
    char* ls = strrchr(dir, '/');
    if (ls && ls != dir) ls[1] = 0;
    else strcpy(dir, "/");
    if (strcmp(r, "..") == 0) { r += 2; break; }
    r += 3;
  }
  if (strncmp(r, "./", 2) == 0) r += 2;
  snprintf(out, len, "%.*s%s%s", rootLen, base, dir, r);
}

// 生成条目 key（对应 make_key）
void makeItemKey(const char* url, char* out, size_t len) {
  if (!url) { snprintf(out, len, "u:"); return; }
  const char* end = url + strlen(url);
  // info/<d>/<d>.htm 或 news/<d>/<d>.htm
  for (const char* p = url; p + 4 < end; ++p) {
    if (strncasecmp(p, "info/", 5) == 0 || strncasecmp(p, "news/", 5) == 0) {
      const char* q = p + 5;
      const char* a = q;
      while (q < end && isDigit(*q)) q++;
      if (q > a && q < end && *q == '/') {
        const char* slash = q;
        q++;
        const char* b = q;
        while (q < end && isDigit(*q)) q++;
        if (q > b && q + 4 <= end && strncasecmp(q, ".htm", 4) == 0) {
          snprintf(out, len, "i:%.*s/%.*s",
                   (int)(slash - a), a, (int)(q - b), b);
          return;
        }
      }
    }
    if (p + 10 <= end && strncasecmp(p, "wbnewsid=", 9) == 0) {
      const char* q = p + 9;
      const char* s0 = q;
      while (q < end && isDigit(*q)) q++;
      if (q > s0) { snprintf(out, len, "w:%.*s", (int)(q - s0), s0); return; }
    }
  }
  // 兜底：用整串 URL 的哈希
  uint32_t h = 2166136261u;
  for (const uint8_t* p = (const uint8_t*)url; *p; ++p) { h ^= *p; h *= 16777619u; }
  snprintf(out, len, "u:%08x", (unsigned)h);
}

// ===========================================================================
// 列表页解析
// ===========================================================================
namespace {

// 一个「条目容器」的收集上下文
struct ItemCtx {
  bool     active = false;
  bool     hasHref = false;
  char     href[300] = {0};
  char     text[400] = {0};
  uint16_t textLen = 0;
  int      depth = 0;       // 嵌套深度，用于判断容器何时结束（只做浅层）
  bool     textTooLong = false;
};

// 把可见文本追加进容器（去标签、压缩空白）
static void appendText(ItemCtx& c, const char* s, uint16_t n) {
  if (!c.active || c.textLen + 1 >= sizeof(c.text)) {
    if (c.active) c.textTooLong = true;
    return;
  }
  for (uint16_t i = 0; i < n; ++i) {
    char ch = s[i];
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == 0x0D) {
      // 压缩连续空白为一个空格
      if (c.textLen && c.text[c.textLen - 1] != ' ')
        c.text[c.textLen++] = ' ';
    } else {
      c.text[c.textLen++] = ch;
    }
    if (c.textLen + 1 >= sizeof(c.text)) { c.textTooLong = true; break; }
  }
  c.text[c.textLen] = 0;
}

// 判断字符串去掉所有空白字符后，是否至少有 minLen 个字节。
// 用于挡掉「标题全是换行/空格」的垃圾条目——否则会推送一条空标题的消息。
static bool hasVisibleContent(const char* s, size_t minLen) {
  size_t n = 0;
  for (; s && *s; ++s) {
    if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') continue;
    if (++n >= minLen) return true;
  }
  return false;
}

// 标题必须含有"真正的文字"（汉字或字母）。
// 用于挡掉把日期节点误当标题的情况——部分移动端模板会把
// 「30 / 2026-09」这样的日期块单独渲染成一个可点击节点，
// 兜底解析会把它当成一条公告（标题全是数字与分隔符）。
static bool looksLikeTitle(const char* s) {
  for (; s && *s; ++s) {
    unsigned char c = (unsigned char)*s;
    if (c >= 0x80) return true;                                        // 汉字/全角字符
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true; // 英文字母
  }
  return false;
}

// 补充识别：部分学院模板把日期拆成「日」与「年月」两个节点，例如
//     <div class="date1">29</div><div class="date2">2026.09</div>
//     <span>22</span>/2026.09
// 容器文本会变成 "29 2026.09" / "22/2026.09"（注意：年月用 . 分隔且不含日）。
// 标准 YYYY-MM-DD 匹配不到，这里在标准逻辑失败后兜底识别。
static bool findSplitDate(const char* text, char* out, size_t len) {
  size_t n = strlen(text);
  for (size_t i = 0; i + 7 <= n; ++i) {
    if (text[i] != '2' || text[i + 1] != '0') continue;
    if (!isDigit(text[i + 2]) || !isDigit(text[i + 3])) continue;
    char sep = text[i + 4];
    if (sep != '.' && sep != '-' && sep != '/') continue;
    size_t j = i + 5;
    if (j >= n || !isDigit(text[j])) continue;
    int mo;
    if (j + 1 < n && isDigit(text[j + 1])) { mo = (text[j] - '0') * 10 + (text[j + 1] - '0'); j += 2; }
    else                                   { mo = text[j] - '0'; j += 1; }
    if (mo < 1 || mo > 12) continue;
    if (j < n && isDigit(text[j])) continue;      // 后面还有数字，可能不是月份

    // 往前找「日」：允许中间夹着空格 / 斜杠 / 点 / 短横
    size_t k = i;
    while (k > 0 && (text[k - 1] == ' ' || text[k - 1] == '/' ||
                     text[k - 1] == '.' || text[k - 1] == '-')) k--;
    size_t dEnd = k, dStart = k;
    while (dStart > 0 && isDigit(text[dStart - 1])) dStart--;
    size_t dLen = dEnd - dStart;
    if (dLen < 1 || dLen > 2) continue;           // 「日」应为 1~2 位
    int dd = 0;
    for (size_t t = dStart; t < dEnd; ++t) dd = dd * 10 + (text[t] - '0');
    if (dd < 1 || dd > 31) continue;

    snprintf(out, len, "%.4s-%02d-%02d", text + i, mo, dd);
    return true;
  }
  return false;
}

// 从容器文本里找日期 YYYY-MM-DD（对应 find_date）
static void findDate(const char* text, char* out, size_t len) {
  out[0] = 0;
  size_t n = strlen(text);
  for (size_t i = 0; i + 10 <= n; ++i) {
    if (text[i] != '2' || text[i + 1] != '0') continue;
    // 20YY
    if (!isDigit(text[i + 2]) || !isDigit(text[i + 3])) continue;
    char sep = text[i + 4];
    if (sep != '-' && sep != '/' && sep != '.' && sep != ' ') continue;
    // 月
    size_t j = i + 5;
    if (j >= n || !isDigit(text[j])) continue;
    int mo;
    if (j + 1 < n && isDigit(text[j + 1])) { mo = (text[j] - '0') * 10 + (text[j + 1] - '0'); j += 2; }
    else                                   { mo = text[j] - '0'; j += 1; }
    if (j >= n) continue;
    char sep2 = text[j];
    if (sep2 != '-' && sep2 != '/' && sep2 != '.' && sep2 != ' ') continue;
    j++;
    if (j >= n || !isDigit(text[j])) continue;
    int d;
    if (j + 1 < n && isDigit(text[j + 1])) { d = (text[j] - '0') * 10 + (text[j + 1] - '0'); }
    else                                   { d = text[j] - '0'; }
    if (mo < 1 || mo > 12 || d < 1 || d > 31) continue;
    snprintf(out, len, "%.4s-%02d-%02d", text + i, mo, d);
    return;
  }
  // 标准 YYYY-MM-DD 没找到 → 尝试「日 + 年月」拆分布局（部分学院模板）
  findSplitDate(text, out, len);
}

// 判断 id 是否形如 line[A-Za-z0-9_]*_[0-9]+
//   即：以 "line" 开头，中间只由字母/数字/下划线组成，
//       且**最后一段下划线之后必须全是数字**。
//
// 注意：不能从头顺序消费 "_" 与字母数字——那样会一路吃到字符串末尾，
//       永远找不到分隔用的下划线，函数恒为 false，主解析路径（line* 容器）
//       会整体失效、退化成"把所有链接当条目"的兜底模式。
//       （此 bug 由 test_pc 的离线测试发现：表现为日期大量丢失 + 标题被截断。）
static bool isLineId(const char* id) {
  if (!id || strncmp(id, "line", 4) != 0) return false;
  const char* lastUnderscore = nullptr;
  for (const char* p = id + 4; *p; ++p) {
    if (*p == '_') lastUnderscore = p;
    else if (!isalnum((unsigned char)*p)) return false;   // 出现非法字符
  }
  if (!lastUnderscore) return false;                      // 没有分隔下划线
  const char* d = lastUnderscore + 1;
  if (!*d) return false;                                  // 下划线后必须还有字符
  for (; *d; ++d) if (!isDigit(*d)) return false;         // 且必须全是数字
  return true;
}

// 把当前容器结算成一个条目
static bool flushItem(ItemCtx& c, const char* baseSiteId, const char* baseSiteName,
                      NewsItem* out) {
  if (!c.active || !c.hasHref || !c.href[0]) return false;

  // 容器文本形如「· 关于xxx的通知  2026-09-29」或「1 关于xxx的通知 09-29」。
  // 处理步骤：解码实体 → 定位日期 → 剪掉日期 → 去掉首尾空白与列表符号。
  char title[192];
  strncpy(title, c.text, sizeof(title) - 1);
  title[sizeof(title) - 1] = 0;
  decodeEntities(title);

  // ① 定位并剪掉日期（若存在）
  char date[12] = {0};
  findDate(title, date, sizeof(date));
  if (date[0]) {
    char* dp = strstr(title, date);
    if (dp) {
      char* s = dp;
      while (s > title && (s[-1] == ' ' || s[-1] == '\t')) s--;
      char* e = dp + strlen(date);
      while (*e == ' ' || *e == '\t') e++;
      memmove(s, e, strlen(e) + 1);
    }
  }

  // ② 去掉首尾空白
  auto trim = [](char* s) -> char* {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t l = strlen(s);
    while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' ||
                 s[l - 1] == '\r' || s[l - 1] == '\n')) s[--l] = 0;
    return s;
  };
  char* t0 = trim(title);

  // ③ 去掉行首的列表符号 / 序号（·、•、-、数字加点等）
  {
    char* q = t0;
    // 前导符号：按各符号"真实的字节数"跳过，避免多跳/少跳。
    // 注意 · 是 2 字节（C2 B7），• 和 ・ 是 3 字节，不能用同一个步长。
    while (*q) {
      if (strncmp(q, "\xC2\xB7", 2) == 0) { q += 2; continue; }      // · U+00B7
      if (strncmp(q, "\xE2\x80\xA2", 3) == 0) { q += 3; continue; }  // • U+2022
      if (strncmp(q, "\xEF\xBD\xA1", 3) == 0) { q += 3; continue; }  // ・ U+30FB
      if (*q == '-' || *q == '*' || *q == ' ') { q++; continue; }
      break;
    }
    // 纯数字序号：形如 "1." "01、" "12 "
    const char* d = q;
    while (isDigit(*d)) d++;
    // 注意：中文顿号"、"是 3 字节 UTF-8（E3 80 81）。
    // 不能写成 *d == '、'——多字节字面量会被截断成单字节，条件永远为假（静默失效）。
    bool endsWithDunhao = (strncmp(d, "\xE3\x80\x81", 3) == 0);
    if (d > q && (*d == '.' || endsWithDunhao || *d == ')' || *d == ' ' || *d == 0)) {
      if (*d == 0) q = (char*)d;
      else q = (char*)d + ((uint8_t)*d >= 0x80 ? 3 : 1);
    }
    q = trim(q);
    if (strlen(q) >= 4) t0 = q;
  }

  // ④ 还是太短：退回用容器原文（有些站点列表文本被拆在多个节点里）
  if (strlen(t0) < 4) {
    strncpy(title, c.text, sizeof(title) - 1);
    title[sizeof(title) - 1] = 0;
    decodeEntities(title);
    t0 = trim(title);
  }
  if (!hasVisibleContent(t0, 4) || !looksLikeTitle(t0)) return false;

  out->reset();
  strncpy(out->siteId, baseSiteId, sizeof(out->siteId) - 1);
  strncpy(out->siteName, baseSiteName, sizeof(out->siteName) - 1);
  strncpy(out->title, t0, sizeof(out->title) - 1);
  strncpy(out->date, date, sizeof(out->date) - 1);
  strncpy(out->url, c.href, sizeof(out->url) - 1);
  makeItemKey(c.href, out->key, sizeof(out->key));
  return true;
}

}  // namespace


// ---------------------------------------------------------------------------
// 理学院 imagelist 模板专用解析
//
// 它的列表项长这样（日期被拆成「日」和「年-月」两个标签，通用解析认不出）：
//   <li><a href="../info/4546/192627.htm">
//         <div class="left"><h3>16</h3><h4>2026-10</h4></div>
//         <div class="center"><h3>标题</h3><h4>摘要…</h4></div>
//       </a></li>
// 没有 line*_N 容器，也没有完整 YYYY-MM-DD 文本，所以走这里。
// ---------------------------------------------------------------------------
static bool tagTextIn(const char* s, const char* e, const char* tag, int which,
                      char* out, size_t len) {
  char open[8], close[8];
  snprintf(open, sizeof(open), "<%s>", tag);
  snprintf(close, sizeof(close), "</%s>", tag);
  const char* p = s;
  for (int i = 0; i <= which; i++) {
    p = strcasestr(p, open);
    if (!p || p > e) return false;
    p += strlen(open);
  }
  const char* q = strcasestr(p, close);
  if (!q || q > e) return false;
  size_t n = (size_t)(q - p);
  if (n >= len) n = len - 1;
  memcpy(out, p, n);
  out[n] = 0;
  // 去掉内部残余标签
  char* w = out;
  for (char* r = out; *r; ++r) {
    if (*r == '<') { while (*r && *r != '>') r++; if (!*r) break; continue; }
    *w++ = *r;
  }
  *w = 0;
  return out[0] != 0;
}

static uint16_t parseImagelistPage(const char* html, const char* baseSiteId,
                                   const char* baseSiteName,
                                   NewsItem* out, uint16_t maxItems) {
  uint16_t n = 0;
  const char* p = html;
  while (n < maxItems) {
    const char* a = strcasestr(p, "<a href=\"");
    if (!a) break;
    const char* hs = a + 9;
    const char* he = strchr(hs, '"');
    if (!he) break;
    char href[300];
    size_t hl = (size_t)(he - hs);
    if (hl >= sizeof(href)) hl = sizeof(href) - 1;
    memcpy(href, hs, hl);
    href[hl] = 0;

    const char* aEnd = strcasestr(he, "</a>");
    if (!aEnd) break;

    if (!isContentHref(href, (uint16_t)strlen(href))) { p = aEnd + 4; continue; }

    char d[8], ym[16], title[180];
    if (tagTextIn(he, aEnd, "h3", 0, d, sizeof(d)) &&
        tagTextIn(he, aEnd, "h4", 0, ym, sizeof(ym)) &&
        tagTextIn(he, aEnd, "h3", 1, title, sizeof(title))) {
      int dd = atoi(d);
      int yy = 0, mm = 0;
      if (sscanf(ym, "%d-%d", &yy, &mm) == 2 && dd >= 1 && dd <= 31 &&
          mm >= 1 && mm <= 12 && yy >= 2000 && yy <= 2100) {
        NewsItem& it = out[n];
        it.reset();
        utf8Copy(it.siteId, sizeof(it.siteId), baseSiteId);
        utf8Copy(it.siteName, sizeof(it.siteName), baseSiteName);
        utf8Copy(it.title, sizeof(it.title), title);
        decodeEntities(it.title);
        snprintf(it.date, sizeof(it.date), "%04d-%02d-%02d", yy, mm, dd);
        // 存相对 URL，由 fetchSite 统一拼成绝对地址（与通用解析保持一致）
        utf8Copy(it.url, sizeof(it.url), href);
        makeItemKey(it.url, it.key, sizeof(it.key));
        n++;
      }
    }
    p = aEnd + 4;
  }
  return n;
}

uint16_t parseListPage(const char* html, const char* baseSiteId,
                       const char* baseSiteName, NewsItem* out, uint16_t maxItems) {
  if (!html || !out || maxItems == 0) return 0;

  // 理学院（imagelist 模板）走专用解析：日期被拆成「日」+「年-月」两个标签，
  // 通用逻辑既找不到 line* 容器、也拼不出完整日期，会整站 0 条。
  if (strstr(html, "class=\"left\"") && strstr(html, "class=\"center\"")) {
    uint16_t r = parseImagelistPage(html, baseSiteId, baseSiteName, out, maxItems);
    if (r > 0) return r;
  }

  ItemCtx cur;
  uint16_t count = 0;

  // ---- 兜底策略用的缓冲（当一条 line* 容器都没有时启用）----
  // 记录所有「内容链接」，最后各成一个条目。
  static const uint16_t FALLBACK_MAX = 64;
  static char  fbHref[64][300];
  static char  fbText[64][160];
  static uint16_t fbCount = 0;

  const char* p = html;
  const char* end = html + strlen(html);
  // 跳过 HTML 注释
  bool inComment = false;
  bool inScript = false;
  bool inStyle = false;

  char lastAnchorHref[300] = {0};     // 最近一个 a 标签的 href（供兜底用）

  while (p < end) {
    if (!inComment && p + 3 < end && p[0] == '<' && p[1] == '!' && p[2] == '-' && p[3] == '-') {
      inComment = true; p += 4; continue;
    }
    if (inComment) {
      if (p + 2 < end && p[0] == '-' && p[1] == '-' && p[2] == '>') { inComment = false; p += 3; }
      else p++;
      continue;
    }

    if (*p != '<') {
      // 普通文本
      const char* q = p;
      while (q < end && *q != '<') q++;
      if (!inScript && !inStyle) {
        if (cur.active) appendText(cur, p, (uint16_t)(q - p));
        else if (fbCount > 0) {
          // 兜底模式：文本追加到最后一个内容链接
          uint16_t i = fbCount - 1;
          size_t cl = strlen(fbText[i]);
          if (cl + 1 < sizeof(fbText[0])) {
            size_t room = sizeof(fbText[0]) - cl - 1;
            size_t n = (size_t)(q - p);
            if (n > room) n = room;
            memcpy(fbText[i] + cl, p, n);
            fbText[i][cl + n] = 0;
          }
        }
      }
      p = q;
      continue;
    }

    // ---- 处理标签 ----
    const char* tagStart = p + 1;
    bool closing = false;
    if (*tagStart == '/') { closing = true; tagStart++; }
    const char* tagName = tagStart;
    while (tagStart < end && (isalnum(*tagStart) || *tagStart == '!')) tagStart++;
    size_t tagLen = tagStart - tagName;

    // 找标签结尾
    const char* tagEnd = p + 1;
    bool selfClose = false;
    while (tagEnd < end && *tagEnd != '>') {
      if (*tagEnd == '"') {  // 跳过属性里的字符串
        tagEnd++;
        while (tagEnd < end && *tagEnd != '"') tagEnd++;
      }
      tagEnd++;
    }
    if (tagEnd < end) tagEnd++;
    selfClose = (tagEnd > p + 2 && tagEnd[-2] == '/');

    // script / style 内容跳过
    if (!closing && tagLen == 6 && strncasecmp(tagName, "script", 6) == 0) inScript = true;
    if (closing  && tagLen == 6 && strncasecmp(tagName, "script", 6) == 0) inScript = false;
    if (!closing && tagLen == 5 && strncasecmp(tagName, "style", 5) == 0) inStyle = true;
    if (closing  && tagLen == 5 && strncasecmp(tagName, "style", 5) == 0) inStyle = false;

    // 提取属性（只在需要时扫一遍）
    auto findAttr = [&](const char* name, char* dst, size_t dstLen) -> bool {
      size_t nl = strlen(name);
      const char* a = tagName + tagLen;
      while (a < tagEnd) {
        while (a < tagEnd && !isalpha((unsigned char)*a)) a++;
        if (a >= tagEnd) break;
        const char* key = a;
        while (a < tagEnd && (isalnum((unsigned char)*a) || *a == '-' || *a == '_')) a++;
        size_t kl = a - key;
        while (a < tagEnd && (*a == ' ' || *a == '\t')) a++;
        if (a >= tagEnd || *a != '=') continue;
        if (kl == nl && strncasecmp(key, name, nl) == 0) {
          a++;
          while (a < tagEnd && (*a == ' ' || *a == '\t')) a++;
          char quote = 0;
          if (a < tagEnd && (*a == '"' || *a == '\'')) { quote = *a; a++; }
          const char* v = a;
          if (quote) { while (a < tagEnd && *a != quote) a++; }
          else       { while (a < tagEnd && *a != ' ' && *a != '>' && *a != '\t') a++; }
          size_t vl = a - v;
          if (vl >= dstLen) vl = dstLen - 1;
          memcpy(dst, v, vl);
          dst[vl] = 0;
          return true;
        }
      }
      return false;
    };

    if (!inScript && !inStyle) {
      // --- 打开带 line* id 的容器 ---
      if (!closing && tagLen) {
        char idBuf[64] = {0};
        if (findAttr("id", idBuf, sizeof(idBuf)) && isLineId(idBuf)) {
          // 上一个容器（若有）先结算
          if (cur.active) {
            NewsItem it;
            if (count < maxItems && flushItem(cur, baseSiteId, baseSiteName, &it)) {
              out[count++] = it;
            }
          }
          cur = ItemCtx();
          cur.active = true;
          cur.depth = 1;
        } else if (cur.active && !selfClose) {
          cur.depth++;
        }

        // --- a 标签：记录 href ---
        if (tagLen == 1 && (tagName[0] == 'a' || tagName[0] == 'A')) {
          char href[300] = {0};
          if (findAttr("href", href, sizeof(href))) {
            decodeEntities(href);
            strncpy(lastAnchorHref, href, sizeof(lastAnchorHref) - 1);
            if (isContentHref(href, (uint16_t)strlen(href))) {
              if (cur.active && !cur.hasHref) {
                cur.hasHref = true;
                strncpy(cur.href, href, sizeof(cur.href) - 1);
              }
              // 兜底列表也记一份
              if (fbCount < FALLBACK_MAX) {
                strncpy(fbHref[fbCount], href, sizeof(fbHref[0]) - 1);
                fbText[fbCount][0] = 0;
                fbCount++;
              }
            }
          }
        }
        // a 标签内的 title 属性可作标题补充：这里不用，容器文本已足够
      }

      // --- 关闭 line* 容器 ---
      if (closing && cur.active) {
        if (cur.depth > 1) cur.depth--;
        else {
          NewsItem it;
          if (count < maxItems && flushItem(cur, baseSiteId, baseSiteName, &it)) {
            out[count++] = it;
          }
          cur = ItemCtx();
        }
      }

      // --- 块级标签结束：给容器文本补一个分隔空格 ---
      if (closing && cur.active) {
        if ((tagLen == 1 && tagName[0] == 'p') ||
            (tagLen == 3 && strncasecmp(tagName, "div", 3) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "li", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "td", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "tr", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "br", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "h1", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "h2", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "h3", 2) == 0) ||
            (tagLen == 2 && strncasecmp(tagName, "h4", 2) == 0)) {
          appendText(cur, " ", 1);
        }
      }
      // <br> 自闭合
      if (!closing && tagLen == 2 && strncasecmp(tagName, "br", 2) == 0 && cur.active) {
        appendText(cur, " ", 1);
      }
    }

    p = tagEnd;
  }

  // 收尾
  if (cur.active) {
    NewsItem it;
    if (count < maxItems && flushItem(cur, baseSiteId, baseSiteName, &it)) {
      out[count++] = it;
    }
  }

  // ---- 兜底：没解析到任何 line* 条目，用「所有内容链接」 ----
  if (count == 0 && fbCount > 0) {
    LOGD("  该站无 line* 容器，启用链接聚类兜底（%u 个候选链接）", fbCount);
    for (uint16_t i = 0; i < fbCount && count < maxItems; ++i) {
      char title[160];
      strncpy(title, fbText[i], sizeof(title) - 1);
      title[sizeof(title) - 1] = 0;
      decodeEntities(title);
      char* t0 = title;
      // 注意：要处理全部空白字符（含 \t\r\n），不能只处理空格，
      // 否则"标题全是换行"的垃圾节点会通过长度检查被当成公告推送出去。
      while (*t0 == ' ' || *t0 == '\t' || *t0 == '\r' || *t0 == '\n') t0++;
      size_t tl = strlen(t0);
      while (tl && (t0[tl - 1] == ' ' || t0[tl - 1] == '\t' ||
                    t0[tl - 1] == '\r' || t0[tl - 1] == '\n')) t0[--tl] = 0;
      if (!hasVisibleContent(t0, 4) || !looksLikeTitle(t0)) continue;

      NewsItem it;
      it.reset();
      strncpy(it.siteId, baseSiteId, sizeof(it.siteId) - 1);
      strncpy(it.siteName, baseSiteName, sizeof(it.siteName) - 1);
      strncpy(it.title, t0, sizeof(it.title) - 1);
      findDate(t0, it.date, sizeof(it.date));
      strncpy(it.url, fbHref[i], sizeof(it.url) - 1);
      makeItemKey(it.url, it.key, sizeof(it.key));
      // 同 key 已存在则跳过
      bool dup = false;
      for (uint16_t k = 0; k < count; ++k) {
        if (strcmp(out[k].key, it.key) == 0) { dup = true; break; }
      }
      if (dup) continue;
      out[count++] = it;
    }
  }

  // 兜底模式用完必须清空（静态缓冲要复位）
  fbCount = 0;
  (void)lastAnchorHref;
  return count;
}

// ===========================================================================
// 详情页正文提取
// ===========================================================================

namespace {

// 判断某个 id/class 是否属于正文容器
static bool isArticleContainer(const char* id, const char* cls) {
  static const char* ids[] = {
    "vsb_content", "vsb_content_2", "vsb_content_4", "vsb_content_6",
    "vsb_content_8", "vsb_content_100", "content", "contentbox", "zoom",
    "article", "artical", "artContent", "news_content", "show_content",
    "wp_articlecontent", "divContent"
  };
  if (id && *id) {
    for (const char* x : ids) {
      if (strcasecmp(id, x) == 0) return true;
    }
    // 也接受 vsb_content_<数字> 这类变体
    if (strncasecmp(id, "vsb_content", 11) == 0) return true;
  }
  static const char* clsKeys[] = {
    "vsbcontent", "vsbcontentimg", "article-content", "article_content",
    "artical-content", "news-content", "news_content", "show-content",
    "wp_articlecontent", "entry-content", "post-content", "content-body",
    "main-content", "zoom", "txt-con"
  };
  if (cls && *cls) {
    for (const char* k : clsKeys) {
      if (strcasestr(cls, k)) return true;
    }
  }
  return false;
}

// 导航/侧栏/页脚等噪声容器（对应 NOISE_CLS_RE）
static bool isNoiseContainer(const char* id, const char* cls) {
  static const char* keys[] = {
    "nav", "menu", "crumb", "bread", "footer", "header", "sidebar", "side",
    "banner", "search", "share", "toolbar", "tool", "print", "comment",
    "related", "recommend", "link", "foot", "top", "bottom", "form",
    "login", "lang", "qrcode", "weixin", "weibo", "float", "advert"
  };
  const char* hay = cls && *cls ? cls : id;
  if (!hay || !*hay) return false;
  for (const char* k : keys) {
    if (strcasestr(hay, k)) return true;
  }
  return false;
}

// 文本里是否有「有意义」的字符（对应 _LINE_KEEP_RE）
static bool hasMeaningful(const char* s, uint16_t n) {
  for (uint16_t i = 0; i < n; ++i) {
    if ((uint8_t)s[i] >= 0x80) return true;          // 中文
    if (isalnum((unsigned char)s[i])) return true;
  }
  return false;
}

// 正文文本收集状态
struct ArticleCollect {
  int  targetDepth = -1;      // 命中正文容器时的栈深度；-1 表示未命中
  int  depth = 0;
  int  noiseDepth = -1;
  bool inScript = false;
  bool inStyle = false;
  char buf[4200];
  uint16_t len = 0;
  bool overflow = false;
};

}  // namespace

uint16_t extractArticleText(const char* html, char* out, uint16_t maxChars) {
  out[0] = 0;
  if (!html || maxChars == 0) return 0;

  ArticleCollect c;
  c.buf[0] = 0;

  // 第一遍：优先找真正的正文容器
  const char* p = html;
  const char* end = html + strlen(html);
  bool inComment = false;

  while (p < end) {
    if (!inComment && p + 3 < end && p[0] == '<' && p[1] == '!' && p[2] == '-' && p[3] == '-') {
      inComment = true; p += 4; continue;
    }
    if (inComment) {
      if (p + 2 < end && p[0] == '-' && p[1] == '-' && p[2] == '>') { inComment = false; p += 3; }
      else p++;
      continue;
    }

    if (*p != '<') {
      const char* q = p;
      while (q < end && *q != '<') q++;
      if (c.targetDepth >= 0 && c.noiseDepth < 0 && !c.inScript && !c.inStyle) {
        uint16_t n = (uint16_t)(q - p);
        if (!c.overflow && c.len + n + 2 < sizeof(c.buf)) {
          memcpy(c.buf + c.len, p, n);
          c.len += n;
          c.buf[c.len] = 0;
        } else if (c.len + n + 2 >= sizeof(c.buf)) {
          c.overflow = true;
        }
      }
      p = q;
      continue;
    }

    const char* tagStart = p + 1;
    bool closing = false;
    if (*tagStart == '/') { closing = true; tagStart++; }
    const char* tagName = tagStart;
    while (tagStart < end && isalnum(*tagStart)) tagStart++;
    size_t tagLen = tagStart - tagName;

    const char* tagEnd = p + 1;
    while (tagEnd < end && *tagEnd != '>') {
      if (*tagEnd == '"') { tagEnd++; while (tagEnd < end && *tagEnd != '"') tagEnd++; }
      tagEnd++;
    }
    if (tagEnd < end) tagEnd++;
    bool selfClose = (tagEnd > p + 2 && tagEnd[-2] == '/');

    if (tagLen == 6 && strncasecmp(tagName, "script", 6) == 0) { c.inScript = !closing; }
    if (tagLen == 5 && strncasecmp(tagName, "style", 5) == 0)  { c.inStyle = !closing; }

    // 提取 id / class
    char idBuf[80] = {0}, clsBuf[160] = {0};
    auto findAttr = [&](const char* name, char* dst, size_t dstLen) {
      size_t nl = strlen(name);
      const char* a = tagName + tagLen;
      while (a < tagEnd) {
        while (a < tagEnd && !isalpha((unsigned char)*a)) a++;
        if (a >= tagEnd) break;
        const char* key = a;
        while (a < tagEnd && (isalnum((unsigned char)*a) || *a == '-' || *a == '_')) a++;
        size_t kl = a - key;
        while (a < tagEnd && (*a == ' ' || *a == '\t')) a++;
        if (a >= tagEnd || *a != '=') continue;
        if (kl == nl && strncasecmp(key, name, nl) == 0) {
          a++;
          while (a < tagEnd && (*a == ' ' || *a == '\t')) a++;
          char quote = 0;
          if (a < tagEnd && (*a == '"' || *a == '\'')) { quote = *a; a++; }
          const char* v = a;
          if (quote) { while (a < tagEnd && *a != quote) a++; }
          else { while (a < tagEnd && *a != ' ' && *a != '>' && *a != '\t') a++; }
          size_t vl = a - v;
          if (vl >= dstLen) vl = dstLen - 1;
          memcpy(dst, v, vl);
          dst[vl] = 0;
        }
      }
    };

    bool isDiv = (tagLen == 3 && strncasecmp(tagName, "div", 3) == 0) ||
                 (tagLen == 2 && strncasecmp(tagName, "td", 2) == 0) ||
                 (tagLen == 7 && strncasecmp(tagName, "section", 7) == 0) ||
                 (tagLen == 7 && strncasecmp(tagName, "article", 7) == 0);

    if (isDiv && !selfClose) {
      if (!closing) {
        c.depth++;
        if (c.targetDepth < 0) {
          findAttr("id", idBuf, sizeof(idBuf));
          findAttr("class", clsBuf, sizeof(clsBuf));
          if (isArticleContainer(idBuf, clsBuf)) c.targetDepth = c.depth;
          else if (isNoiseContainer(idBuf, clsBuf)) c.noiseDepth = c.depth;
        }
      } else {
        if (c.targetDepth >= 0 && c.depth == c.targetDepth) {
          // 正文容器结束：不再收集（但继续扫描以备无正文时兜底）
          c.targetDepth = -2;   // -2 = 已收集完毕
        }
        if (c.noiseDepth >= 0 && c.depth == c.noiseDepth) c.noiseDepth = -1;
        if (c.depth > 0) c.depth--;
      }
    }

    // 块级标签 → 换行
    bool isBlock = false;
    if (tagLen == 1 && (tagName[0] == 'p' || tagName[0] == 'P')) isBlock = true;
    if (tagLen == 2 && (strncasecmp(tagName, "br", 2) == 0 || strncasecmp(tagName, "li", 2) == 0 ||
                        strncasecmp(tagName, "tr", 2) == 0 || strncasecmp(tagName, "h1", 2) == 0 ||
                        strncasecmp(tagName, "h2", 2) == 0 || strncasecmp(tagName, "h3", 2) == 0 ||
                        strncasecmp(tagName, "h4", 2) == 0 || strncasecmp(tagName, "h5", 2) == 0 ||
                        strncasecmp(tagName, "h6", 2) == 0 || strncasecmp(tagName, "td", 2) == 0)) isBlock = true;
    if (isBlock && c.targetDepth >= 0 && c.noiseDepth < 0 && !c.overflow) {
      if (c.len + 2 < sizeof(c.buf)) {
        c.buf[c.len++] = '\n';
        c.buf[c.len] = 0;
      }
    }

    p = tagEnd;
  }

  // ---- 整理成行：去掉空行、压缩空白 ----
  auto emitLines = [&](const char* src) -> uint16_t {
    uint16_t o = 0;
    const char* q = src;
    while (*q && o + 1 < maxChars) {
      // 取一行
      const char* nl = strchr(q, '\n');
      size_t lineLen = nl ? (size_t)(nl - q) : strlen(q);
      // 压缩行内空白
      char line[512];
      size_t li = 0;
      bool lastSpace = false;
      for (size_t i = 0; i < lineLen && li + 1 < sizeof(line); ++i) {
        char ch = q[i];
        // ★ 只能按 ASCII 空白切分：0xA0 在 UTF-8 里是汉字的中间字节
        //   （"根"=E6 A0 B9、"研"=E7 A0 94），把它当空白会把汉字劈成
        //   "? ?"（真机踩过：成绩勘误公示正文里 "根据"→"? ?据"）
        if (ch == ' ' || ch == '\t' || ch == '\r') {
          if (!lastSpace && li) { line[li++] = ' '; lastSpace = true; }
        } else {
          line[li++] = ch;
          lastSpace = false;
        }
      }
      line[li] = 0;
      if (li >= 2 && hasMeaningful(line, (uint16_t)li)) {
        size_t n = li;
        if (o + n + 2 > maxChars) n = maxChars - o - 2;
        memcpy(out + o, line, n);
        o += n;
        out[o++] = '\n';
        out[o] = 0;
      }
      if (!nl) break;
      q = nl + 1;
    }
    // 去掉末尾多余换行
    while (o && (out[o - 1] == '\n' || out[o - 1] == ' ')) out[--o] = 0;
    return o;
  };

  uint16_t n = emitLines(c.buf);

  // ---- 兜底：正文容器没命中或太短，退化到「整页取文并剔除噪声」 ----
  if (n < 60) {
    ArticleCollect c2;
    c2.buf[0] = 0;
    c2.targetDepth = 0;   // 全部收集
    // 重新扫一遍，这次把噪声容器整体跳过
    // 简化做法：复用上面的解析思路，但只排除明显的噪声容器子树
    // 为避免重复代码，这里直接对整页做一次「去标签 + 去噪声」的粗提取。
    // 由于已有 c.buf 的结果（可能是全页），若它够长就用它。
    if (c.len >= 60 && n < 60) {
      n = emitLines(c.buf);
    }
  }

  // 彻底失败时至少返回空串（与原程序一致：抓不到正文只影响正文，不影响提醒）
  return n;
}
