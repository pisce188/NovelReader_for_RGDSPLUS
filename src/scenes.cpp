// scenes.cpp —— 书架 / 搜索 / 详情 / 设置与通用组件
// 阅读页在 reader_scene.cpp。
#include "scenes.h"

#include "brightness.h"
#include "sysinfo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace fq {
namespace {

SDL_Rect R(int x, int y, int w, int h) { return SDL_Rect{x, y, w, h}; }

SDL_Color alpha(SDL_Color c, int a) { return theme::withAlpha(c, a); }

const char* kKbRows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
int kbKeyCount(int row) { return row == 0 ? 10 : (row == 1 ? 9 : 7); }

SDL_Rect kbKeyRect(int row, int col) {
  const int w = 88, h = 76, gap = 8;
  int n = kbKeyCount(row);
  int x0 = (1024 - (n * w + (n - 1) * gap)) / 2;
  int y0 = 856 + row * (h + gap);
  return R(x0 + col * (w + gap), y0, w, h);
}

SDL_Rect kbBackRect() {
  const int w = 88, h = 76, gap = 8;
  int x0 = (1024 - (7 * w + 6 * gap)) / 2;
  int y0 = 856 + 2 * (h + gap);
  int last = x0 + 7 * (w + gap) - gap;
  return R(last + gap, y0, 148, h);
}

SDL_Rect kbBottomRect(int i) {
  const int h = 76, gap = 8;
  int y = 856 + 3 * (h + gap);
  int widths[4] = {150, 392, 150, 180};
  int total = widths[0] + widths[1] + widths[2] + widths[3] + 3 * gap;
  int x = (1024 - total) / 2;
  for (int k = 0; k < i; ++k) x += widths[k] + gap;
  return R(x, y, widths[i], h);
}

SDL_Rect candRect(int i) {
  int w = 104, gap = 8;
  return R(40 + i * (w + gap), 786, w, 52);
}

const char* sourceLabel(const std::string& site) {
  if (site == "qidian") return "起点";
  if (site == "qqreader") return "QQ阅读";
  if (site == "fanqienovel") return "番茄";
  if (site == "biquge5") return "笔趣阁";
  if (site == "shuhaige") return "书海阁";
  if (site == "ciweimao") return "刺猬猫";
  if (site == "sfacg") return "SF轻小说";
  if (site == "linovelib") return "哔哩轻小说";
  if (site == "ciyuanji") return "次元姬";
  if (site == "alicesw") return "爱丽丝";
  if (site == "esjzone") return "ESJ";
  if (site == "tianyabooks") return "天涯";
  return site.c_str();
}

std::vector<std::string> splitComma(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s) {
    if (ch == ',') {
      std::string t = trim(cur);
      if (!t.empty()) out.push_back(t);
      cur.clear();
    } else {
      cur.push_back(ch);
    }
  }
  std::string t = trim(cur);
  if (!t.empty()) out.push_back(t);
  return out;
}

}  // namespace

AppUI::AppUI(Platform& plat, Canvas& canvas, const Paths& paths, TaskRunner& tasks,
             SettingsStore& settings, Library& library, Backend& backend)
    : plat_(plat),
      cv_(canvas),
      paths_(paths),
      tasks_(tasks),
      settings_(settings),
      library_(library),
      backend_(backend),
      cfg_(settings.get()) {}

// ================================================================ 生命周期
void AppUI::start() {
  startMs_ = SDL_GetTicks64();
  imeReady_ = ime_.load(paths_.assets + "/pinyin.dat");
  applyBrightness(cfg_.brightness, false);
  if (cfg_.keepAwake) SDL_DisableScreenSaver();
  library_.load(paths_);
  catalogs_.setPaths(paths_);

  backendStarting_ = true;
  backendStatus_ = "正在启动内置书源…";
  tasks_.post([this]() {
    std::string err;
    bool ok = backend_.start(paths_);
    if (!ok) err = backend_.lastError();
    tasks_.postMain([this, ok, err]() {
      backendStarting_ = false;
      backendReady_ = ok;
      backendError_ = err;
      if (ok) {
        backendStatus_ = backend_.external() ? "复用已有书源服务" : "内置书源已就绪";
      } else {
        backendStatus_ = "书源启动失败";
        toast_ = err.empty() ? "内置书源启动失败，请检查安装包" : err;
        toastUntil_ = SDL_GetTicks64() + 5000;
      }
    });
  });
}

void AppUI::update(InputState& in) {
  if (quit_) return;
  in_ = &in;

  // 调试：--site/--book 直接打开书籍详情并读指定章
  if (!debugBookId_.empty() && !debugBookStarted_ && backendReady_) {
    debugBookStarted_ = true;
    BookInfo info;
    info.site = debugSite_;
    info.id = debugBookId_;
    openDetail(info);
    if (debugChapter_ >= 0) {
      pendingChapter_ = debugChapter_;
      pendingOffset_ = 0;
    }
  }

  // 调试：--query 在书源就绪后自动进搜索并检索一次
  if (!debugQuery_.empty() && !debugSearchDone_ && backendReady_) {
    debugSearchDone_ = true;
    query_ = debugQuery_;
    pinyin_.clear();
    goSearch();
    doSearch();
  }

  if (in.pressed[static_cast<int>(Btn::Quit)]) {
    quit_ = true;
    return;
  }
  if (in.down[static_cast<int>(Btn::Select)] && in.pressed[static_cast<int>(Btn::Start)]) {
    quit_ = true;
    return;
  }

  updateTap(in);

  switch (page_) {
    case Page::Home:
      updateHome(in);
      break;
    case Page::Search:
      updateSearch(in);
      break;
    case Page::Detail:
      updateDetail(in);
      break;
    case Page::Reader:
      updateReader(in);
      break;
    case Page::Settings:
      updateSettings(in);
      break;
  }

  updateToast();
  updateDownload();

  if (settings_.dirty() && SDL_GetTicks64() - startMs_ > 1500) {
    if ((SDL_GetTicks64() / 1000) % 2 == 0) saveSettings();
  }
  if (library_.dirty() && page_ != Page::Reader) {
    if ((SDL_GetTicks64() / 1000) % 3 == 0) {
      library_.save();
      library_.clearDirty();
    }
  }
}

void AppUI::updateTap(InputState& in) {
  uint64_t now = SDL_GetTicks64();
  tap_.pressed = in.touchPressed;
  tap_.released = in.touchReleased;
  tap_.down = in.touchDown;
  tap_.click = false;
  tap_.swipeUp = tap_.swipeDown = false;
  if (in.touchPressed) {
    logInfo("tap down %d,%d", in.touchX, in.touchY);
    tap_.sx = tap_.x = in.touchX;
    tap_.sy = tap_.y = in.touchY;
    tap_.dx = tap_.dy = 0;
    tap_.startMs = now;
    tap_.longFired = false;
  }
  if (in.touchDown) {
    tap_.x = in.touchX;
    tap_.y = in.touchY;
    tap_.dx = tap_.x - tap_.sx;
    tap_.dy = tap_.y - tap_.sy;
    float held = (now - tap_.startMs) / 1000.0f;
    if (!tap_.longFired && held >= 0.6f && std::abs(tap_.dx) < 24 && std::abs(tap_.dy) < 24) {
      tap_.longFired = true;
      if (page_ == Page::Reader) toggleReaderChrome(!readerChrome_);
    }
  }
  if (in.touchReleased) {
    tap_.x = in.touchX;
    tap_.y = in.touchY;
    tap_.dx = tap_.x - tap_.sx;
    tap_.dy = tap_.y - tap_.sy;
    tap_.duration = (now - tap_.startMs) / 1000.0f;
    logInfo("tap up %d,%d delta=%d,%d %.2fs%s", tap_.x, tap_.y, tap_.dx, tap_.dy,
            tap_.duration, tap_.longFired ? " long" : "");
    if (!tap_.longFired) {
      if (std::abs(tap_.dx) < 24 && std::abs(tap_.dy) < 24) {
        tap_.click = true;
      } else if (tap_.dy <= -60 && std::abs(tap_.dy) > std::abs(tap_.dx)) {
        tap_.swipeUp = true;
      } else if (tap_.dy >= 60 && std::abs(tap_.dy) > std::abs(tap_.dx)) {
        tap_.swipeDown = true;
      }
    }
  }
}

void AppUI::updateToast() {
  uint64_t now = SDL_GetTicks64();
  if (!toast_.empty() && now > toastUntil_) toast_.clear();
  if (!osd_.empty() && now > osdUntil_) osd_.clear();
}

void AppUI::shutdown() {
  saveProgress(true);
  saveSettings();
  library_.save();
  backend_.stop();
}

// ================================================================ 动作
static const char* pageName(int p);

void AppUI::goHome() {
  saveProgress(true);
  page_ = Page::Home;
  logInfo("page -> home");
  readerChrome_ = false;
  if (homeSel_ >= static_cast<int>(library_.items().size()))
    homeSel_ = std::max(0, static_cast<int>(library_.items().size()) - 1);
}

void AppUI::goSearch() {
  page_ = Page::Search;
  logInfo("page -> search");
  if (query_.empty()) {
    kbFocus_ = false;
    kbRow_ = 1;
    kbCol_ = 0;
  }
}

void AppUI::goBack() {
  if (page_ == Page::Reader) {
    goHome();
  } else if (page_ == Page::Detail) {
    goHome();
  } else if (page_ == Page::Settings) {
    page_ = settingsBack_;
  } else if (page_ == Page::Search) {
    goHome();
  }
}

