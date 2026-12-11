// reader —— 章节排版 / 分页 / 双屏绘制
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "core.h"
#include "ui.h"

namespace fq {

struct TextLine {
  std::string text;
  int cpStart = 0;   // 章节内码点偏移
  int cpLen = 0;
  float height = 0;  // 本行占用高度（含段后间距）
  bool indent = false;
  bool paragraphEnd = false;
  int byteStart = 0;
  int byteLen = 0;
};

struct ReaderPage {
  int firstLine = 0;
  int topCount = 0;
  int botCount = 0;
};

class ChapterLayout {
 public:
  // 排版整章。width 为正文宽度（画布像素）。
  void layout(Canvas& canvas, const std::string& text, int width, int fontSize, int lineRatio,
              bool paragraphGap);
  void paginate(float topHeight, float botHeight);

  int pageCount() const { return static_cast<int>(pages_.size()); }
  const ReaderPage& page(int i) const;
  int pageForOffset(int cpOffset) const;
  int offsetOfPage(int pageIndex) const;
  const std::vector<TextLine>& lines() const { return lines_; }
  const std::string& text() const { return text_; }
  int cpLength() const { return cpLen_; }
  float lineHeight() const { return lineH_; }
  bool empty() const { return lines_.empty(); }

 private:
  float charWidth(Canvas& canvas, uint32_t cp, int fontSize);

  std::string text_;
  std::vector<TextLine> lines_;
  std::vector<ReaderPage> pages_;
  std::vector<uint32_t> cps_;  // 解码后的码点，便于按偏移切片
  std::map<uint32_t, float> widthCache_;
  float lineH_ = 46;
  float paraGap_ = 0;
  int fontSize_ = 30;
  int cpLen_ = 0;
};

}  // namespace fq
