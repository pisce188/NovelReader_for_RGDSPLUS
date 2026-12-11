// reader —— 章节排版：按像素宽度折行，再按上下屏高度分页。
// 排版只做一次，翻页只切页；字号/行距/宽度变化时重新排版并按字符偏移定位。
#include "reader.h"

#include <algorithm>
#include <cmath>

namespace fq {
namespace {

bool isPunct(uint32_t cp) {
  static const char* puncts = "，。、；：！？）》」』】〕”’…—·";
  for (const char* p = puncts; *p;) {
    unsigned char c = static_cast<unsigned char>(*p);
    uint32_t v = 0;
    int n = 1;
    if ((c & 0xE0) == 0xC0) {
      v = c & 0x1F;
      n = 2;
    } else if ((c & 0xF0) == 0xE0) {
      v = c & 0x0F;
      n = 3;
    }
    for (int k = 1; k < n; ++k) v = (v << 6) | (static_cast<unsigned char>(p[k]) & 0x3F);
    if (v == cp) return true;
    p += n;
  }
  return false;
}

bool isFullSpace(uint32_t cp) { return cp == 0x3000 || cp == ' ' || cp == '\t'; }

}  // namespace

void ChapterLayout::layout(Canvas& canvas, const std::string& text, int width, int fontSize,
                           int lineRatio, bool paragraphGap) {
  text_ = text;
  lines_.clear();
  pages_.clear();
  if (fontSize != fontSize_) widthCache_.clear();
  fontSize_ = fontSize;
  lineH_ = std::round(fontSize * lineRatio / 100.0f);
  paraGap_ = paragraphGap ? std::round(fontSize * 0.45f) : 0;

  cps_ = utf8Decode(text_);
  cpLen_ = static_cast<int>(cps_.size());
  const float maxW = static_cast<float>(width);
  const float fullW = static_cast<float>(charWidth(canvas, 0x4E2D, fontSize));

  // 逐段处理：段落 = 连续非空行
  size_t begin = 0;
  int cpIndex = 0;
  while (begin <= text_.size()) {
    size_t end = text_.find('\n', begin);
    if (end == std::string::npos) end = text_.size();
    std::string para = text_.substr(begin, end - begin);

    if (para.empty()) {
      // 空行 → 半行间距
      if (!lines_.empty()) {
        TextLine blank;
        blank.cpStart = cpIndex;
        blank.byteStart = static_cast<int>(begin);
        blank.cpLen = 0;
        blank.byteLen = 0;
        blank.height = std::round(lineH_ * 0.55f);
        blank.paragraphEnd = false;
        lines_.push_back(blank);
      }
    } else {
      // 去掉段首的普通空格（全角空格保留），排版时统一加两字缩进
      size_t pstart = 0;
      while (pstart < para.size() && (para[pstart] == ' ' || para[pstart] == '\t')) ++pstart;
      bool manualIndent = pstart >= 3 && para.compare(0, 3, "\xE3\x80\x80") == 0;
      size_t i = pstart;
      int cp = cpIndex + static_cast<int>(utf8Decode(para.substr(0, pstart)).size());
      bool firstLine = true;

      while (i < para.size()) {
        size_t lineStart = i;
        int lineCp = cp;
        int lineCpLen = 0;
        float x = 0;
        bool indent = firstLine && !manualIndent;
        if (indent) x += fullW * 2;

        while (i < para.size()) {
          // 取一个码点
          unsigned char c = static_cast<unsigned char>(para[i]);
          int n = 1;
          uint32_t v = c;
          if ((c & 0xE0) == 0xC0) {
            n = 2;
            v = c & 0x1F;
          } else if ((c & 0xF0) == 0xE0) {
            n = 3;
            v = c & 0x0F;
          } else if ((c & 0xF8) == 0xF0) {
            n = 4;
            v = c & 0x07;
          }
          if (i + static_cast<size_t>(n) > para.size()) n = 1;
          for (int k = 1; k < n; ++k) v = (v << 6) | (static_cast<unsigned char>(para[i + k]) & 0x3F);
          float w = static_cast<float>(charWidth(canvas, v, fontSize));
          if (lineCpLen > 0 && x + w > maxW + 0.5f) break;
          x += w;
          i += static_cast<size_t>(n);
          cp++;
          lineCpLen++;
        }

        // 行首标点悬挂：把断点处的标点拉回本行（最多两个字宽，避免整行超太多）
        while (i < para.size() && isPunct(0)) break;
        while (i < para.size()) {
          unsigned char c = static_cast<unsigned char>(para[i]);
          int n = 1;
          uint32_t v = c;
          if ((c & 0xE0) == 0xC0) {
            n = 2;
            v = c & 0x1F;
          } else if ((c & 0xF0) == 0xE0) {
            n = 3;
            v = c & 0x0F;
          } else if ((c & 0xF8) == 0xF0) {
            n = 4;
            v = c & 0x07;
          }
          if (i + static_cast<size_t>(n) > para.size()) n = 1;
          for (int k = 1; k < n; ++k) v = (v << 6) | (static_cast<unsigned char>(para[i + k]) & 0x3F);
          if (!isPunct(v)) break;
          float w = static_cast<float>(charWidth(canvas, v, fontSize));
          if (x + w > maxW + fullW) break;
          x += w;
          i += static_cast<size_t>(n);
          cp++;
          lineCpLen++;
        }

        if (lineCpLen == 0 && i < para.size()) {
          // 兜底：单字超宽也必须推进，避免死循环
          unsigned char c = static_cast<unsigned char>(para[i]);
          int n = 1;
          if ((c & 0xE0) == 0xC0) n = 2;
          else if ((c & 0xF0) == 0xE0) n = 3;
          else if ((c & 0xF8) == 0xF0) n = 4;
          if (i + static_cast<size_t>(n) > para.size()) n = 1;
          i += static_cast<size_t>(n);
          cp++;
          lineCpLen = 1;
        }

        TextLine l;
        l.text = para.substr(lineStart, i - lineStart);
        l.cpStart = lineCp;
        l.cpLen = lineCpLen;
        l.byteStart = static_cast<int>(begin + lineStart);
        l.byteLen = static_cast<int>(i - lineStart);
        l.indent = indent;
        l.paragraphEnd = (i >= para.size());
        l.height = static_cast<float>(lineH_) + (l.paragraphEnd ? paraGap_ : 0);
        lines_.push_back(l);
        firstLine = false;
      }
      if (para.size() == 0) {
        // 全空白段：忽略
      }
    }

    cpIndex += static_cast<int>(utf8Decode(para).size()) + 1;  // +1 为换行符
    if (end >= text_.size()) break;
    begin = end + 1;
  }

  if (lines_.empty()) {
    pages_.push_back(ReaderPage{});
  }
}

void ChapterLayout::paginate(float topHeight, float botHeight) {
  pages_.clear();
  int i = 0;
  const int n = static_cast<int>(lines_.size());
  while (i < n) {
    ReaderPage p;
    p.firstLine = i;
    float h = 0;
    while (i < n && h + lines_[static_cast<size_t>(i)].height <= topHeight + 0.5f) {
      h += lines_[static_cast<size_t>(i)].height;
      ++i;
      ++p.topCount;
    }
    h = 0;
    while (i < n && h + lines_[static_cast<size_t>(i)].height <= botHeight + 0.5f) {
      h += lines_[static_cast<size_t>(i)].height;
      ++i;
      ++p.botCount;
    }
    if (p.topCount == 0 && p.botCount == 0 && i < n) {
      p.topCount = 1;
      ++i;
    }
    pages_.push_back(p);
  }
  if (pages_.empty()) pages_.push_back(ReaderPage{});
}

const ReaderPage& ChapterLayout::page(int i) const {
  if (pages_.empty()) return pages_[0];
  if (i < 0) i = 0;
  if (i >= static_cast<int>(pages_.size())) i = static_cast<int>(pages_.size()) - 1;
  return pages_[static_cast<size_t>(i)];
}

int ChapterLayout::pageForOffset(int cpOffset) const {
  if (pages_.empty()) return 0;
  if (cpOffset <= 0) return 0;
  int line = 0;
  for (int i = 0; i < static_cast<int>(lines_.size()); ++i) {
    const TextLine& l = lines_[static_cast<size_t>(i)];
    if (l.cpStart <= cpOffset) line = i;
    if (cpOffset < l.cpStart + l.cpLen) {
      line = i;
      break;
    }
  }
  for (int p = static_cast<int>(pages_.size()) - 1; p >= 0; --p) {
    if (pages_[static_cast<size_t>(p)].firstLine <= line) return p;
  }
  return 0;
}

int ChapterLayout::offsetOfPage(int pageIndex) const {
  const ReaderPage& p = page(pageIndex);
  if (p.firstLine >= 0 && p.firstLine < static_cast<int>(lines_.size())) {
    return lines_[static_cast<size_t>(p.firstLine)].cpStart;
  }
  return 0;
}

float ChapterLayout::charWidth(Canvas& canvas, uint32_t cp, int fontSize) {
  auto it = widthCache_.find(cp);
  if (it != widthCache_.end()) return it->second;
  std::string one = utf8Encode(cp);
  float w = static_cast<float>(canvas.measure(one, fontSize));
  if (w <= 0) w = static_cast<float>(fontSize);
  widthCache_[cp] = w;
  return w;
}

}  // namespace fq
