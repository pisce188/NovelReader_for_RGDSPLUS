// storage —— 书架 / 进度 / 配置
#include "storage.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

namespace fq {
namespace {

std::string oneLine(std::string s) {
  for (char& c : s) {
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  }
  return s;
}

std::vector<std::string> splitTab(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : line) {
    if (c == '\t') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  out.push_back(cur);
  return out;
}

void atomicWrite(const std::string& path, const std::string& body) {
  std::string tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return;
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
  rename(tmp.c_str(), path.c_str());
}

}  // namespace

std::vector<std::string> fastSourceKeys() {
  return {"qidian", "qqreader", "biquge345", "biquge5", "ciweimao", "shuhaige", "ixdzs8",
          "fanqienovel"};
}

// ---------------------------------------------------------------- Library
void Library::load(const Paths& paths) {
  paths_ = paths;
  items_.clear();
  std::ifstream in(paths.data + "/books.tsv");
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto f = splitTab(line);
    if (f.size() < 10) continue;
    BookRecord r;
    r.site = f[0];
    r.bookId = f[1];
    r.title = f[2];
    r.author = f[3];
    r.description = f[4];
    r.coverUrl = f[5];
    r.totalChapters = std::atoi(f[6].c_str());
    r.chapterIndex = std::atoi(f[7].c_str());
    r.charOffset = std::atoi(f[8].c_str());
    r.updatedAt = std::atof(f[9].c_str());
    r.downloaded = f.size() > 10 && f[10] == "1";
    if (r.site.empty() || r.bookId.empty() || r.title.empty()) continue;
    items_.push_back(r);
  }
  dirty_ = false;
  logInfo("library: loaded %d books", static_cast<int>(items_.size()));
}

bool Library::save() {
  if (items_.empty()) {
    atomicWrite(paths_.data + "/books.tsv", "");
    dirty_ = false;
    return true;
  }
  std::string body = "# site\tbook_id\ttitle\tauthor\tdesc\tcover\ttotal\tchapter\toffset\tupdated\tdownloaded\n";
  for (const BookRecord& r : items_) {
    body += oneLine(r.site);
    body += '\t';
    body += oneLine(r.bookId);
    body += '\t';
    body += oneLine(r.title);
    body += '\t';
    body += oneLine(r.author);
    body += '\t';
    body += oneLine(utf8Head(r.description, 240));
    body += '\t';
    body += oneLine(r.coverUrl);
    body += '\t';
    body += std::to_string(r.totalChapters);
    body += '\t';
    body += std::to_string(r.chapterIndex);
    body += '\t';
    body += std::to_string(r.charOffset);
    body += '\t';
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%.0f", r.updatedAt);
    body += ts;
    body += '\t';
    body += r.downloaded ? "1" : "0";
    body += '\n';
  }
  atomicWrite(paths_.data + "/books.tsv", body);
  dirty_ = false;
  return true;
}

BookRecord* Library::find(const std::string& key) {
  for (auto& r : items_) {
    if (r.key() == key) return &r;
  }
  return nullptr;
}

BookRecord& Library::touch(const BookInfo& book, bool downloaded) {
  const std::string key = book.site + "::" + book.id;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].key() == key) {
      BookRecord& r = items_[i];
      r.title = book.title;
      if (!book.author.empty()) r.author = book.author;
      if (!book.description.empty()) r.description = book.description;
      if (!book.coverUrl.empty()) r.coverUrl = book.coverUrl;
      if (book.totalChapters > 0) r.totalChapters = book.totalChapters;
      if (downloaded) r.downloaded = true;
      dirty_ = true;
      return r;
    }
  }
  BookRecord r;
  r.site = book.site;
  r.bookId = book.id;
  r.title = book.title;
  r.author = book.author;
  r.description = book.description;
  r.coverUrl = book.coverUrl;
  r.totalChapters = book.totalChapters;
  r.downloaded = downloaded;
  r.updatedAt = nowSeconds();
  items_.insert(items_.begin(), r);
  if (items_.size() > 300) items_.resize(300);
  dirty_ = true;
  return items_.front();
}