void AppUI::openRecord(const BookRecord& rec, bool readNow) {
  book_ = BookInfo{};
  book_.site = rec.site;
  book_.id = rec.bookId;
  book_.title = rec.title;
  book_.author = rec.author;
  book_.description = rec.description;
  book_.coverUrl = rec.coverUrl;
  book_.totalChapters = rec.totalChapters;
  chapterTotal_ = rec.totalChapters;
  chapterLoaded_ = 0;
  chapterNextPage_ = 1;
  chapterPages_ = 1;
  chapterSel_ = rec.chapterIndex;
  chapterScroll_ = std::max(0, rec.chapterIndex - 2);
  detailChapterSel_ = readNow ? rec.chapterIndex : -1;
  pendingChapter_ = readNow ? rec.chapterIndex : -1;
  pendingOffset_ = rec.charOffset;
  pendingLast_ = false;
  bookLoaded_ = false;
  bookError_.clear();
  page_ = readNow ? Page::Reader : Page::Detail;
  chapterTitle_.clear();
  chapterKey_.clear();
  chapterError_.clear();
  // 直接进阅读页时目录还在异步加载，先显示加载动画，别闪一帧“没有内容”
  chapterLoading_ = readNow;
  layout_ = ChapterLayout{};
  chapterIndex_ = rec.chapterIndex;
  pageIndex_ = 0;

  Catalog cat;
  if (catalogs_.load(book_.site, book_.id, cat) && cat.total > 0) {
    applyCachedCatalog(cat);
    if (readNow && chapterLoaded_ > 0) {
      int idx = clampInt(rec.chapterIndex, 0, chapterLoaded_ - 1);
      openReader(idx, rec.charOffset, false);
    } else {
      validateCatalog();
    }
    return;
  }
  beginLoadBook(1, true);
}

void AppUI::openDetail(const BookInfo& info) {
  detailSources_.clear();
  detailSourceIdx_ = 0;
  sourcePicker_ = false;
  book_ = info;
  book_.chapters.clear();
  book_.totalChapters = std::max(book_.totalChapters, static_cast<int>(info.chapters.size()));
  chapterTotal_ = book_.totalChapters;
  chapterLoaded_ = 0;
  chapterNextPage_ = 1;
  chapterPages_ = 1;
  chapterSel_ = 0;
  chapterScroll_ = 0;
  detailChapterSel_ = -1;
  pendingChapter_ = -1;
  pendingLast_ = false;
  bookLoaded_ = false;
  bookError_.clear();
  page_ = Page::Detail;
  logInfo("page -> detail %s/%s", book_.site.c_str(), book_.id.c_str());
  Catalog cat;
  if (catalogs_.load(book_.site, book_.id, cat) && cat.total > 0) {
    applyCachedCatalog(cat);
    validateCatalog();  // 后台校验，不阻塞本地目录展示
  } else {
    beginLoadBook(1, true);
  }
}

void AppUI::openDetail(const SearchItem& item) {
  BookInfo info;
  info.site = item.site;
  info.id = item.bookId;
  info.title = item.title;
  info.author = item.author;
  info.description = item.description;
  info.coverUrl = item.coverUrl;
  info.totalChapters = 0;
  openDetail(info);
  detailSources_ = item.sources;
  if (detailSources_.empty())
    detailSources_.push_back(SourceVariant{item.site, item.bookId, item.title, item.latest});
  for (size_t i = 0; i < detailSources_.size(); ++i) {
    if (detailSources_[i].site == item.site) { detailSourceIdx_ = static_cast<int>(i); break; }
  }
  // 后台并发统计各源章节数，用户打开换源面板时通常已经就绪
  for (const auto& sv : detailSources_) fetchSourceStat(sv);
}

void AppUI::fetchSourceStat(const SourceVariant& sv) {
  std::string key = sv.site + "::" + sv.bookId;
  auto it = sourceStats_.find(key);
  if (it != sourceStats_.end() && it->second.total != -1) return;
  SourceStat st;
  st.total = -2;  // 统计中
  st.latest = sv.latest;
  sourceStats_[key] = st;
  ++sourceStatPending_;
  std::string site = sv.site, id = sv.bookId;
  tasks_.post([this, site, id, key]() {
    int total = 0, pages = 1, readable = 0;
    std::string latest, err;
    BookInfo chunk;
    bool ok = backend_.detail(site, id, 1, 500, chunk, &total, &pages, &err);
    if (ok) {
      for (const auto& c : chunk.chapters) {
        if (!c.locked) ++readable;
        if (!c.title.empty()) latest = c.title;
      }
      for (int p = 2; p <= pages && p <= 8; ++p) {
        BookInfo more;
        int t2 = 0, p2 = 1;
        std::string e2;
        if (!backend_.detail(site, id, p, 500, more, &t2, &p2, &e2)) continue;
        for (const auto& c : more.chapters) {
          if (!c.locked) ++readable;
          if (!c.title.empty()) latest = c.title;
        }
      }
    }
    tasks_.postMain([this, key, ok, total, readable, latest]() {
      --sourceStatPending_;
      if (ok) {
        sourceStats_[key].total = total;
        sourceStats_[key].readable = readable;
        if (!latest.empty()) sourceStats_[key].latest = latest;
      } else {
        sourceStats_[key].total = -1;
      }
    });
  });
}

void AppUI::switchSource(int idx) {
  if (idx < 0 || idx >= static_cast<int>(detailSources_.size())) return;
  std::vector<SourceVariant> keep = detailSources_;
  int keepIdx = idx;
  SourceVariant sv = detailSources_[idx];
  sourcePicker_ = false;
  BookInfo info;
  info.site = sv.site;
  info.id = sv.bookId;
  info.title = book_.title.empty() ? sv.title : book_.title;
  info.author = book_.author;
  info.description = book_.description;
  info.coverUrl = book_.coverUrl;
  openDetail(info);
  detailSources_ = keep;
  detailSourceIdx_ = keepIdx;
  for (const auto& s : detailSources_) fetchSourceStat(s);
  toast_ = std::string("已切换到 ") + sourceLabel(sv.site) + "，正在加载目录";
  toastUntil_ = SDL_GetTicks64() + 2500;
}

void AppUI::beginLoadBook(int page, bool reset) {
  if (bookLoading_) return;
  if (book_.site.empty() || book_.id.empty()) {
    bookError_ = "缺少书籍信息";
    return;
  }
  bookLoading_ = true;
  bookError_.clear();
  std::string site = book_.site, id = book_.id;
  tasks_.post([this, site, id, page, reset]() {
    BookInfo chunk;
    int total = 0, pages = 1;
    std::string err;
    bool ok = backend_.detail(site, id, page, 500, chunk, &total, &pages, &err);
    tasks_.postMain([this, ok, chunk, total, pages, reset, err, page]() {
      bookLoading_ = false;
      if (!ok) {
        bookError_ = err.empty() ? "加载目录失败" : err;
        if (page == 1) toast_ = bookError_, toastUntil_ = SDL_GetTicks64() + 4000;
        if (page_ == Page::Reader && layout_.empty()) {
          chapterLoading_ = false;
          chapterError_ = bookError_;
        }
        return;
      }
      afterBookPage(chunk, total, pages, reset);
    });
  });
}

void AppUI::afterBookPage(const BookInfo& chunk, int total, int pages, bool reset) {
  if (reset) {
    book_.chapters.clear();
    chapterLoaded_ = 0;
    chapterNextPage_ = 1;
  }
  book_.totalChapters = total;
  chapterTotal_ = total;
  chapterPages_ = std::max(1, pages);
  if (book_.title.empty()) book_.title = chunk.title;
  if (book_.author.empty()) book_.author = chunk.author;
  if (book_.description.empty()) book_.description = chunk.description;
  if (book_.coverUrl.empty()) book_.coverUrl = chunk.coverUrl;
  for (const auto& c : chunk.chapters) {
    if (chapterLoaded_ >= chapterTotal_ && chapterTotal_ > 0) break;
    book_.chapters.push_back(c);
    ++chapterLoaded_;
  }
  bookLoaded_ = chapterLoaded_ >= chapterTotal_ && chapterTotal_ > 0;
  if (chapterLoaded_ < chapterTotal_ && chapterNextPage_ <= chapterPages_) {
    ++chapterNextPage_;
    // 在回调里继续拉，避免占用工作线程
    bookLoading_ = true;
    std::string site = book_.site, id = book_.id;
    int next = chapterNextPage_;
    tasks_.post([this, site, id, next]() {
      BookInfo more;
      int total2 = 0, pages2 = 1;
      std::string err;
      bool ok = backend_.detail(site, id, next, 500, more, &total2, &pages2, &err);
      tasks_.postMain([this, ok, more, total2, pages2, err]() {
        bookLoading_ = false;
        if (!ok) return;
        afterBookPage(more, total2, pages2, false);
      });
    });
  }

  if (chapterTotal_ == 0) bookLoaded_ = true;

  // 目录完整后落本地缓存：下次打开秒开，离线也能进详情
  if (bookLoaded_) saveCatalog();

  if (pendingChapter_ >= 0 && chapterLoaded_ > pendingChapter_) {
    int idx = pendingChapter_;
    int off = pendingOffset_;
    pendingChapter_ = -1;
    openReader(idx, off, false);
  }
}

void AppUI::applyCachedCatalog(const Catalog& cat) {
  book_.chapters = cat.chapters;
  if (book_.title.empty()) book_.title = cat.title;
  if (book_.author.empty()) book_.author = cat.author;
  chapterTotal_ = cat.total;
  chapterLoaded_ = static_cast<int>(cat.chapters.size());
  chapterNextPage_ = 1;
  chapterPages_ = 1;
  bookLoaded_ = chapterLoaded_ >= chapterTotal_ && chapterTotal_ > 0;
  if (chapterSel_ >= chapterLoaded_) chapterSel_ = std::max(0, chapterLoaded_ - 1);
  if (chapterScroll_ > chapterSel_) chapterScroll_ = std::max(0, chapterSel_ - 2);
  logInfo("catalog: cache hit %s/%s (%d chapters, saved %lld)", book_.site.c_str(),
          book_.id.c_str(), chapterLoaded_, cat.savedAt);
}

