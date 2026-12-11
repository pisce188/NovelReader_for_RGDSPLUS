// catalog.cpp —— 目录本地缓存实现（JSON，原子写）
#include "catalog.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>

namespace fq {
namespace {

std::string safePart(const std::string& s) {
  std::string r;
  r.reserve(s.size());
  for (char c : s) {
    if (c == '/' || c == '\\' || c == ':' || c == ' ' || c == '\t') {
      r += '_';
    } else {
      r += c;
    }
  }
  return r;
}

void putStr(Json& obj, const char* key, const std::string& v) {
  Json s;
  s.type = Json::STR;
  s.str = v;
  obj.obj.push_back(std::make_pair(std::string(key), s));
}

void putNum(Json& obj, const char* key, double v) {
  Json n;
  n.type = Json::NUM;
  n.num = v;
  obj.obj.push_back(std::make_pair(std::string(key), n));
}

}  // namespace

std::string CatalogStore::dir() const { return paths_.cache + "/catalog"; }

std::string CatalogStore::fileFor(const std::string& site, const std::string& id) const {
  return dir() + "/" + safePart(site) + "__" + safePart(id) + ".json";
}

bool CatalogStore::load(const std::string& site, const std::string& id, Catalog& out) const {
  std::ifstream in(fileFor(site, id), std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  if (text.size() < 32) return false;

  Json root;
  if (!jsonParse(text, root) || !root.isObj()) return false;
  const Json* arr = root.get("chapters");
  if (!arr || !arr->isArr() || arr->arr.empty()) return false;

  out.site = root.strOf("site", site);
  out.bookId = root.strOf("book_id", id);
  out.title = root.strOf("title");
  out.author = root.strOf("author");
  out.total = root.intOf("total", 0);
  out.savedAt = static_cast<long long>(root.numOf("saved_at", 0));
  out.chapters.clear();
  out.chapters.reserve(arr->arr.size());
  for (const Json& c : arr->arr) {
    if (!c.isObj()) continue;
    ChapterItem it;
    it.id = c.strOf("id");
    it.title = c.strOf("title");
    it.url = c.strOf("url");
    it.locked = c.boolOf("locked", false);
    if (!it.id.empty()) out.chapters.push_back(it);
  }
  if (out.chapters.empty()) return false;
  if (out.total <= 0) out.total = static_cast<int>(out.chapters.size());
  return true;
}

bool CatalogStore::save(const Catalog& catalog) const {
  if (catalog.site.empty() || catalog.bookId.empty() || catalog.chapters.empty()) return false;
  ::mkdir(dir().c_str(), 0755);

  Json root;
  root.type = Json::OBJ;
  putStr(root, "site", catalog.site);
  putStr(root, "book_id", catalog.bookId);
  putStr(root, "title", catalog.title);
  putStr(root, "author", catalog.author);
  putNum(root, "total", catalog.total);
  putNum(root, "saved_at", static_cast<double>(catalog.savedAt));

  Json arr;
  arr.type = Json::ARR;
  arr.arr.reserve(catalog.chapters.size());
  for (const auto& ch : catalog.chapters) {
    Json o;
    o.type = Json::OBJ;
    putStr(o, "id", ch.id);
    putStr(o, "title", ch.title);
    putStr(o, "url", ch.url);
    Json locked;
    locked.type = Json::BOOL;
    locked.b = ch.locked;
    o.obj.push_back(std::make_pair(std::string("locked"), locked));
    arr.arr.push_back(std::move(o));
  }
  root.obj.push_back(std::make_pair(std::string("chapters"), std::move(arr)));
  const std::string text = root.dump();

  const std::string path = fileFor(catalog.site, catalog.bookId);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out) return false;
  }
  return ::rename(tmp.c_str(), path.c_str()) == 0;
}

void CatalogStore::remove(const std::string& site, const std::string& id) const {
  ::unlink(fileFor(site, id).c_str());
}

void CatalogStore::clearAll() const {
  DIR* d = opendir(dir().c_str());
  if (!d) return;
  while (struct dirent* e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    ::unlink((dir() + "/" + e->d_name).c_str());
  }
  closedir(d);
}

}  // namespace fq