void Library::updateProgress(const BookRecord& rec) {
  for (auto& r : items_) {
    if (r.key() == rec.key()) {
      r.chapterIndex = rec.chapterIndex;
      r.charOffset = rec.charOffset;
      r.totalChapters = rec.totalChapters > 0 ? rec.totalChapters : r.totalChapters;
      r.updatedAt = nowSeconds();
      dirty_ = true;
      return;
    }
  }
  BookRecord copy = rec;
  copy.updatedAt = nowSeconds();
  items_.insert(items_.begin(), copy);
  if (items_.size() > 300) items_.resize(300);
  dirty_ = true;
}

void Library::remove(const std::string& key) {
  for (size_t i = 0; i < items_.size(); ++i) {
    if (items_[i].key() == key) {
      items_.erase(items_.begin() + static_cast<long>(i));
      dirty_ = true;
      return;
    }
  }
}

void Library::markDownloaded(const std::string& key, bool on) {
  if (BookRecord* r = find(key)) {
    r->downloaded = on;
    dirty_ = true;
  }
}

// ---------------------------------------------------------------- Settings
void SettingsStore::load(const Paths& paths) {
  paths_ = paths;
  cfg_ = Settings();
  std::ifstream in(paths.data + "/settings.ini");
  std::string line;
  std::map<std::string, std::string> kv;
  while (std::getline(in, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
  auto num = [&kv](const char* k, int def) {
    auto it = kv.find(k);
    if (it == kv.end() || it->second.empty()) return def;
    return std::atoi(it->second.c_str());
  };
  auto flag = [&kv](const char* k, bool def) {
    auto it = kv.find(k);
    if (it == kv.end()) return def;
    return it->second == "1" || it->second == "true" || it->second == "on";
  };
  cfg_.fontSize = std::max(26, std::min(40, num("font_size", cfg_.fontSize)));
  cfg_.lineRatio = std::max(140, std::min(190, num("line_ratio", cfg_.lineRatio)));
  cfg_.theme = std::max(0, std::min(5, num("theme", cfg_.theme)));
  int bright = num("brightness", cfg_.brightness);
  // 只有旧文件（没有 settings_version）才把 0..8 当档位迁移一次。
  // 迁移后写 version=2，否则用户把亮度设成 1..8 的 raw 值时会被反复改成 33..255。
  const int ver = num("settings_version", 0);
  if (ver < 2 && bright >= 0 && bright <= 8) bright = 1 + (bright * 254 + 4) / 8;
  cfg_.brightness = std::max(1, std::min(255, bright));
  cfg_.brightnessAuto = flag("brightness_auto", cfg_.brightnessAuto);
  cfg_.turn = num("turn", cfg_.turn) < 0 ? -1 : 1;
  cfg_.tapZones = flag("tap_zones", cfg_.tapZones);
  cfg_.keepAwake = flag("keep_awake", cfg_.keepAwake);
  cfg_.sources = std::max(0, std::min(2, num("sources", cfg_.sources)));
  cfg_.pageAnim = std::max(0, std::min(1, num("page_anim", cfg_.pageAnim)));
  cfg_.paragraphGap = std::max(0, std::min(1, num("paragraph_gap", cfg_.paragraphGap)));
  auto it = kv.find("search_sites");
  if (it != kv.end()) cfg_.searchSites = it->second;
  dirty_ = false;
  logInfo("settings: font=%d line=%d theme=%d brightness=%d sources=%d", cfg_.fontSize,
          cfg_.lineRatio, cfg_.theme, cfg_.brightness, cfg_.sources);
}

bool SettingsStore::save() {
  const Settings& c = cfg_;
  std::ostringstream os;
  os << "# novel_reader settings\n";
  os << "settings_version=2\n";
  os << "font_size=" << c.fontSize << "\n";
  os << "line_ratio=" << c.lineRatio << "\n";
  os << "theme=" << c.theme << "\n";
  os << "brightness=" << c.brightness << "\n";
  os << "brightness_auto=" << (c.brightnessAuto ? 1 : 0) << "\n";
  os << "turn=" << c.turn << "\n";
  os << "tap_zones=" << (c.tapZones ? 1 : 0) << "\n";
  os << "keep_awake=" << (c.keepAwake ? 1 : 0) << "\n";
  os << "sources=" << c.sources << "\n";
  os << "page_anim=" << c.pageAnim << "\n";
  os << "paragraph_gap=" << c.paragraphGap << "\n";
  os << "search_sites=" << c.searchSites << "\n";
  atomicWrite(paths_.data + "/settings.ini", os.str());
  dirty_ = false;
  return true;
}

}  // namespace fq