void AppUI::saveCatalog() {
  if (book_.site.empty() || book_.id.empty() || book_.chapters.empty()) return;
  Catalog cat;
  cat.site = book_.site;
  cat.bookId = book_.id;
  cat.title = book_.title;
  cat.author = book_.author;
  cat.total = chapterTotal_ > 0 ? chapterTotal_ : static_cast<int>(book_.chapters.size());
  cat.savedAt = static_cast<long long>(nowSeconds());
  cat.chapters = book_.chapters;
  if (catalogs_.save(cat))
    logInfo("catalog: saved %s/%s (%d chapters)", cat.site.c_str(), cat.bookId.c_str(),
            static_cast<int>(cat.chapters.size()));
}

// 本地目录先展示，后台只拉第一页确认章数与首章 id；对不上才整本重拉。
// 离线时 detail 失败直接保留缓存，不再弹“加载目录失败”。
void AppUI::validateCatalog() {
  if (book_.site.empty() || book_.id.empty() || bookLoading_) return;
  const std::string site = book_.site, id = book_.id;
  const int cachedTotal = chapterTotal_;
  const std::string firstId = book_.chapters.empty() ? std::string() : book_.chapters[0].id;
  tasks_.post([this, site, id, cachedTotal, firstId]() {
    BookInfo chunk;
    int total = 0, pages = 1;
    std::string err;
    const bool ok = backend_.detail(site, id, 1, 500, chunk, &total, &pages, &err);
    tasks_.postMain([this, ok, site, id, cachedTotal, firstId, chunk, total]() {
      if (book_.site != site || book_.id != id) return;
      if (!ok) {
        logInfo("catalog: source unavailable, keep local cache");
        return;
      }
      const bool sameTotal = total == cachedTotal;
      const bool sameFirst =
          firstId.empty() || chunk.chapters.empty() || chunk.chapters[0].id == firstId;
      if (sameTotal && sameFirst) {
        logInfo("catalog: cache fresh %s/%s (%d)", site.c_str(), id.c_str(), total);
        return;
      }
      logInfo("catalog: stale %s/%s (%d -> %d), reload", site.c_str(), id.c_str(), cachedTotal,
              total);
      beginLoadBook(1, true);
    });
  });
}

void AppUI::doSearch() {
  logInfo("doSearch enter query=[%s] searching=%d ready=%d", query_.c_str(), searching_ ? 1 : 0,
          backendReady_ ? 1 : 0);
  if (searching_) return;
  if (!backendReady_) {
    toast_ = backendStarting_ ? "内置书源还在启动…" : "书源未就绪";
    toastUntil_ = SDL_GetTicks64() + 2500;
    return;
  }
  std::string kw = trim(query_);
  if (kw.empty()) {
    toast_ = "请输入关键词";
    toastUntil_ = SDL_GetTicks64() + 2000;
    return;
  }
  std::vector<std::string> sites;
  searchSites(sites);
  searching_ = true;
  searchError_.clear();
  results_.clear();
  resultSel_ = 0;
  resultScroll_ = 0;
  std::string q = kw;
  tasks_.post([this, q, sites]() {
    std::vector<SearchItem> found;
    std::string err;
    bool ok = backend_.search(q, sites, found, &err);
    tasks_.postMain([this, ok, found, err]() {
      searching_ = false;
      if (!ok) {
        searchError_ = err.empty() ? "搜索失败" : err;
        toast_ = searchError_;
        toastUntil_ = SDL_GetTicks64() + 3500;
        return;
      }
      logInfo("search done results=%d", (int)found.size());
      results_ = found;
      resultSel_ = 0;
      resultScroll_ = 0;
      if (results_.empty()) {
        toast_ = "没有找到相关书籍";
        toastUntil_ = SDL_GetTicks64() + 2500;
      }
    });
  });
}

void AppUI::startDownload() {
  if (!backendReady_) {
    toast_ = "书源未就绪";
    toastUntil_ = SDL_GetTicks64() + 2000;
    return;
  }
  if (downloadPolling_ && downloadKey_ == book_.site + "::" + book_.id) {
    toast_ = "已在下载中";
    toastUntil_ = SDL_GetTicks64() + 1800;
    return;
  }
  std::string site = book_.site, id = book_.id, title = book_.title, cover = book_.coverUrl;
  downloadKey_ = site + "::" + id;
  downloadTaskId_.clear();
  download_ = DownloadInfo{};
  download_.status = "starting";
  downloadPolling_ = true;
  lastPollAt_ = 0;
  toast_ = "已开始下载全本";
  toastUntil_ = SDL_GetTicks64() + 2000;
  tasks_.post([this, site, id, title, cover]() {
    std::string tid, err;
    bool ok = backend_.createDownload(site, id, title, cover, tid, &err);
    tasks_.postMain([this, ok, tid, err]() {
      if (!ok) {
        downloadPolling_ = false;
        download_.status = "failed";
        download_.error = err;
        toast_ = err.empty() ? "创建下载任务失败" : err;
        toastUntil_ = SDL_GetTicks64() + 3500;
        return;
      }
      downloadTaskId_ = tid;
    });
  });
}

void AppUI::updateDownload() {
  if (!downloadPolling_) return;
  uint64_t now = SDL_GetTicks64();
  if (downloadTaskId_.empty() || now - lastPollAt_ < 700) return;
  lastPollAt_ = now;
  std::string tid = downloadTaskId_;
  tasks_.post([this, tid]() {
    DownloadInfo di;
    std::string err;
    bool ok = backend_.downloadStatus(tid, di, &err);
    tasks_.postMain([this, ok, di, err]() {
      if (!ok) return;
      download_ = di;
      if (di.finished()) {
        downloadPolling_ = false;
        if (di.status == "completed") {
          library_.markDownloaded(downloadKey_, true);
          toast_ = "下载完成";
          toastUntil_ = SDL_GetTicks64() + 2500;
        } else if (!di.error.empty()) {
          toast_ = "下载失败：" + di.error;
          toastUntil_ = SDL_GetTicks64() + 4000;
        }
      }
    });
  });
}

void AppUI::pollDownload() { updateDownload(); }

void AppUI::toggleShelf() {
  if (book_.site.empty() || book_.id.empty()) return;
  logInfo("shelf toggle: %s/%s in=%d", book_.site.c_str(), book_.id.c_str(),
          currentRecord() != nullptr);
  const std::string key = book_.site + "::" + book_.id;
  BookRecord* rec = currentRecord();
  if (rec) {
    library_.remove(key);
    pendingProgress_.erase(key);
    toast_ = "已移出书架";
  } else {
    BookRecord& r = library_.touch(book_, false);
    auto it = pendingProgress_.find(key);
    if (it != pendingProgress_.end()) {
      r.chapterIndex = it->second.first;
      r.charOffset = it->second.second;
    }
    r.totalChapters = chapterTotal_ > 0 ? chapterTotal_ : r.totalChapters;
    library_.updateProgress(r);
    toast_ = "已加入书架";
  }
  library_.save();  // 立即落盘，避免退出前被杀导致书架状态回滚
  toastUntil_ = SDL_GetTicks64() + 1800;
}

int AppUI::pendingChapterFor(const std::string& key, int fallback) const {
  auto it = pendingProgress_.find(key);
  return it == pendingProgress_.end() ? fallback : it->second.first;
}

int AppUI::pendingOffsetFor(const std::string& key, int fallback) const {
  auto it = pendingProgress_.find(key);
  return it == pendingProgress_.end() ? fallback : it->second.second;
}

void AppUI::saveProgress(bool force) {
  if (page_ != Page::Reader && !force) return;
  BookRecord* rec = currentRecord();
  int off = 0;
  if (!layout_.empty() && layout_.pageCount() > 0) {
    off = layout_.offsetOfPage(pageIndex_);
  }
  if (!rec) {
    // 只是试读、没加入书架：进度只留内存，退出即弃，不污染书架
    if (!book_.site.empty() && !book_.id.empty())
      pendingProgress_[book_.site + "::" + book_.id] = {chapterIndex_, off};
    return;
  }
  if (!force && rec->chapterIndex == chapterIndex_ && rec->charOffset == off) return;
  rec->chapterIndex = chapterIndex_;
  rec->charOffset = off;
  rec->totalChapters = chapterTotal_;
  rec->updatedAt = nowSeconds();
  rec->title = book_.title.empty() ? rec->title : book_.title;
  rec->author = book_.author.empty() ? rec->author : book_.author;
  library_.updateProgress(*rec);
  savedChapter_ = chapterIndex_;
  savedOffset_ = off;
  lastSaveAt_ = SDL_GetTicks64();
}

BookRecord* AppUI::currentRecord() {
  if (book_.site.empty() || book_.id.empty()) return nullptr;
  return library_.find(book_.site + "::" + book_.id);
}

void AppUI::applyBrightness(int raw, bool osd) {
  raw = clampInt(raw, 1, 255);  // 1 是夜里最低可见亮度，0 会黑屏
  cfg_.brightness = raw;
  std::string err;
  if (!fq::applyBrightnessRaw(raw, &err) && !err.empty()) {
    toast_ = err;
    toastUntil_ = SDL_GetTicks64() + 2500;
  }
  if (osd) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "亮度 %d/255", raw);
    osd_ = buf;
    osdUntil_ = SDL_GetTicks64() + 1800;
  }
  settings_.setDirty();
}

void AppUI::saveSettings() {
  settings_.save();
  settings_.clearDirty();
}

