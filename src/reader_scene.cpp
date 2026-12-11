// reader_scene.cpp —— 阅读页：章节抓取 / 重排 / 双屏翻页 / 下屏触控
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>

#include "scenes.h"

namespace fq {
namespace {

constexpr int kTextW = 912;
constexpr int kTopH = 620;
constexpr int kBotH = 656;
constexpr int kTopTextY = 96;
constexpr int kBotTextY = 798;
constexpr int kMarginX = 56;

SDL_Rect R(int x, int y, int w, int h) { return SDL_Rect{x, y, w, h}; }

}  // namespace

// ================================================================ 打开 / 抓取
void AppUI::openReader(int chapterIndex, int offset, bool lastPage) {
  if (chapterLoaded_ <= 0) {
    toast_ = "目录尚未加载完成";
    toastUntil_ = SDL_GetTicks64() + 2500;
    return;
  }
  int idx = clampInt(chapterIndex, 0, chapterLoaded_ - 1);
  if (page_ == Page::Reader && !layout_.empty()) saveProgress(true);

  detailFromReader_ = false;
  chapterIndex_ = idx;
  pendingOffset_ = offset;
  pendingLast_ = lastPage;
  page_ = Page::Reader;
  logInfo("page -> reader chapter=%d", chapterIndex);
  readerChrome_ = false;
  chapterError_.clear();
  chapterTitle_.clear();
  chapterKey_.clear();
  layout_ = ChapterLayout{};
  pageIndex_ = 0;
  prevPageIndex_ = 0;
  beginFetchChapter(idx, lastPage);
}

void AppUI::beginFetchChapter(int idx, bool lastPage) {
  if (book_.chapters.empty()) {
    chapterError_ = "目录为空";
    return;
  }
  idx = clampInt(idx, 0, static_cast<int>(book_.chapters.size()) - 1);
  const ChapterItem ch = book_.chapters[idx];
  const std::string key = book_.site + "::" + book_.id + "::" + ch.id;
  chapterIndex_ = idx;
  chapterKey_ = key;
  pendingLast_ = lastPage;
  chapterLoading_ = true;
  chapterError_.clear();

  for (const auto& kv : chapterCache_) {
    if (kv.first == key) {
      onChapterLoaded(kv.second, true);
      return;
    }
  }

  ChapterText disk;
  if (readChapterDisk(key, disk)) {
    chapterCache_.push_back({key, disk});
    if (chapterCache_.size() > 4) chapterCache_.pop_front();
    onChapterLoaded(disk, true);
    return;
  }

  const std::string site = book_.site, bookId = book_.id;
  tasks_.post([this, site, bookId, ch, key]() {
    ChapterText text;
    std::string err;
    // 先只看本地库（下载过的书秒开），未命中再回源站
    bool ok = backend_.chapter(site, bookId, ch, true, text, &err);
    if (!ok) {
      std::string err2;
      ok = backend_.chapter(site, bookId, ch, false, text, &err2);
      if (!ok && !err2.empty()) err = err2;
    }
    tasks_.postMain([this, key, ok, text, err]() {
      if (key != chapterKey_) return;  // 已翻到别的章
      chapterLoading_ = false;
      if (!ok) {
        chapterError_ = err.empty() ? "章节加载失败" : err;
        if (chapterError_.find("404") != std::string::npos) chapterError_ = "源站没有这一章";
        return;
      }
      chapterCache_.push_back({key, text});
      if (chapterCache_.size() > 4) chapterCache_.pop_front();
      writeChapterDisk(key, text);
      onChapterLoaded(text, false);
    });
  });
}

void AppUI::onChapterLoaded(const ChapterText& text, bool fromCache) {
  chapterLoading_ = false;
  chapterError_.clear();
  if (!text.title.empty()) {
    chapterTitle_ = text.title;
  } else if (chapterIndex_ < static_cast<int>(book_.chapters.size())) {
    chapterTitle_ = book_.chapters[chapterIndex_].title;
  }

  layout_ = ChapterLayout{};
  layout_.layout(cv_, text.content, kTextW, cfg_.fontSize, cfg_.lineRatio, cfg_.paragraphGap != 0);
  layout_.paginate(kTopH, kBotH);

  if (layout_.empty() || layout_.pageCount() == 0) {
    chapterError_ = "本章没有正文（可能需要在源站登录或订阅）";
    return;
  }

  int target = pendingOffset_;
  if (pendingLast_) {
    pageIndex_ = layout_.pageCount() - 1;
  } else if (target > 0) {
    pageIndex_ = layout_.pageForOffset(target);
  } else {
    pageIndex_ = 0;
  }
  pageIndex_ = clampInt(pageIndex_, 0, layout_.pageCount() - 1);
  prevPageIndex_ = pageIndex_;
  pendingOffset_ = 0;
  pendingLast_ = false;
  saveProgress(true);

  // 预取下一章，翻页时就不必等
  if (!prefetching_ && chapterIndex_ + 1 < chapterLoaded_) {
    int ni = chapterIndex_ + 1;
    std::string nkey = book_.site + "::" + book_.id + "::" + book_.chapters[ni].id;
    bool have = false;
    for (const auto& kv : chapterCache_)
      if (kv.first == nkey) have = true;
    if (!have) {
      prefetching_ = true;
      ChapterItem nch = book_.chapters[ni];
      std::string site = book_.site, id = book_.id;
      tasks_.post([this, site, id, nch, nkey]() {
        ChapterText t;
        std::string e;
        bool ok = backend_.chapter(site, id, nch, true, t, &e);
        if (!ok) ok = backend_.chapter(site, id, nch, false, t, &e);
        tasks_.postMain([this, nkey, ok, t]() {
          prefetching_ = false;
          if (!ok || t.content.empty()) return;
          for (const auto& kv : chapterCache_)
            if (kv.first == nkey) return;
          chapterCache_.push_back({nkey, t});
          if (chapterCache_.size() > 4) chapterCache_.pop_front();
          writeChapterDisk(nkey, t);
        });
      });
    }
  }
}

void AppUI::rebuildLayout(bool keepOffset) {
  std::string body = layout_.text();
  if (body.empty()) return;
  int keep = keepOffset ? layout_.offsetOfPage(pageIndex_) : 0;
  layout_ = ChapterLayout{};
  layout_.layout(cv_, body, kTextW, cfg_.fontSize, cfg_.lineRatio, cfg_.paragraphGap != 0);
  layout_.paginate(kTopH, kBotH);
  if (layout_.pageCount() == 0) return;
  pageIndex_ = keepOffset ? layout_.pageForOffset(keep) : 0;
  pageIndex_ = clampInt(pageIndex_, 0, layout_.pageCount() - 1);
  prevPageIndex_ = pageIndex_;
}

// ================================================================ 翻页
void AppUI::nextPage() {
  logInfo("reader nextPage from %d (pages=%d)", pageIndex_, layout_.pageCount());
  if (page_ != Page::Reader || chapterLoading_) return;
  if (layout_.pageCount() == 0) return;
  if (pageIndex_ + 1 < layout_.pageCount()) {
    prevPageIndex_ = pageIndex_;
    ++pageIndex_;
    pageTurnAt_ = SDL_GetTicks64();
    saveProgress(false);
  } else {
    nextChapter();
  }
}

void AppUI::prevPage() {
  if (page_ != Page::Reader || chapterLoading_) return;
  if (layout_.pageCount() == 0) return;
  if (pageIndex_ > 0) {
    prevPageIndex_ = pageIndex_;
    --pageIndex_;
    pageTurnAt_ = SDL_GetTicks64();
    saveProgress(false);
  } else {
    prevChapter();
  }
}

void AppUI::nextChapter() {
  if (chapterIndex_ + 1 >= chapterLoaded_) {
    toast_ = "已经是最后一章";
    toastUntil_ = SDL_GetTicks64() + 2200;
    return;
  }
  openReader(chapterIndex_ + 1, 0, false);
}

void AppUI::prevChapter() {
  if (chapterIndex_ <= 0) {
    toast_ = "已经是第一章";
    toastUntil_ = SDL_GetTicks64() + 2200;
    return;
  }
  openReader(chapterIndex_ - 1, 0, true);
}

void AppUI::jumpToChapter(int index) {
  if (index < 0 || index >= chapterLoaded_) return;
  openReader(index, 0, false);
}

void AppUI::toggleReaderChrome(bool on) {
  readerChrome_ = on;
}

// ================================================================ 章节缓存
std::string AppUI::chapterDiskPath(const std::string& key) const {
  size_t h = std::hash<std::string>{}(key);
  char buf[256];
  std::snprintf(buf, sizeof(buf), "%s/chapters/%016llx.txt", paths_.cache.c_str(),
                static_cast<unsigned long long>(h));
  return buf;
}

bool AppUI::readChapterDisk(const std::string& key, ChapterText& out) const {
  std::ifstream in(chapterDiskPath(key), std::ios::binary);
  if (!in) return false;
  std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  if (all.empty()) return false;
  size_t nl = all.find('\n');
  if (nl == std::string::npos) {
    out.title.clear();
    out.content = std::move(all);
  } else {
    out.title = all.substr(0, nl);
    out.content = all.substr(nl + 1);
  }
  return !out.content.empty();
}

void AppUI::writeChapterDisk(const std::string& key, const ChapterText& text) const {
  if (text.content.empty()) return;
  std::string path = chapterDiskPath(key);
  std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out << text.title << '\n';
    out.write(text.content.data(), static_cast<std::streamsize>(text.content.size()));
    if (!out.good()) return;
  }
  ::rename(tmp.c_str(), path.c_str());
}

