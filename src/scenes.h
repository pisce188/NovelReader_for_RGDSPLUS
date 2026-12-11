// scenes.h —— 单窗口双屏应用的页面状态机
//
// 画布固定 1024×1536：上半 0..767 是上屏，下半 768..1535 是下屏（触摸屏）。
// 所有页面共享顶栏 / 提示栏 / toast / OSD，阅读页改用阅读主题与自己的工具栏。
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "backend.h"
#include "catalog.h"
#include "core.h"
#include "ime.h"
#include "platform.h"
#include "reader.h"
#include "storage.h"
#include "ui.h"

namespace fq {

class AppUI {
 public:
  AppUI(Platform& plat, Canvas& canvas, const Paths& paths, TaskRunner& tasks,
        SettingsStore& settings, Library& library, Backend& backend);

  void start();
  void setDebugQuery(const std::string& q) { debugQuery_ = q; }
  void setDebugBook(const std::string& site, const std::string& id, int chapter) {
    debugSite_ = site;
    debugBookId_ = id;
    debugChapter_ = chapter;
  }
  void update(InputState& in);
  void render();
  bool quitRequested() const { return quit_; }
  bool animating() const {
    return backendStarting_ || chapterLoading_ || searching_ || downloadPolling_ ||
           sourceStatPending_ > 0;
  }
  void shutdown();

 private:
  enum class Page { Home, Search, Detail, Reader, Settings };

  struct Tap {
    bool pressed = false;
    bool released = false;
    bool down = false;
    bool longFired = false;
    bool click = false;
    bool swipeUp = false;
    bool swipeDown = false;
    int x = 0, y = 0;
    int sx = 0, sy = 0;
    int dx = 0, dy = 0;
    uint64_t startMs = 0;
    float duration = 0;
  };

  static constexpr int kW = 1024;
  static constexpr int kPanel = 768;
  static constexpr int kH = 1536;
  static constexpr int kTopBar = 64;

  // ---- 生命周期
  void updateTap(InputState& in);
  void updateToast();
  void updateDownload();

  // ---- 更新分派
  void updateHome(InputState& in);
  void updateSearch(InputState& in);
  void updateDetail(InputState& in);
  void updateReader(InputState& in);
  void updateSettings(InputState& in);

  // ---- 渲染分派
  void renderHome();
  void renderSearch();
  void renderDetail();
  void renderReader();
  void renderSettings();
  void renderStartup();
  void renderCommon();
  void renderTopBar(const std::string& title, const std::string& right);
  void renderHintBar(const std::vector<std::string>& hints);
  void renderToast();
  void renderOsd();

  // ---- 组件
  void drawButton(const SDL_Rect& r, const std::string& label, bool primary, bool enabled = true);
  void drawProgress(const SDL_Rect& r, int pct, SDL_Color fg);
  void drawHint(const std::string& text, int x, int y, int size, SDL_Color c);
  int visibleRows(int listTop, int listBottom, int rowH) const;

  // ---- 动作
  void goHome();
  void goSearch();
  void goBack();
  void openDetail(const BookInfo& info);
  void openDetail(const SearchItem& item);
  void switchSource(int idx);
  void fetchSourceStat(const SourceVariant& sv);
  void renderSourcePicker();
  void openRecord(const BookRecord& rec, bool readNow);
  void beginLoadBook(int page, bool reset);
  void afterBookPage(const BookInfo& page, int total, int pages, bool reset);
  void applyCachedCatalog(const Catalog& cat);
  void saveCatalog();
  void validateCatalog();
  void openReader(int chapterIndex, int offset, bool lastPage);
  void beginFetchChapter(int chapterIndex, bool lastPage);
  void onChapterLoaded(const ChapterText& text, bool fromCache);
  void rebuildLayout(bool keepOffset);
  void nextPage();
  void prevPage();
  void nextChapter();
  void prevChapter();
  void jumpToChapter(int index);
  void toggleReaderChrome(bool on);
  void saveProgress(bool force);
  void toggleShelf();
  int pendingChapterFor(const std::string& key, int fallback) const;
  int pendingOffsetFor(const std::string& key, int fallback) const;
  void applyBrightness(int raw, bool osd);
  void doSearch();
  void startDownload();
  void pollDownload();
  void saveSettings();
  void clearChapterCache();