void AppUI::clearChapterCache() {
  // 章节缓存整体可删：逐个 unlink，不做目录递归
  for (auto& kv : chapterCache_) {
    std::string p = chapterDiskPath(kv.first);
    ::remove(p.c_str());
  }
  chapterCache_.clear();
  catalogs_.clearAll();
  toast_ = "章节缓存已清空";
  toastUntil_ = SDL_GetTicks64() + 2000;
}

std::string AppUI::batteryText() const {
  static BatteryInfo cached;
  static uint64_t at = 0;
  uint64_t now = SDL_GetTicks64();
  if (now - at > 5000 || at == 0) {
    cached = readBattery();
    at = now;
  }
  if (!cached.valid()) return "";
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%d%%%s", cached.percent, cached.charging ? " +" : "");
  return buf;
}

std::string AppUI::clockText() const { return fq::clockText(); }

int AppUI::searchSites(std::vector<std::string>& out) const {
  out.clear();
  if (cfg_.sources == 0) return 0;
  if (cfg_.sources == 2) {
    out = splitComma(cfg_.searchSites);
    if (!out.empty()) return static_cast<int>(out.size());
  }
  out = fastSourceKeys();
  return static_cast<int>(out.size());
}

bool AppUI::hit(const SDL_Rect& r) {
  if (!tap_.click) return false;
  if (tap_.x < r.x || tap_.x >= r.x + r.w || tap_.y < r.y || tap_.y >= r.y + r.h) return false;
  tap_.click = false;
  return true;
}

bool AppUI::hitPanel(int y0, int y1) {
  if (!tap_.click) return false;
  if (tap_.y < y0 || tap_.y >= y1) return false;
  tap_.click = false;
  return true;
}

int AppUI::clampInt(int v, int lo, int hi) const { return v < lo ? lo : (v > hi ? hi : v); }

int AppUI::visibleRows(int listTop, int listBottom, int rowH) const {
  return std::max(1, (listBottom - listTop) / rowH);
}

// ================================================================ 更新：书架
void AppUI::updateHome(InputState& in) {
  auto& items = library_.items();
  int n = static_cast<int>(items.size());
  uint64_t now = SDL_GetTicks64();

  if (in.pressed[static_cast<int>(Btn::Up)] || in.repeat[static_cast<int>(Btn::Up)]) {
    if (n > 0) homeSel_ = (homeSel_ + n - 1) % n;
    removeArmed_ = false;
  }
  if (in.pressed[static_cast<int>(Btn::Down)] || in.repeat[static_cast<int>(Btn::Down)]) {
    if (n > 0) homeSel_ = (homeSel_ + 1) % n;
    removeArmed_ = false;
  }
  if (homeSel_ < homeScroll_) homeScroll_ = homeSel_;
  if (homeSel_ >= homeScroll_ + 6) homeScroll_ = homeSel_ - 5;

  if (in.pressed[static_cast<int>(Btn::A)] && n > 0) {
    BookRecord rec = items[homeSel_];
    openRecord(rec, true);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::X)] && n > 0) {
    BookRecord rec = items[homeSel_];
    openRecord(rec, false);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Y)] || in.pressed[static_cast<int>(Btn::L1)]) {
    goSearch();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Start)] || in.pressed[static_cast<int>(Btn::R1)]) {
    settingsBack_ = Page::Home;
    page_ = Page::Settings;
    return;
  }
  if (in.pressed[static_cast<int>(Btn::B)]) {
    if (now - quitArmedAt_ < 2200) {
      quit_ = true;
    } else {
      quitArmedAt_ = now;
      toast_ = "再按 B 退出应用";
      toastUntil_ = now + 2000;
    }
  }

  if (n == 0) {
    SDL_Rect go = R(312, 1120, 400, 96);
    if (hit(go)) goSearch();
    return;
  }

  for (int i = 0; i < 6; ++i) {
    int idx = homeScroll_ + i;
    if (idx >= n) break;
    if (hit(R(24, 84 + i * 104, 976, 100))) {
      homeSel_ = idx;
      removeArmed_ = false;
      if (tap_.x > 660 && tap_.x < 990) {
        // 行右侧：目录/详情
        BookRecord rec = items[idx];
        openRecord(rec, false);
      } else {
        BookRecord rec = items[idx];
        openRecord(rec, true);
      }
      return;
    }
  }

  BookRecord& rec = items[homeSel_];
  if (hit(R(64, 1268, 300, 72))) {
    openRecord(rec, true);
    return;
  }
  if (hit(R(380, 1268, 200, 72))) {
    openRecord(rec, false);
    return;
  }
  if (hit(R(596, 1268, 200, 72))) {
    openRecord(rec, false);
    downloadKey_ = rec.key();
    // 详情页里按 X 也能下载；这里直接建任务
    book_ = BookInfo{};
    book_.site = rec.site;
    book_.id = rec.bookId;
    book_.title = rec.title;
    book_.author = rec.author;
    book_.coverUrl = rec.coverUrl;
    chapterTotal_ = rec.totalChapters;
    startDownload();
    return;
  }
  if (hit(R(812, 1268, 140, 72))) {
    if (removeArmed_ && now - removeArmedAt_ < 2500) {
      library_.remove(rec.key());
      removeArmed_ = false;
      if (homeSel_ >= static_cast<int>(library_.items().size()))
        homeSel_ = std::max(0, static_cast<int>(library_.items().size()) - 1);
      toast_ = "已从书架移除";
      toastUntil_ = now + 1800;
    } else {
      removeArmed_ = true;
      removeArmedAt_ = now;
      toast_ = "再点一次移除";
      toastUntil_ = now + 2200;
    }
    return;
  }
}

// ================================================================ 更新：搜索
void AppUI::updateSearch(InputState& in) {
  int n = static_cast<int>(results_.size());

  if (in.pressed[static_cast<int>(Btn::B)]) {
    if (kbFocus_) {
      kbFocus_ = false;
    } else {
      goHome();
    }
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Start)]) {
    doSearch();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Y)]) {
    chinese_ = !chinese_;
    pinyin_.clear();
    cands_.clear();
    toast_ = chinese_ ? "中文拼音输入" : "英文输入";
    toastUntil_ = SDL_GetTicks64() + 1500;
  }
  if (in.pressed[static_cast<int>(Btn::X)]) {
    query_.clear();
    pinyin_.clear();
    cands_.clear();
  }

  // 触摸：键盘
  if (tap_.click && tap_.y > 776) {
    for (int i = 0; i < static_cast<int>(cands_.size()) && i < 8; ++i) {
      if (hit(candRect(i))) {
        query_ += cands_[i];
        pinyin_.clear();
        cands_.clear();
        kbFocus_ = true;
        return;
      }
    }
    for (int row = 0; row < 3; ++row) {
      int count = kbKeyCount(row);
      for (int col = 0; col < count; ++col) {
        if (hit(kbKeyRect(row, col))) {
          char ch = kKbRows[row][col];
          if (chinese_) {
            pinyin_.push_back(ch);
            ime_.candidates(pinyin_, cands_, 8);
            candSel_ = 0;
          } else {
            query_.push_back(ch);
          }
          kbFocus_ = true;
          return;
        }
      }
    }
    if (hit(kbBackRect())) {
      if (!pinyin_.empty()) pinyin_.pop_back();
      else if (!query_.empty()) query_ = utf8Head(query_, utf8Length(query_) - 1);
      cands_.clear();
      return;
    }
    for (int i = 0; i < 4; ++i) {
      if (hit(kbBottomRect(i))) {
        if (i == 0) {
          chinese_ = !chinese_;
          pinyin_.clear();
          cands_.clear();
        } else if (i == 1) {
          if (!cands_.empty()) {
            query_ += cands_[0];
            pinyin_.clear();
            cands_.clear();
          } else {
            query_.push_back(' ');
          }
        } else if (i == 2) {
          query_.clear();
          pinyin_.clear();
          cands_.clear();
        } else {
          doSearch();
        }
        return;
      }
    }
  }

  if (kbFocus_) {
    int row = kbRow_, col = kbCol_;
    if (in.pressed[static_cast<int>(Btn::Up)] || in.repeat[static_cast<int>(Btn::Up)]) {
      if (row > 0) {
        --row;
        if (row == 2) col = std::min(col, 7);
        else if (row == 1) col = std::min(col, 8);
        else col = std::min(col, 9);
      }
    }
    if (in.pressed[static_cast<int>(Btn::Down)] || in.repeat[static_cast<int>(Btn::Down)]) {
      if (row < 3) {
        ++row;
        if (row == 3) col = std::min(col, 3);
        else if (row == 2) col = std::min(col, 7);
        else if (row == 1) col = std::min(col, 8);
      }
    }
    if (in.pressed[static_cast<int>(Btn::Left)] || in.repeat[static_cast<int>(Btn::Left)]) {
      if (col > 0) --col;
    }
    if (in.pressed[static_cast<int>(Btn::Right)] || in.repeat[static_cast<int>(Btn::Right)]) {
      int maxCol = row == 3 ? 3 : (row == 2 ? 7 : (row == 1 ? 8 : 9));
      if (col < maxCol) ++col;
    }
    kbRow_ = row;
    kbCol_ = col;
    if (in.pressed[static_cast<int>(Btn::A)]) {
      if (row < 3) {
        int count = kbKeyCount(row);
        if (col == 7 && row == 2) {
          if (!pinyin_.empty()) pinyin_.pop_back();
          else if (!query_.empty()) query_ = utf8Head(query_, utf8Length(query_) - 1);
          cands_.clear();
        } else if (col < count) {
          char ch = kKbRows[row][col];
          if (chinese_) {
            pinyin_.push_back(ch);
            ime_.candidates(pinyin_, cands_, 8);
            candSel_ = 0;
          } else {
            query_.push_back(ch);
          }
        }
      } else {
        if (col == 0) {
          chinese_ = !chinese_;
          pinyin_.clear();
          cands_.clear();
        } else if (col == 1) {
          query_.push_back(' ');
        } else if (col == 2) {
          query_.clear();
          pinyin_.clear();
          cands_.clear();
        } else {
          doSearch();
        }
      }
    }
    if (in.pressed[static_cast<int>(Btn::Select)]) kbFocus_ = false;
    return;
  }

  if (in.pressed[static_cast<int>(Btn::Up)] || in.repeat[static_cast<int>(Btn::Up)]) {
    if (n > 0) resultSel_ = (resultSel_ + n - 1) % n;
  }
  if (in.pressed[static_cast<int>(Btn::Down)] || in.repeat[static_cast<int>(Btn::Down)]) {
    if (n > 0) resultSel_ = (resultSel_ + 1) % n;
  }
  if (resultSel_ < resultScroll_) resultScroll_ = resultSel_;
  if (resultSel_ >= resultScroll_ + 5) resultScroll_ = resultSel_ - 4;
  if (in.pressed[static_cast<int>(Btn::A)] && n > 0) {
    openDetail(results_[resultSel_]);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Select)]) {
    kbFocus_ = true;
    return;
  }

  // 触摸：结果行
  for (int i = 0; i < 5; ++i) {
    int idx = resultScroll_ + i;
    if (idx >= n) break;
    if (hit(R(24, 196 + i * 104, 976, 100))) {
      resultSel_ = idx;
      openDetail(results_[idx]);
      return;
    }
  }

  // 触摸：输入框 → 聚焦键盘
  if (hit(R(32, 84, 960, 64))) {
    kbFocus_ = true;
  }
}