// ================================================================ 更新
void AppUI::updateReader(InputState& in) {
  uint64_t now = SDL_GetTicks64();

  if (in.pressed[static_cast<int>(Btn::B)]) {
    if (readerChrome_) {
      toggleReaderChrome(false);
    } else {
      // 逐级返回：先回详情页，再按 B 才回书架/首页
      saveProgress(true);
      if (!book_.site.empty()) {
        detailFromReader_ = false;
        page_ = Page::Detail;
        detailChapterSel_ = chapterIndex_;
        chapterSel_ = chapterIndex_;
        chapterScroll_ = clampInt(chapterIndex_ - 2, 0, std::max(0, chapterLoaded_ - 8));
      } else {
        goHome();
      }
    }
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Start)]) {
    toggleReaderChrome(!readerChrome_);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::X)]) {
    saveProgress(true);
    detailFromReader_ = true;
    page_ = Page::Detail;
    detailChapterSel_ = chapterIndex_;
    chapterSel_ = chapterIndex_;
    chapterScroll_ = clampInt(chapterIndex_ - 2, 0, std::max(0, chapterLoaded_ - 8));
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Y)]) {
    saveProgress(true);
    settingsBack_ = Page::Reader;
    settingsSel_ = 0;  // 直接停在亮度行
    page_ = Page::Settings;
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Select)]) {
    saveProgress(true);
    settingsBack_ = Page::Reader;
    page_ = Page::Settings;
    return;
  }
  if (in.pressed[static_cast<int>(Btn::L1)]) {
    prevChapter();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::R1)]) {
    nextChapter();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Left)] || in.pressed[static_cast<int>(Btn::Up)] ||
      in.repeat[static_cast<int>(Btn::Left)] || in.repeat[static_cast<int>(Btn::Up)]) {
    prevPage();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Right)] || in.pressed[static_cast<int>(Btn::Down)] ||
      in.repeat[static_cast<int>(Btn::Right)] || in.repeat[static_cast<int>(Btn::Down)]) {
    nextPage();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::A)]) {
    nextPage();
    return;
  }

  // 章节错误：点一下重试
  if (!chapterError_.empty()) {
    if (tap_.click && tap_.y > 1000) {
      beginFetchChapter(chapterIndex_, false);
    }
    return;
  }

  // 工具栏
  if (readerChrome_) {
    struct BtnDef {
      SDL_Rect r;
      int action;
    };
    const BtnDef top[5] = {
        {R(24, 780, 120, 60), 0}, {R(152, 780, 120, 60), 1}, {R(280, 780, 120, 60), 2},
        {R(408, 780, 120, 60), 3}, {R(536, 780, 120, 60), 4}};
    for (const auto& b : top) {
      if (hit(b.r)) {
        if (b.action == 0) {
          saveProgress(true);
          if (!book_.site.empty()) {
            detailFromReader_ = false;
            page_ = Page::Detail;
            detailChapterSel_ = chapterIndex_;
            chapterSel_ = chapterIndex_;
            chapterScroll_ = clampInt(chapterIndex_ - 2, 0, std::max(0, chapterLoaded_ - 8));
          } else {
            goHome();
          }
        } else if (b.action == 1) {
          saveProgress(true);
          detailFromReader_ = true;
          page_ = Page::Detail;
          detailChapterSel_ = chapterIndex_;
          chapterSel_ = chapterIndex_;
          chapterScroll_ = clampInt(chapterIndex_ - 2, 0, std::max(0, chapterLoaded_ - 8));
        } else if (b.action == 2) {
          saveProgress(true);
          settingsBack_ = Page::Reader;
          settingsSel_ = 0;
          page_ = Page::Settings;
        } else if (b.action == 3) {
          cfg_.fontSize = cfg_.fontSize >= 40 ? 24 : cfg_.fontSize + 2;
          settings_.setDirty();
          rebuildLayout(true);
          char buf[48];
          std::snprintf(buf, sizeof(buf), "字号 %d", cfg_.fontSize);
          osd_ = buf;
          osdUntil_ = now + 1600;
        } else {
          saveProgress(true);
          settingsBack_ = Page::Reader;
          page_ = Page::Settings;
        }
        return;
      }
    }
    const BtnDef bottom[5] = {
        {R(24, 1432, 180, 76), 0}, {R(220, 1432, 180, 76), 1}, {R(416, 1432, 180, 76), 2},
        {R(612, 1432, 180, 76), 3}, {R(808, 1432, 180, 76), 4}};
    for (const auto& b : bottom) {
      if (hit(b.r)) {
        if (b.action == 0) prevChapter();
        else if (b.action == 1) prevPage();
        else if (b.action == 2) {
          saveProgress(true);
          detailFromReader_ = true;
          page_ = Page::Detail;
          detailChapterSel_ = chapterIndex_;
          chapterSel_ = chapterIndex_;
          chapterScroll_ = clampInt(chapterIndex_ - 2, 0, std::max(0, chapterLoaded_ - 8));
        } else if (b.action == 3) nextPage();
        else nextChapter();
        return;
      }
    }
    // 点正文区域收起工具栏
    if (tap_.click && tap_.y > 870 && tap_.y < 1400) {
      toggleReaderChrome(false);
      return;
    }
  }

  if (chapterLoading_) return;
  if (layout_.pageCount() == 0) return;

  if (tap_.swipeUp) {
    nextPage();
    return;
  }
  if (tap_.swipeDown) {
    prevPage();
    return;
  }

  if (tap_.click && tap_.y > 880 && tap_.y < 1400) {
    int x = tap_.x;
    if (x < 340) {
      if (cfg_.turn > 0) prevPage();
      else nextPage();
    } else if (x > 684) {
      if (cfg_.turn > 0) nextPage();
      else prevPage();
    } else {
      toggleReaderChrome(true);
    }
    return;
  }
  if (tap_.click && tap_.y >= 1400) {
    nextPage();
  }
}