  // ---- 辅助
  bool hit(const SDL_Rect& r);
  bool hitPanel(int y0, int y1);
  int clampInt(int v, int lo, int hi) const;
  std::string batteryText() const;
  std::string clockText() const;
  int searchSites(std::vector<std::string>& out) const;
  BookRecord* currentRecord();
  std::string chapterDiskPath(const std::string& key) const;
  bool readChapterDisk(const std::string& key, ChapterText& out) const;
  void writeChapterDisk(const std::string& key, const ChapterText& text) const;

  Platform& plat_;
  Canvas& cv_;
  const Paths& paths_;
  TaskRunner& tasks_;
  SettingsStore& settings_;
  Library& library_;
  Backend& backend_;
  Settings& cfg_;

  Page page_ = Page::Home;
  Page settingsBack_ = Page::Home;
  bool quit_ = false;
  InputState* in_ = nullptr;
  Tap tap_;
  uint64_t startMs_ = 0;

  std::string toast_;
  uint64_t toastUntil_ = 0;
  // 未加入书架时的临时阅读进度：加入书架时再落到 library.tsv
  std::map<std::string, std::pair<int, int>> pendingProgress_;
  std::string osd_;
  uint64_t osdUntil_ = 0;

  bool backendStarting_ = false;
  bool backendReady_ = false;
  std::string backendError_;
  std::string backendStatus_;

  // 书架
  int homeSel_ = 0;
  int homeScroll_ = 0;
  bool removeArmed_ = false;
  uint64_t removeArmedAt_ = 0;
  uint64_t quitArmedAt_ = 0;

  // 搜索
  std::string query_;
  std::string debugQuery_;
  bool debugSearchDone_ = false;
  std::string debugSite_, debugBookId_;
  int debugChapter_ = 0;
  bool debugBookStarted_ = false;
  std::vector<SearchItem> results_;
  int resultSel_ = 0;
  int resultScroll_ = 0;
  bool searching_ = false;
  std::string searchError_;
  bool chinese_ = true;
  std::string pinyin_;
  std::vector<std::string> cands_;
  int candSel_ = 0;
  int kbRow_ = 1;
  int kbCol_ = 0;
  bool kbFocus_ = false;

  // 详情 / 目录
  CatalogStore catalogs_;
  BookInfo book_;
  bool bookLoading_ = false;
  bool bookLoaded_ = false;
  std::string bookError_;
  int chapterTotal_ = 0;
  int chapterLoaded_ = 0;
  int chapterNextPage_ = 1;
  int chapterPages_ = 1;
  int chapterSel_ = 0;
  int chapterScroll_ = 0;
  int dragLastY_ = -1;
  int detailChapterSel_ = -1;  // 从阅读页打开目录时高亮当前章
  int pendingChapter_ = -1;
  int pendingOffset_ = 0;
  bool pendingLast_ = false;
  bool detailFromReader_ = false;
  std::vector<SourceVariant> detailSources_;  // 当前书的多源变体
  struct SourceStat {
    int total = -1;     // 总章数，-1 未知 / -2 统计中
    int readable = -1;  // 未锁定（可读）章数
    std::string latest;
  };
  std::map<std::string, SourceStat> sourceStats_;  // key=site::book_id
  int sourceStatPending_ = 0;
  int detailSourceIdx_ = 0;
  bool sourcePicker_ = false;
  int sourceSel_ = 0;

  // 阅读
  ChapterLayout layout_;
  int chapterIndex_ = 0;
  int pageIndex_ = 0;
  std::string chapterTitle_;
  std::string chapterKey_;
  bool chapterLoading_ = false;
  std::string chapterError_;
  bool readerChrome_ = false;
  std::deque<std::pair<std::string, ChapterText>> chapterCache_;
  bool prefetching_ = false;
  bool pageSliding_ = false;
  uint64_t pageTurnAt_ = 0;
  int prevPageIndex_ = 0;
  uint64_t lastSaveAt_ = 0;
  int savedChapter_ = -1;
  int savedOffset_ = -1;

  // 下载
  std::string downloadKey_;
  std::string downloadTaskId_;
  DownloadInfo download_;
  bool downloadPolling_ = false;
  uint64_t lastPollAt_ = 0;

  // 设置
  int settingsSel_ = 0;
  uint64_t adjustHoldAt_ = 0;  // 设置页长按连发计时
  int adjustHoldDir_ = 0;

  ime::Engine ime_;
  bool imeReady_ = false;
};

}  // namespace fq