// ================================================================ 更新：详情
void AppUI::updateDetail(InputState& in) {
  if (sourcePicker_) {
    if (in.pressed[static_cast<int>(Btn::B)]) {
      sourcePicker_ = false;
      return;
    }
    if (in.pressed[static_cast<int>(Btn::Up)]) sourceSel_ = std::max(0, sourceSel_ - 1);
    if (in.pressed[static_cast<int>(Btn::Down)])
      sourceSel_ = std::min(static_cast<int>(detailSources_.size()) - 1, sourceSel_ + 1);
    if (in.pressed[static_cast<int>(Btn::A)]) {
      int pick = sourceSel_;
      sourcePicker_ = false;
      switchSource(pick);
      return;
    }
    if (tap_.click) {
      const int rowsY = 860, rowH = 104;
      int n = static_cast<int>(detailSources_.size());
      if (tap_.y >= rowsY && tap_.y < rowsY + rowH * std::min(n, 5)) {
        int pick = (tap_.y - rowsY) / rowH;
        sourcePicker_ = false;
        switchSource(pick);
        return;
      }
      if (tap_.y >= 1440 && tap_.y < 1504) {
        sourcePicker_ = false;
        return;
      }
    }
    return;
  }
  if (in.pressed[static_cast<int>(Btn::B)]) {
    if (detailFromReader_) {
      detailFromReader_ = false;
      page_ = Page::Reader;
    } else {
      goHome();
    }
    return;
  }
  if (in.pressed[static_cast<int>(Btn::A)] && chapterLoaded_ > 0) {
    openReader(chapterSel_, 0, false);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Select)] && detailSources_.size() > 1) {
    sourcePicker_ = true;
    sourceSel_ = detailSourceIdx_;
    for (const auto& sv : detailSources_) fetchSourceStat(sv);
    logInfo("detail: source picker open n=%d", static_cast<int>(detailSources_.size()));
    return;
  }
  if (in.pressed[static_cast<int>(Btn::X)]) {
    startDownload();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Y)]) {
    toggleShelf();
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Up)] || in.repeat[static_cast<int>(Btn::Up)]) {
    if (chapterSel_ > 0) --chapterSel_;
    detailChapterSel_ = -1;
  }
  if (in.pressed[static_cast<int>(Btn::Down)] || in.repeat[static_cast<int>(Btn::Down)]) {
    if (chapterSel_ + 1 < chapterLoaded_) ++chapterSel_;
    detailChapterSel_ = -1;
  }
  if (in.pressed[static_cast<int>(Btn::L1)]) chapterSel_ = std::max(0, chapterSel_ - 10);
  if (in.pressed[static_cast<int>(Btn::R1)]) chapterSel_ = std::min(chapterLoaded_ - 1, chapterSel_ + 10);
  if (chapterSel_ < chapterScroll_) chapterScroll_ = chapterSel_;
  if (chapterSel_ >= chapterScroll_ + 8) chapterScroll_ = chapterSel_ - 7;

  if (hit(R(32, 788, 182, 72))) {
    openReader(0, 0, false);
    return;
  }
  if (hit(R(226, 788, 182, 72))) {
    BookRecord* rec = currentRecord();
    std::string key = book_.site + "::" + book_.id;
    openReader(rec ? rec->chapterIndex : pendingChapterFor(key, 0),
               rec ? rec->charOffset : pendingOffsetFor(key, 0), false);
    return;
  }
  if (hit(R(420, 788, 182, 72))) {
    startDownload();
    return;
  }
  if (detailSources_.size() > 1 && hit(R(614, 788, 182, 72))) {
    sourcePicker_ = true;
    sourceSel_ = detailSourceIdx_;
    for (const auto& sv : detailSources_) fetchSourceStat(sv);
    return;
  }
  if (hit(R(808, 788, 182, 72))) {
    toggleShelf();
    return;
  }

  // 目录：拖动滚动 + 点击打开
  const int listTop = 916, rowH = 66, shown = 8;
  if (tap_.click && tap_.y >= listTop && tap_.y < 1490) {
    int row = (tap_.y - listTop) / rowH;
    int idx = chapterScroll_ + row;
    if (idx >= 0 && idx < chapterLoaded_) {
      chapterSel_ = idx;
      openReader(idx, 0, false);
      return;
    }
  }
  if (tap_.down && tap_.y >= listTop && tap_.y < 1490) {
    if (dragLastY_ < 0) dragLastY_ = tap_.y;
    int delta = tap_.y - dragLastY_;
    if (std::abs(delta) >= rowH) {
      int step = delta / rowH;
      chapterScroll_ = clampInt(chapterScroll_ - step, 0, std::max(0, chapterLoaded_ - shown));
      chapterSel_ = clampInt(chapterScroll_ + shown / 2, 0, std::max(0, chapterLoaded_ - 1));
      dragLastY_ = tap_.y;
    }
  } else if (!tap_.down) {
    dragLastY_ = -1;
  }
}

void AppUI::renderSourcePicker() {
  cv_.rect(R(0, kPanel, kW, kPanel), theme::BG);
  cv_.text("选择书源", 40, 796, theme::TEXT, 30);
  cv_.textRight(std::string("当前：") + sourceLabel(book_.site), 984, 802, theme::TEXT_DIM, 20);
  const int rowsY = 860, rowH = 104;
  int n = static_cast<int>(detailSources_.size());
  for (int i = 0; i < n && i < 5; ++i) {
    SDL_Rect row = R(32, rowsY + i * rowH, 960, rowH - 10);
    bool cur = i == detailSourceIdx_;
    bool sel = i == sourceSel_;
    cv_.roundRect(row, 14, sel ? theme::SURFACE2 : theme::SURFACE);
    if (sel) cv_.roundRectOutline(row, 14, 2, theme::ACCENT);
    cv_.text(sourceLabel(detailSources_[i].site), 56, row.y + 14, cur ? theme::ACCENT : theme::TEXT, 28);
    std::string key = detailSources_[i].site + "::" + detailSources_[i].bookId;
    auto sit = sourceStats_.find(key);
    int chapters = sit == sourceStats_.end() ? -1 : sit->second.total;
    std::string latest = sit == sourceStats_.end() ? detailSources_[i].latest : sit->second.latest;
    int totalCh = chapters;
    int readable = sit == sourceStats_.end() ? -1 : sit->second.readable;
    std::string chTxt;
    if (totalCh >= 0) {
      if (readable >= 0 && readable >= totalCh) chTxt = "全部可读 " + std::to_string(totalCh) + " 章";
      else if (readable >= 0) chTxt = "可读 " + std::to_string(readable) + " / " + std::to_string(totalCh) + " 章";
      else chTxt = "共 " + std::to_string(totalCh) + " 章";
    } else if (totalCh == -2) {
      chTxt = "统计中…";
    } else {
      chTxt = "章节数未知";
    }
    cv_.textRight(chTxt, cur ? 830 : 950, row.y + 22,
                  totalCh >= 0 && readable >= 0 && readable >= totalCh ? theme::OK : theme::TEXT_DIM, 21);
    if (!latest.empty())
      cv_.textEllipsis("最新：" + latest, 56, row.y + 58, 740, theme::TEXT_FAINT, 18);
    if (cur) cv_.textRight("当前", 950, row.y + 22, theme::ACCENT, 20);
  }
  cv_.text("选源后重新加载该源目录；不同源章节完整度可能不同", 40, 1340, theme::TEXT_FAINT, 18);
  drawButton(R(32, 1396, 220, 64), "取消", false);
  renderHintBar({"上下选择", "A 切换", "B 取消"});
}