// ================================================================ 渲染
void AppUI::renderReader() {
  const ReaderTheme& rt = readerTheme(cfg_.theme);
  cv_.fill(rt.bg);

  if (layout_.empty() && chapterLoading_) {
    cv_.textEllipsis(book_.title, kMarginX, 24, 600, rt.dim, 20);
    // 首开（还没有章名）说清楚是第一次打开；换章则是普通加载
    cv_.textCenter(chapterTitle_.empty() ? "第一次打开，正在加载中" : "正在加载章节…", kW / 2, 320,
                  rt.text, 30);
    const int dots = static_cast<int>((SDL_GetTicks64() / 350) % 4);
    std::string d;
    for (int i = 0; i < dots; ++i) d += "·";
    cv_.textCenter(d, kW / 2, 370, rt.dim, 34);
    return;
  }
  if (!chapterError_.empty()) {
    cv_.textEllipsis(book_.title, kMarginX, 24, 600, rt.dim, 20);
    cv_.textCenter("这一章暂时打不开", kW / 2, 320, rt.text, 30);
    cv_.textCenter(chapterError_, kW / 2, 376, rt.dim, 21);
    cv_.textCenter("点屏幕重试，或按 L1 / R1 换一章", kW / 2, 424, rt.dim, 20);
    return;
  }
  if (layout_.pageCount() == 0) {
    // 目录还在拉、章节还没到的时候会走到这里；别让用户以为是空书
    cv_.textCenter("第一次打开，正在加载中", kW / 2, 360, rt.text, 28);
    const int dots = static_cast<int>((SDL_GetTicks64() / 350) % 4);
    std::string d;
    for (int i = 0; i < dots; ++i) d += "·";
    cv_.textCenter(d, kW / 2, 410, rt.dim, 32);
    return;
  }

  int ci = clampInt(chapterIndex_, 0, std::max(0, static_cast<int>(book_.chapters.size()) - 1));
  std::string chTitle = chapterTitle_;
  if (chTitle.empty() && ci < static_cast<int>(book_.chapters.size())) chTitle = book_.chapters[ci].title;

  // 上屏页眉
  cv_.textEllipsis(book_.title, kMarginX, 22, 420, rt.dim, 20);
  cv_.textRight(chTitle, kW - kMarginX, 22, rt.dim, 20);
  cv_.hline(kMarginX, kW - kMarginX, 64, theme::withAlpha(rt.dim, 70));

  const ReaderPage& pg = layout_.page(pageIndex_);
  const auto& lines = layout_.lines();
  int li = pg.firstLine;
  float y = kTopTextY;
  for (int i = 0; i < pg.topCount && li < static_cast<int>(lines.size()); ++i, ++li) {
    const TextLine& tl = lines[li];
    int x = kMarginX + (tl.indent ? cfg_.fontSize * 2 : 0);
    cv_.text(tl.text, x, static_cast<int>(y), rt.text, cfg_.fontSize);
    y += tl.height;
  }

  // 上屏页脚
  char pageBuf[64];
  std::snprintf(pageBuf, sizeof(pageBuf), "%d / %d", pageIndex_ + 1, layout_.pageCount());
  cv_.text(pageBuf, kMarginX, 714, rt.dim, 18);
  int pct = (chapterIndex_ * 1000 / std::max(1, chapterTotal_)) +
            (layout_.pageCount() > 1 ? (pageIndex_ + 1) * 100 / layout_.pageCount() /
                                           std::max(1, chapterTotal_)
                                     : 0);
  char pctBuf[32];
  std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", clampInt(pct, 0, 100));
  cv_.textRight(pctBuf, kW - kMarginX, 714, rt.dim, 18);
  cv_.rect(R(kMarginX, 746, kW - 2 * kMarginX, 3), theme::withAlpha(rt.dim, 60));
  int barW = (kW - 2 * kMarginX) * (pageIndex_ + 1) / std::max(1, layout_.pageCount());
  cv_.rect(R(kMarginX, 746, barW, 3), theme::withAlpha(rt.dim, 180));

  // 下屏正文
  li = pg.firstLine + pg.topCount;
  y = kBotTextY;
  for (int i = 0; i < pg.botCount && li < static_cast<int>(lines.size()); ++i, ++li) {
    const TextLine& tl = lines[li];
    int x = kMarginX + (tl.indent ? cfg_.fontSize * 2 : 0);
    cv_.text(tl.text, x, static_cast<int>(y), rt.text, cfg_.fontSize);
    y += tl.height;
  }

  // 下屏页脚
  cv_.text("第 " + std::to_string(chapterIndex_ + 1) + " 章 / 共 " +
               std::to_string(std::max(chapterTotal_, chapterLoaded_)) + " 章",
           kMarginX, 1458, rt.dim, 18);
  cv_.textRight(clockText(), kW - kMarginX, 1458, rt.dim, 18);
  cv_.rect(R(kMarginX, 1488, kW - 2 * kMarginX, 3), theme::withAlpha(rt.dim, 60));
  int totalPct = chapterTotal_ > 0 ? (chapterIndex_ + 1) * 100 / chapterTotal_ : 0;
  cv_.rect(R(kMarginX, 1488, (kW - 2 * kMarginX) * totalPct / 100, 3),
           theme::withAlpha(rt.dim, 170));

  if (readerChrome_) {
    // 下屏顶部工具条
    cv_.rect(R(0, 768, kW, 96), theme::SURFACE);
    const char* topLabels[5] = {"返回", "目录", "亮度", "字号", "设置"};
    for (int i = 0; i < 5; ++i) {
      SDL_Rect r = R(24 + i * 128, 780, 120, 60);
      cv_.roundRect(r, 12, theme::SURFACE2);
      cv_.textCenter(topLabels[i], r.x + r.w / 2, r.y + 14, theme::TEXT, 24);
    }
    cv_.textRight(chTitle, 990, 796, theme::TEXT_DIM, 20);

    // 下屏底部翻页条
    cv_.rect(R(0, 1408, kW, 128), theme::SURFACE);
    const char* botLabels[5] = {"上一章", "上一页", "目录", "下一页", "下一章"};
    for (int i = 0; i < 5; ++i) {
      SDL_Rect r = R(24 + i * 196, 1432, 180, 76);
      cv_.roundRect(r, 14, i == 3 ? theme::ACCENT : theme::SURFACE2);
      cv_.textCenter(botLabels[i], r.x + r.w / 2, r.y + 20,
                     i == 3 ? SDL_Color{0x1A, 0x12, 0x06, 255} : theme::TEXT, 26);
    }
  }
}

}  // namespace fq