// ================================================================ 更新：设置
void AppUI::updateSettings(InputState& in) {
  const int kCount = 12;
  if (in.pressed[static_cast<int>(Btn::B)]) {
    page_ = settingsBack_;
    saveSettings();
    if (page_ == Page::Reader) rebuildLayout(true);
    return;
  }
  if (in.pressed[static_cast<int>(Btn::Up)] || in.repeat[static_cast<int>(Btn::Up)]) {
    settingsSel_ = (settingsSel_ + kCount - 1) % kCount;
  }
  if (in.pressed[static_cast<int>(Btn::Down)] || in.repeat[static_cast<int>(Btn::Down)]) {
    settingsSel_ = (settingsSel_ + 1) % kCount;
  }

  auto adjust = [this](int dir) {
    switch (settingsSel_) {
      case 0:
        applyBrightness(cfg_.brightness + dir, true);
        break;
      case 1:
        cfg_.fontSize = clampInt(cfg_.fontSize + dir * 2, 24, 44);
        settings_.setDirty();
        break;
      case 2:
        cfg_.lineRatio = clampInt(cfg_.lineRatio + dir * 5, 130, 200);
        settings_.setDirty();
        break;
      case 3:
        cfg_.theme = (cfg_.theme + (dir > 0 ? 1 : 4)) % 5;
        settings_.setDirty();
        break;
      case 4:
        cfg_.turn = -cfg_.turn;
        settings_.setDirty();
        break;
      case 5:
        cfg_.tapZones = !cfg_.tapZones;
        settings_.setDirty();
        break;
      case 6:
        cfg_.paragraphGap = cfg_.paragraphGap ? 0 : 1;
        settings_.setDirty();
        break;
      case 7:
        cfg_.sources = (cfg_.sources + (dir > 0 ? 1 : 2)) % 3;
        settings_.setDirty();
        break;
      case 8:
        cfg_.keepAwake = !cfg_.keepAwake;
        if (cfg_.keepAwake) SDL_DisableScreenSaver();
        else SDL_EnableScreenSaver();
        settings_.setDirty();
        break;
      case 9:
        if (dir > 0) {
          if (restoreBrightness()) {
            toast_ = "已恢复系统亮度";
          } else {
            toast_ = "恢复失败";
          }
          toastUntil_ = SDL_GetTicks64() + 2200;
        }
        break;
      case 10:
        if (dir > 0) clearChapterCache();
        break;
      case 11:
        if (dir > 0) {
          toast_ = "正在重启书源…";
          toastUntil_ = SDL_GetTicks64() + 2000;
          backend_.stop();
          backendReady_ = false;
          backendStarting_ = true;
          tasks_.post([this]() {
            std::string err;
            bool ok = backend_.start(paths_);
            if (!ok) err = backend_.lastError();
            tasks_.postMain([this, ok, err]() {
              backendStarting_ = false;
              backendReady_ = ok;
              backendError_ = err;
              toast_ = ok ? "书源已重启" : (err.empty() ? "重启失败" : err);
              toastUntil_ = SDL_GetTicks64() + 3000;
            });
          });
        }
        break;
      default:
        break;
    }
  };

  if (in.pressed[static_cast<int>(Btn::Left)]) adjust(-1);
  if (in.pressed[static_cast<int>(Btn::Right)]) adjust(1);
  if (in.pressed[static_cast<int>(Btn::A)]) adjust(1);
  // 亮度/字号/行距：按住 0.38s 后每 70ms 连发一格（255 档才调得动）
  if (settingsSel_ <= 2) {
    const int dir = in.down[static_cast<int>(Btn::Left)]
                        ? -1
                        : (in.down[static_cast<int>(Btn::Right)] ? 1 : 0);
    const uint64_t now = SDL_GetTicks64();
    if (dir == 0) {
      adjustHoldAt_ = 0;
      adjustHoldDir_ = 0;
    } else if (dir != adjustHoldDir_) {
      adjustHoldDir_ = dir;
      adjustHoldAt_ = now;
    } else if (now - adjustHoldAt_ >= 380) {
      adjust(dir);
      adjustHoldAt_ = now - 310;
    }
  }

  // 触摸：整行点击或行内 +/- 区域
  for (int i = 0; i < kCount; ++i) {
    SDL_Rect row = R(32, 776 + i * 60, 960, 58);
    if (hit(row)) {
      settingsSel_ = i;
      if (i == 0) {
        // 亮度整行：右侧 +10、左侧 -10、中间 +1，细调用手柄
        if (tap_.x > 820) adjust(10);
        else if (tap_.x > 700) adjust(-10);
        else adjust(1);
      } else {
        if (tap_.x > 820) adjust(1);
        else if (tap_.x > 700) adjust(-1);
        else adjust(1);
      }
      return;
    }
  }
}

// ================================================================ 渲染
void AppUI::render() {
  if (page_ == Page::Home && backendStarting_ && library_.items().empty()) {
    renderStartup();
  } else {
    switch (page_) {
      case Page::Home:
        renderHome();
        break;
      case Page::Search:
        renderSearch();
        break;
      case Page::Detail:
        renderDetail();
        break;
      case Page::Reader:
        renderReader();
        break;
      case Page::Settings:
        renderSettings();
        break;
    }
  }
  renderCommon();
}

void AppUI::renderStartup() {
  cv_.fill(theme::BG);
  int cx = kW / 2;
  cv_.roundRect(R(cx - 90, 220, 180, 180), 40, theme::SURFACE2);
  cv_.textCenter("书", cx, 258, theme::ACCENT, 96);
  cv_.textCenter("多源小说阅览器", cx, 448, theme::TEXT, 40);
  cv_.textCenter("go-novel-dl · RG SD Plus", cx, 506, theme::TEXT_DIM, 22);

  cv_.textCenter("正在启动内置书源", cx, 900, theme::TEXT, 30);
  int dots = static_cast<int>((SDL_GetTicks64() - startMs_) / 350) % 4;
  std::string d;
  for (int i = 0; i < dots; ++i) d += "·";
  cv_.textCenter(d, cx, 956, theme::ACCENT, 40);
  if (!backendError_.empty()) {
    cv_.textCenter(backendError_, cx, 1060, theme::ERR, 22);
    cv_.textCenter("按 B 退出，检查安装包内的 novel-dl", cx, 1108, theme::TEXT_DIM, 20);
  }
  cv_.textCenter("首次启动会初始化书源数据库，请稍候", cx, 1240, theme::TEXT_FAINT, 20);
}

void AppUI::renderCommon() {
  renderToast();
  renderOsd();
}

void AppUI::renderTopBar(const std::string& title, const std::string& right) {
  cv_.rect(R(0, 0, kW, kTopBar), theme::BG);
  cv_.text(title, 32, 14, theme::TEXT, 32);
  if (!right.empty()) {
    int x = 32 + cv_.measure(title, 32) + 18;
    cv_.textEllipsis(right, x, 22, 380, theme::TEXT_DIM, 20);
  }
  std::string bat = batteryText();
  int bx = kW - 30;
  if (!bat.empty()) {
    cv_.textRight(bat, bx, 20, theme::TEXT_DIM, 20);
    bx -= cv_.measure(bat, 20) + 18;
  }
  cv_.textRight(clockText(), bx, 20, theme::TEXT_DIM, 20);
  cv_.hline(0, kW, 63, theme::LINE);
}

void AppUI::renderHintBar(const std::vector<std::string>& hints) {
  cv_.rect(R(0, 1492, kW, 44), theme::SURFACE);
  if (hints.empty()) return;
  std::string line;
  for (size_t i = 0; i < hints.size(); ++i) {
    if (i) line += "   ·   ";
    line += hints[i];
  }
  cv_.textEllipsis(line, 32, 1502, kW - 64, theme::TEXT_DIM, 18);
}

void AppUI::renderToast() {
  if (toast_.empty()) return;
  int w = std::min(kW - 120, cv_.measure(toast_, 22) + 56);
  SDL_Rect r = R((kW - w) / 2, 648, w, 52);
  cv_.roundRect(r, 16, theme::SURFACE3);
  int tw = cv_.measure(toast_, 22);
  cv_.text(toast_, r.x + (r.w - tw) / 2, r.y + 12, theme::TEXT, 22);
}

void AppUI::renderOsd() {
  if (osd_.empty()) return;
  int w = cv_.measure(osd_, 24) + 56;
  SDL_Rect r = R((kW - w) / 2, 700, w, 48);
  cv_.roundRect(r, 14, theme::ACCENT);
  int tw = cv_.measure(osd_, 24);
  cv_.text(osd_, r.x + (r.w - tw) / 2, r.y + 10, SDL_Color{0x1A, 0x12, 0x06, 255}, 24);
}

void AppUI::drawButton(const SDL_Rect& r, const std::string& label, bool primary, bool enabled) {
  SDL_Color bg = primary ? theme::ACCENT : theme::SURFACE2;
  SDL_Color fg = primary ? SDL_Color{0x1A, 0x12, 0x06, 255} : theme::TEXT;
  if (!enabled) {
    bg = theme::SURFACE;
    fg = theme::TEXT_FAINT;
  }
  cv_.roundRect(r, 14, bg);
  int tw = cv_.measure(label, 24);
  cv_.text(label, r.x + (r.w - tw) / 2, r.y + (r.h - 30) / 2, fg, 24);
}

void AppUI::drawProgress(const SDL_Rect& r, int pct, SDL_Color fg) {
  cv_.roundRect(r, r.h / 2, theme::SURFACE3);
  if (pct > 0) {
    int w = std::max(r.h, r.w * clampInt(pct, 0, 100) / 100);
    cv_.roundRect(R(r.x, r.y, w, r.h), r.h / 2, fg);
  }
}

void AppUI::drawHint(const std::string& text, int x, int y, int size, SDL_Color c) {
  cv_.text(text, x, y, c, size);
}

// ---------------------------------------------------------------- 书架
void AppUI::renderHome() {
  cv_.fill(theme::BG);
  auto& items = library_.items();
  int n = static_cast<int>(items.size());
  char count[32];
  std::snprintf(count, sizeof(count), "%d 本", n);
  renderTopBar("书架", count);

  if (n == 0) {
    int cx = kW / 2;
    cv_.roundRect(R(cx - 70, 220, 140, 140), 34, theme::SURFACE2);
    cv_.textCenter("空", cx, 250, theme::TEXT_FAINT, 72);
    cv_.textCenter("书架还是空的", cx, 408, theme::TEXT, 32);
    cv_.textCenter("按 Y 或点下方按钮，搜索你想看的小说", cx, 462, theme::TEXT_DIM, 22);
    drawButton(R(312, 1120, 400, 96), "搜索小说", true);
    renderHintBar({"Y 搜索", "B 退出"});
    return;
  }

  for (int i = 0; i < 6; ++i) {
    int idx = homeScroll_ + i;
    if (idx >= n) break;
    const BookRecord& b = items[idx];
    SDL_Rect row = R(24, 84 + i * 104, 976, 100);
    bool sel = idx == homeSel_;
    cv_.roundRect(row, 16, sel ? theme::SURFACE2 : theme::SURFACE);
    if (sel) cv_.roundRect(R(row.x, row.y + 16, 5, row.h - 32), 3, theme::ACCENT);

    cv_.textEllipsis(b.title.empty() ? "未命名" : b.title, 52, row.y + 16, 600, theme::TEXT, 30);
    int pct = b.totalChapters > 0 ? (b.chapterIndex + 1) * 100 / b.totalChapters : 0;
    char meta[160];
    std::snprintf(meta, sizeof(meta), "%s · %s · 第 %d 章", b.author.empty() ? "佚名" : b.author.c_str(),
                  sourceLabel(b.site), b.chapterIndex + 1);
    cv_.textEllipsis(meta, 52, row.y + 62, 620, theme::TEXT_DIM, 20);

    char pctBuf[16];
    std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
    cv_.textRight(pctBuf, 962, row.y + 22, sel ? theme::ACCENT : theme::TEXT_DIM, 24);
    drawProgress(R(820, row.y + 66, 146, 8), pct, sel ? theme::ACCENT : theme::TEXT_FAINT);
    if (b.downloaded) {
      cv_.roundRect(R(700, row.y + 60, 60, 26), 8, theme::ACCENT_SOFT);
      cv_.text("离线", 710, row.y + 63, theme::ACCENT, 17);
    }
  }

  // 下屏：选中书详情
  const BookRecord& b = items[homeSel_];
  SDL_Rect card = R(32, 792, 960, 688);
  cv_.roundRect(card, 22, theme::SURFACE);
  cv_.textEllipsis(b.title.empty() ? "未命名" : b.title, 64, 832, 700, theme::TEXT, 38);
  char meta[200];
  std::snprintf(meta, sizeof(meta), "%s · %s · 共 %d 章", b.author.empty() ? "佚名" : b.author.c_str(),
                sourceLabel(b.site), b.totalChapters);
  cv_.textEllipsis(meta, 64, 892, 700, theme::TEXT_DIM, 22);
  if (!b.description.empty()) {
    cv_.paragraph(b.description, 64, 938, 860, 34, theme::TEXT_DIM, 23, 4);
  }
  int pct = b.totalChapters > 0 ? (b.chapterIndex + 1) * 100 / b.totalChapters : 0;
  char prog[80];
  std::snprintf(prog, sizeof(prog), "读至第 %d 章 · %d%%", b.chapterIndex + 1, pct);
  cv_.text(prog, 64, 1116, theme::TEXT, 22);
  drawProgress(R(64, 1160, 896, 10), pct, theme::ACCENT);

  drawButton(R(64, 1268, 300, 72), "继续阅读", true);
  drawButton(R(380, 1268, 200, 72), "目录", false);
  bool dl = !downloadTaskId_.empty() && downloadPolling_ && downloadKey_ == b.key();
  drawButton(R(596, 1268, 200, 72), dl ? "下载中…" : "下载全本", false);
  drawButton(R(812, 1268, 140, 72), "移除", false);

  if (dl) {
    char d[80];
    std::snprintf(d, sizeof(d), "%d%%  %s", download_.percent(), download_.current.c_str());
    cv_.textEllipsis(d, 64, 1380, 880, theme::TEXT_DIM, 20);
  }
  renderHintBar({"A 阅读", "X 详情", "Y 搜索", "Start 设置", "B 退出"});
}

// ---------------------------------------------------------------- 搜索
void AppUI::renderSearch() {
  cv_.fill(theme::BG);
  renderTopBar("搜索", backendReady_ ? "" : (backendStarting_ ? "书源启动中" : "书源未就绪"));

  SDL_Rect box = R(32, 84, 960, 64);
  cv_.roundRect(box, 16, theme::SURFACE);
  if (query_.empty()) {
    cv_.text("输入书名 / 作者", 52, 100, theme::TEXT_FAINT, 26);
  } else {
    cv_.textEllipsis(query_, 52, 100, 700, theme::TEXT, 28);
  }
  bool cursorOn = kbFocus_ && (SDL_GetTicks64() / 500) % 2 == 0;
  if (cursorOn) {
    int x = 52 + cv_.measure(query_, 28);
    cv_.rect(R(std::min(x, 950), 100, 2, 32), theme::ACCENT);
  }
  if (!pinyin_.empty()) {
    cv_.textRight("拼音 " + pinyin_, 972, 102, theme::ACCENT, 24);
  }

  int n = static_cast<int>(results_.size());
  std::string status;
  SDL_Color statusColor = theme::TEXT_DIM;
  if (searching_) {
    status = "正在多源搜索…";
    statusColor = theme::ACCENT;
  } else if (!searchError_.empty()) {
    status = searchError_;
    statusColor = theme::ERR;
  } else if (!results_.empty()) {
    status = "找到 " + std::to_string(n) + " 本";
  } else if (!trim(query_).empty()) {
    status = "按 Start 开始搜索";
  } else {
    status = "支持 20+ 书源，点键盘输入";
  }
  cv_.textEllipsis(status, 36, 160, 900, statusColor, 21);

  if (n == 0) {
    int cx = kW / 2;
    cv_.textCenter(searching_ ? "搜索中…" : "没有结果", cx, 380, theme::TEXT_FAINT, 28);
    if (!searching_) cv_.textCenter("换个关键词或切换搜索源试试", cx, 432, theme::TEXT_FAINT, 20);
  }

  for (int i = 0; i < 5; ++i) {
    int idx = resultScroll_ + i;
    if (idx >= n) break;
    const SearchItem& it = results_[idx];
    SDL_Rect row = R(24, 196 + i * 104, 976, 100);
    bool sel = idx == resultSel_;
    cv_.roundRect(row, 16, sel ? theme::SURFACE2 : theme::SURFACE);
    if (sel) cv_.roundRect(R(row.x, row.y + 16, 5, row.h - 32), 3, theme::ACCENT);
    cv_.textEllipsis(it.title, 52, row.y + 14, 620, theme::TEXT, 28);
    char meta[260];
    std::string srcs;
    for (size_t si = 0; si < it.sources.size(); ++si) {
      if (si >= 3) { srcs += "/…"; break; }
      if (si) srcs += "/";
      srcs += sourceLabel(it.sources[si].site);
    }
    if (srcs.empty()) srcs = sourceLabel(it.site);
    std::snprintf(meta, sizeof(meta), "%s · %s%s", it.author.empty() ? "佚名" : it.author.c_str(),
                  srcs.c_str(), it.sourceCount > 1 ? " · 多源" : "");
    cv_.textEllipsis(meta, 52, row.y + 58, 700, theme::TEXT_DIM, 20);
    if (!it.description.empty()) {
      cv_.textEllipsis(it.description, 700, row.y + 18, 270, theme::TEXT_FAINT, 18);
    }
    cv_.roundRect(R(902, row.y + 62, 70, 26), 8, theme::ACCENT_SOFT);
    cv_.text(sourceLabel(it.site), 912, row.y + 65, theme::ACCENT, 17);
  }

  // 下屏：候选 + 键盘
  if (!cands_.empty()) {
    for (int i = 0; i < static_cast<int>(cands_.size()) && i < 8; ++i) {
      SDL_Rect r = candRect(i);
      cv_.roundRect(r, 12, i == candSel_ ? theme::ACCENT : theme::SURFACE2);
      cv_.textCenter(cands_[i], r.x + r.w / 2, r.y + 10,
                     i == candSel_ ? SDL_Color{0x1A, 0x12, 0x06, 255} : theme::TEXT, 26);
    }
  } else {
    cv_.text("拼音输入后，候选字显示在这里", 40, 800, theme::TEXT_FAINT, 20);
  }

  for (int row = 0; row < 3; ++row) {
    int count = kbKeyCount(row);
    for (int col = 0; col < count; ++col) {
      SDL_Rect r = kbKeyRect(row, col);
      bool focus = kbFocus_ && kbRow_ == row && kbCol_ == col;
      cv_.roundRect(r, 12, focus ? theme::SURFACE3 : theme::SURFACE2);
      if (focus) cv_.roundRectOutline(r, 12, 2, theme::ACCENT);
      cv_.textCenter(std::string(1, kKbRows[row][col]), r.x + r.w / 2, r.y + 20, theme::TEXT, 30);
    }
  }
  SDL_Rect back = kbBackRect();
  bool backFocus = kbFocus_ && kbRow_ == 2 && kbCol_ == 7;
  cv_.roundRect(back, 12, backFocus ? theme::SURFACE3 : theme::SURFACE2);
  cv_.textCenter("退格", back.x + back.w / 2, back.y + 21, theme::TEXT, 24);

  const char* bottom[4] = {chinese_ ? "中" : "英", "空格", "清空", "搜索"};
  for (int i = 0; i < 4; ++i) {
    SDL_Rect r = kbBottomRect(i);
    bool focus = kbFocus_ && kbRow_ == 3 && kbCol_ == i;
    bool primary = i == 3;
    cv_.roundRect(r, 12, primary ? theme::ACCENT : (focus ? theme::SURFACE3 : theme::SURFACE2));
    if (focus && !primary) cv_.roundRectOutline(r, 12, 2, theme::ACCENT);
    cv_.textCenter(bottom[i], r.x + r.w / 2, r.y + 20,
                   primary ? SDL_Color{0x1A, 0x12, 0x06, 255} : theme::TEXT, 26);
  }

  cv_.text("点候选上屏 · 空格选第一个 · 搜索源：" , 40, 1210, theme::TEXT_FAINT, 19);
  const char* srcTxt = cfg_.sources == 0 ? "全部书源" : (cfg_.sources == 1 ? "快速书源" : "自定义");
  cv_.text(srcTxt, 40 + cv_.measure("点候选上屏 · 空格选第一个 · 搜索源：", 19), 1210,
           theme::TEXT_DIM, 19);
  cv_.text(backendReady_ ? "书源已就绪" : backendStatus_, 40, 1246,
           backendReady_ ? theme::OK : theme::WARN, 19);

  renderHintBar({"触摸键盘输入", "A 输入", "Start 搜索", "Select 键盘/列表", "B 返回"});
}

// ---------------------------------------------------------------- 详情
void AppUI::renderDetail() {
  cv_.fill(theme::BG);
  renderTopBar("书籍详情", book_.site.empty() ? "" : sourceLabel(book_.site));

  cv_.textEllipsis(book_.title.empty() ? "加载中…" : book_.title, 40, 96, 900, theme::TEXT, 38);
  char meta[240];
  std::snprintf(meta, sizeof(meta), "%s · %s · 共 %d 章", book_.author.empty() ? "佚名" : book_.author.c_str(),
                sourceLabel(book_.site), chapterTotal_);
  cv_.textEllipsis(meta, 40, 158, 900, theme::TEXT_DIM, 22);

  if (!book_.description.empty()) {
    cv_.paragraph(book_.description, 40, 208, 900, 34, theme::TEXT_DIM, 23, 6);
  } else if (bookLoading_) {
    cv_.text("正在加载书籍信息…", 40, 208, theme::TEXT_FAINT, 22);
  }
  if (!bookError_.empty()) {
    cv_.textEllipsis(bookError_, 40, 520, 900, theme::ERR, 21);
  }

  char stat[200];
  std::snprintf(stat, sizeof(stat), "目录 %d / %d 章%s", chapterLoaded_, chapterTotal_,
                bookLoading_ ? " · 正在加载…" : (bookLoaded_ ? " · 已全部加载" : ""));
  cv_.text(stat, 40, 592, theme::TEXT_DIM, 20);
  drawProgress(R(40, 632, 900, 8), chapterTotal_ > 0 ? chapterLoaded_ * 100 / chapterTotal_ : 0,
               theme::ACCENT);

  bool inShelf = currentRecord() != nullptr;
  bool dl = downloadPolling_ && downloadKey_ == book_.site + "::" + book_.id;
  drawButton(R(32, 788, 182, 72), "开始阅读", true);
  drawButton(R(226, 788, 182, 72), "继续阅读", false);
  drawButton(R(420, 788, 182, 72), dl ? "下载中…" : "下载全本", false);
  if (detailSources_.size() > 1)
    drawButton(R(614, 788, 182, 72), "换源 " + std::to_string(detailSources_.size()), false);
  else
    drawButton(R(614, 788, 182, 72), "单源", false);
  drawButton(R(808, 788, 182, 72), inShelf ? "移出书架" : "加入书架", false);

  cv_.text("目录", 40, 880, theme::TEXT, 26);
  cv_.textRight(std::to_string(chapterSel_ + 1) + " / " + std::to_string(chapterTotal_), 984, 884,
                theme::TEXT_DIM, 20);

  const int listTop = 916, rowH = 66, shown = 8;
  for (int i = 0; i < shown; ++i) {
    int idx = chapterScroll_ + i;
    if (idx >= chapterLoaded_) break;
    const ChapterItem& c = book_.chapters[idx];
    SDL_Rect row = R(24, listTop + i * rowH, 976, rowH - 4);
    bool sel = idx == chapterSel_;
    bool cur = idx == detailChapterSel_;
    cv_.roundRect(row, 12, sel ? theme::SURFACE2 : theme::SURFACE);
    if (sel) cv_.roundRect(R(row.x, row.y + 10, 4, row.h - 20), 2, theme::ACCENT);
    char num[16];
    std::snprintf(num, sizeof(num), "%d", idx + 1);
    cv_.textRight(num, 88, row.y + 18, sel ? theme::ACCENT : theme::TEXT_FAINT, 20);
    cv_.textEllipsis(c.title.empty() ? "未命名章节" : c.title, 108, row.y + 14, 700,
                     cur ? theme::ACCENT : (sel ? theme::TEXT : theme::TEXT_DIM), 25);
    if (c.locked) {
      cv_.textRight("限", 960, row.y + 18, theme::WARN, 20);
    } else if (idx < chapterLoaded_ - 1 || bookLoaded_) {
      cv_.circle(930, row.y + 30, 4, theme::TEXT_FAINT);
    }
  }
  if (chapterLoaded_ == 0 && !bookLoading_) {
    cv_.text("目录为空：源站可能暂时不可用", 40, 940, theme::TEXT_FAINT, 21);
  }
  if (downloadPolling_ && dl) {
    char d[120];
    std::snprintf(d, sizeof(d), "%d%% · %s", download_.percent(), download_.current.c_str());
    cv_.textEllipsis(d, 40, 1460, 900, theme::TEXT_DIM, 19);
  }
  renderHintBar({"A 阅读", "X 下载", "Y 书架", "B 返回", "L1/R1 跳 10 章"});
  if (sourcePicker_) renderSourcePicker();
}

// ---------------------------------------------------------------- 设置
void AppUI::renderSettings() {
  const ReaderTheme& rt = readerTheme(cfg_.theme);
  cv_.fill(rt.bg);

  cv_.text("阅读预览", 40, 28, rt.dim, 22);
  cv_.textEllipsis(book_.title.empty() ? "示例：长夜将明" : book_.title, 40, 72, 900, rt.text, 32);
  cv_.hline(40, 984, 124, rt.dim);
  std::string sample =
      "　　风从窗缝里钻进来，带着一点凉意。他把书翻到下一页，纸页发出细碎的响声。\n"
      "　　屏幕的光落在指尖，远处的城市还没有睡。";
  int y = 150;
  int lineH = cfg_.fontSize * cfg_.lineRatio / 100;
  auto lines = cv_.wrap(sample, 900, cfg_.fontSize);
  for (const auto& line : lines) {
    if (y + lineH > 720) break;
    cv_.text(line, 40, y, rt.text, cfg_.fontSize);
    y += lineH + (cfg_.paragraphGap ? cfg_.fontSize * 45 / 100 : 0);
  }
  cv_.text("字号 " + std::to_string(cfg_.fontSize) + " · 行距 " + std::to_string(cfg_.lineRatio) +
               "% · " + rt.name,
           40, 700, rt.dim, 20);

  cv_.rect(R(0, 768, kW, kPanel), theme::BG);
  cv_.text("设置", 32, 780, theme::TEXT, 28);
  cv_.text("B 返回", 900, 786, theme::TEXT_FAINT, 18);

  const char* labels[12] = {"亮度",     "字号",     "行距",     "主题",     "翻页方向", "点击翻页",
                            "段落间距", "搜索源",   "屏幕常亮", "恢复系统亮度", "清空章节缓存",
                            "后端服务"};
  char values[12][64];
  std::snprintf(values[0], 64, "%d / 255", cfg_.brightness);
  std::snprintf(values[1], 64, "%d", cfg_.fontSize);
  std::snprintf(values[2], 64, "%d%%", cfg_.lineRatio);
  std::snprintf(values[3], 64, "%s", readerTheme(cfg_.theme).name);
  std::snprintf(values[4], 64, "%s", cfg_.turn > 0 ? "点右侧→下一页" : "点左侧→下一页");
  std::snprintf(values[5], 64, "%s", cfg_.tapZones ? "开" : "关");
  std::snprintf(values[6], 64, "%s", cfg_.paragraphGap ? "开" : "关");
  std::snprintf(values[7], 64, "%s", cfg_.sources == 0 ? "全部" : (cfg_.sources == 1 ? "快速" : "自定义"));
  std::snprintf(values[8], 64, "%s", cfg_.keepAwake ? "开" : "关");
  std::snprintf(values[9], 64, "执行");
  std::snprintf(values[10], 64, "执行");
  std::snprintf(values[11], 64, "%s", backendReady_ ? "重启" : "启动中");

  for (int i = 0; i < 12; ++i) {
    SDL_Rect row = R(32, 776 + i * 60, 960, 58);
    bool sel = i == settingsSel_;
    cv_.roundRect(row, 12, sel ? theme::SURFACE2 : theme::SURFACE);
    if (sel) cv_.roundRect(R(row.x, row.y + 10, 4, row.h - 20), 2, theme::ACCENT);
    cv_.text(labels[i], 56, row.y + 14, sel ? theme::TEXT : theme::TEXT_DIM, 24);
    cv_.textRight(values[i], 820, row.y + 16, sel ? theme::ACCENT : theme::TEXT_DIM, 21);
    if (i != 5 && i != 6 && i != 8 && i < 9) {
      cv_.text("[<]", 846, row.y + 15, theme::TEXT_FAINT, 21);
      cv_.text("[>]", 908, row.y + 15, theme::TEXT_FAINT, 21);
    } else {
      cv_.text(">", 930, row.y + 14, theme::TEXT_FAINT, 22);
    }
  }
  cv_.text("方向键选择 · 左右调整 · A 执行", 40, 1518, theme::TEXT_FAINT, 17);
}

}  // namespace fq
