#include "ui.h"

#include <cmath>
#include <cstring>


namespace fq {

namespace theme {
SDL_Color withAlpha(SDL_Color c, int a) {
  c.a = static_cast<Uint8>(a < 0 ? 0 : (a > 255 ? 255 : a));
  return c;
}
SDL_Color mix(SDL_Color a, SDL_Color b, float t) {
  auto lerp = [t](int x, int y) {
    return static_cast<Uint8>(std::lround(x + (y - x) * t));
  };
  return SDL_Color{lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b), lerp(a.a, b.a)};
}
}  // namespace theme

namespace {
const ReaderTheme kThemes[kReaderThemeCount] = {
    {"纸白", {0xF4, 0xEC, 0xDE, 255}, {0x2A, 0x23, 0x1A, 255}, {0x8A, 0x7A, 0x64, 255}},
    {"米黄", {0xE7, 0xDA, 0xC2, 255}, {0x33, 0x29, 0x1C, 255}, {0x94, 0x83, 0x69, 255}},
    {"灰绿", {0xC7, 0xD4, 0xC2, 255}, {0x1F, 0x2A, 0x22, 255}, {0x5D, 0x71, 0x62, 255}},
    {"深灰", {0x24, 0x28, 0x2C, 255}, {0xD3, 0xD9, 0xDF, 255}, {0x8A, 0x94, 0x9E, 255}},
    {"纯黑", {0x08, 0x08, 0x09, 255}, {0xB6, 0xBD, 0xC6, 255}, {0x6E, 0x76, 0x80, 255}},
};
}  // namespace

const ReaderTheme& readerTheme(int index) {
  if (index < 0 || index >= kReaderThemeCount) return kThemes[0];
  return kThemes[index];
}

// ================================================================ Canvas
Canvas::Canvas(SDL_Renderer* r, const Paths& paths) : ren_(r), paths_(paths) {}

Canvas::~Canvas() {
  dropCache();
  for (auto& kv : textCache_) SDL_DestroyTexture(kv.second);
  textCache_.clear();
  for (auto& kv : fonts_) TTF_CloseFont(kv.second);
  fonts_.clear();
  if (TTF_WasInit()) TTF_Quit();
}

bool Canvas::loadFont(const std::string& path, int fallbackSize) {
  (void)fallbackSize;
  if (!TTF_WasInit() && TTF_Init() != 0) {
    logError("TTF_Init failed: %s", TTF_GetError());
    return false;
  }
  TTF_Font* f = TTF_OpenFont(path.c_str(), 26);
  if (!f) {
    logError("TTF_OpenFont failed (%s): %s", path.c_str(), TTF_GetError());
    return false;
  }
  fontPath_ = path;
  fonts_[26] = f;
  return true;
}

TTF_Font* Canvas::fontAt(int size) {
  if (size < 8) size = 8;
  auto it = fonts_.find(size);
  if (it != fonts_.end()) return it->second;
  if (fonts_.empty() || fontPath_.empty()) return fonts_.empty() ? nullptr : fonts_.begin()->second;
  // 每个尺寸独立句柄：避免 TTF_SetFontSize 反复清空 glyph 缓存
  TTF_Font* f = TTF_OpenFont(fontPath_.c_str(), size);
  if (!f) {
    logWarn("TTF_OpenFont(%d) failed: %s", size, TTF_GetError());
    fonts_[size] = fonts_.begin()->second;
    return fonts_[size];
  }
  fonts_[size] = f;
  return f;
}

int Canvas::lineHeight(int size) { return static_cast<int>(size * 1.45f); }

int Canvas::measure(const std::string& utf8, int size) {
  if (utf8.empty()) return 0;
  TextKey key{utf8, size, 0u};
  {
    auto it = measureCache_.find(key);
    if (it != measureCache_.end()) return it->second;
  }
  TTF_Font* f = fontAt(size);
  if (!f) return 0;
  int w = 0, h = 0;
  if (TTF_SizeUTF8(f, utf8.c_str(), &w, &h) != 0) return 0;
  if (measureCache_.size() > 4000) measureCache_.clear();
  measureCache_[key] = w;
  return w;
}

SDL_Texture* Canvas::renderText(const std::string& utf8, int size, SDL_Color c) {
  TTF_Font* f = fontAt(size);
  if (!f) return nullptr;
  SDL_Surface* surf = TTF_RenderUTF8_Blended(f, utf8.c_str(), c);
  if (!surf) return nullptr;
  SDL_Texture* tex = SDL_CreateTextureFromSurface(ren_, surf);
  SDL_FreeSurface(surf);
  if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
  return tex;
}

void Canvas::evictTextures() {
  constexpr size_t kMaxText = 420;
  while (textOrder_.size() > kMaxText) {
    TextKey k = textOrder_.front();
    textOrder_.pop_front();
    auto it = textCache_.find(k);
    if (it != textCache_.end()) {
      SDL_DestroyTexture(it->second);
      textCache_.erase(it);
    }
  }
}

void Canvas::text(const std::string& utf8, int x, int y, SDL_Color c, int size) {
  if (utf8.empty()) return;
  TextKey key{utf8, size, (static_cast<uint32_t>(c.r) << 24) | (static_cast<uint32_t>(c.g) << 16) |
                             (static_cast<uint32_t>(c.b) << 8) | c.a};
  auto it = textCache_.find(key);
  SDL_Texture* tex = nullptr;
  if (it != textCache_.end()) {
    tex = it->second;
  } else {
    tex = renderText(utf8, size, c);
    if (!tex) return;
    textCache_[key] = tex;
    textOrder_.push_back(key);
    evictTextures();
  }
  int w = 0, h = 0;
  SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
  SDL_Rect dst{x, y, w, h};
  SDL_RenderCopy(ren_, tex, nullptr, &dst);
}

void Canvas::textCenter(const std::string& utf8, int cx, int y, SDL_Color c, int size) {
  int w = measure(utf8, size);
  text(utf8, cx - w / 2, y, c, size);
}

void Canvas::textRight(const std::string& utf8, int right, int y, SDL_Color c, int size) {
  int w = measure(utf8, size);
  text(utf8, right - w, y, c, size);
}

int Canvas::textEllipsis(const std::string& utf8, int x, int y, int maxW, SDL_Color c, int size) {
  if (utf8.empty()) return 0;
  int w = measure(utf8, size);
  if (w <= maxW) {
    text(utf8, x, y, c, size);
    return w;
  }
  const std::string dots = "…";
  int dw = measure(dots, size);
  size_t n = utf8Length(utf8);
  std::string out;
  for (size_t i = n; i > 0; --i) {
    std::string cand = utf8Slice(utf8, 0, i);
    if (measure(cand, size) + dw <= maxW) {
      out = cand + dots;
      break;
    }
  }
  if (out.empty()) out = dots;
  text(out, x, y, c, size);
  return measure(out, size);
}

std::vector<std::string> Canvas::wrap(const std::string& utf8, int maxW, int size) {
  std::vector<std::string> lines;
  if (utf8.empty()) return lines;
  std::string line;
  int lineW = 0;
  for (uint32_t cp : utf8Decode(utf8)) {
    std::string ch = utf8Encode(cp);
    if (cp == '\n') {
      lines.push_back(line);
      line.clear();
      lineW = 0;
      continue;
    }
    int cw = measure(ch, size);
    if (lineW + cw > maxW && !line.empty()) {
      lines.push_back(line);
      line.clear();
      lineW = 0;
      // 行首避免标点
      if (cp == ' ' ) continue;
    }
    line += ch;
    lineW += cw;
  }
  if (!line.empty()) lines.push_back(line);
  return lines;
}

int Canvas::paragraph(const std::string& utf8, int x, int y, int maxW, int lineH, SDL_Color c,
                      int size, int maxLines) {
  auto lines = wrap(utf8, maxW, size);
  int n = static_cast<int>(lines.size());
  if (maxLines > 0 && n > maxLines) n = maxLines;
  for (int i = 0; i < n; ++i) {
    std::string l = lines[static_cast<size_t>(i)];
    if (maxLines > 0 && i == maxLines - 1 && static_cast<int>(lines.size()) > maxLines) {
      textEllipsis(l, x, y + i * lineH, maxW, c, size);
    } else {
      text(l, x, y + i * lineH, c, size);
    }
  }
  return n * lineH;
}

// ---------------------------------------------------------------- 图元
void Canvas::fill(SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_RenderClear(ren_);
}

void Canvas::rect(const SDL_Rect& r, SDL_Color c) {
  // 遮罩层靠 alpha 生效，target 纹理上的混合模式默认可能是 NONE，这里显式打开
  if (c.a < 255) SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_RenderFillRect(ren_, &r);
}

void Canvas::rectOutline(const SDL_Rect& r, int thick, SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  for (int i = 0; i < thick; ++i) {
    SDL_Rect rr{r.x - i, r.y - i, r.w + 2 * i, r.h + 2 * i};
    SDL_RenderDrawRect(ren_, &rr);
  }
}

void Canvas::roundRect(const SDL_Rect& r, int radius, SDL_Color c) {
  if (r.w <= 0 || r.h <= 0) return;
  int rad = radius;
  if (rad > r.w / 2) rad = r.w / 2;
  if (rad > r.h / 2) rad = r.h / 2;
  if (c.a < 255) SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  if (rad <= 0) {
    SDL_RenderFillRect(ren_, &r);
    return;
  }
  SDL_Rect mid{r.x, r.y + rad, r.w, r.h - 2 * rad};
  if (mid.h > 0) SDL_RenderFillRect(ren_, &mid);
  for (int i = 0; i < rad; ++i) {
    double dy = rad - i - 0.5;
    int dx = rad - static_cast<int>(std::lround(std::sqrt(static_cast<double>(rad * rad) - dy * dy)));
    SDL_Rect top{r.x + dx, r.y + i, r.w - 2 * dx, 1};
    SDL_Rect bot{r.x + dx, r.y + r.h - 1 - i, r.w - 2 * dx, 1};
    SDL_RenderFillRect(ren_, &top);
    SDL_RenderFillRect(ren_, &bot);
  }
}

void Canvas::roundRectTop(const SDL_Rect& r, int radius, SDL_Color c) {
  if (r.w <= 0 || r.h <= 0) return;
  int rad = radius;
  if (rad > r.w / 2) rad = r.w / 2;
  if (rad > r.h) rad = r.h;
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_Rect mid{r.x, r.y + rad, r.w, r.h - rad};
  SDL_RenderFillRect(ren_, &mid);
  for (int i = 0; i < rad; ++i) {
    double dy = rad - i - 0.5;
    int dx = rad - static_cast<int>(std::lround(std::sqrt(static_cast<double>(rad * rad) - dy * dy)));
    SDL_Rect top{r.x + dx, r.y + i, r.w - 2 * dx, 1};
    SDL_RenderFillRect(ren_, &top);
  }
}

void Canvas::roundRectOutline(const SDL_Rect& r, int radius, int thick, SDL_Color c) {
  int rad = radius;
  if (rad > r.w / 2) rad = r.w / 2;
  if (rad > r.h / 2) rad = r.h / 2;
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  for (int t = 0; t < thick; ++t) {
    int inset = t;
    // 上下两条水平线
    SDL_Rect top{r.x + rad, r.y + inset, r.w - 2 * rad, 1};
    SDL_Rect bot{r.x + rad, r.y + r.h - 1 - inset, r.w - 2 * rad, 1};
    SDL_RenderFillRect(ren_, &top);
    SDL_RenderFillRect(ren_, &bot);
    for (int i = 0; i < rad; ++i) {
      double dy = rad - i - 0.5;
      int dx = rad - static_cast<int>(std::lround(std::sqrt(static_cast<double>(rad * rad) - dy * dy)));
      SDL_Rect lt{r.x + dx + inset, r.y + i, 1, 1};
      SDL_Rect rt{r.x + r.w - 1 - dx - inset, r.y + i, 1, 1};
      SDL_Rect lb{r.x + dx + inset, r.y + r.h - 1 - i, 1, 1};
      SDL_Rect rb{r.x + r.w - 1 - dx - inset, r.y + r.h - 1 - i, 1, 1};
      SDL_RenderFillRect(ren_, &lt);
      SDL_RenderFillRect(ren_, &rt);
      SDL_RenderFillRect(ren_, &lb);
      SDL_RenderFillRect(ren_, &rb);
    }
  }
}

void Canvas::hline(int x0, int x1, int y, SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_RenderDrawLine(ren_, x0, y, x1, y);
}

void Canvas::vline(int x, int y0, int y1, SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_RenderDrawLine(ren_, x, y0, x, y1);
}

void Canvas::circle(int cx, int cy, int radius, SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  for (int dy = -radius; dy <= radius; ++dy) {
    int dx = static_cast<int>(std::lround(std::sqrt(static_cast<double>(radius * radius - dy * dy))));
    SDL_RenderDrawLine(ren_, cx - dx, cy + dy, cx + dx, cy + dy);
  }
}

void Canvas::circleOutline(int cx, int cy, int radius, int thick, SDL_Color c) {
  for (int t = 0; t < thick; ++t) {
    SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    int rr = radius - t;
    if (rr <= 0) break;
    for (int a = 0; a < 360; a += 2) {
      double rad = a * 3.14159265 / 180.0;
      int x = cx + static_cast<int>(std::lround(rr * std::cos(rad)));
      int y = cy + static_cast<int>(std::lround(rr * std::sin(rad)));
      SDL_RenderDrawPoint(ren_, x, y);
    }
  }
}

void Canvas::triangle(int x0, int y0, int x1, int y1, int x2, int y2, SDL_Color c) {
  SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
  SDL_RenderDrawLine(ren_, x0, y0, x1, y1);
  SDL_RenderDrawLine(ren_, x1, y1, x2, y2);
  SDL_RenderDrawLine(ren_, x2, y2, x0, y0);
}

void Canvas::shadow(const SDL_Rect& r, int radius, int spread, int alpha) {
  for (int i = spread; i > 0; --i) {
    SDL_Rect rr{r.x - i, r.y - i + 2, r.w + 2 * i, r.h + 2 * i};
    roundRect(rr, radius + i, theme::withAlpha(SDL_Color{0, 0, 0, 255},
                                               static_cast<int>(alpha * (1.0f - static_cast<float>(i) / spread) * 0.5f)));
  }
}

// ---------------------------------------------------------------- 图片
void Canvas::coverPlaceholder(const SDL_Rect& dst, const std::string& title) {
  // 竖向渐变底
  SDL_Color top = theme::mix(SDL_Color{0x24, 0x33, 0x45, 255}, SDL_Color{0x1A, 0x24, 0x30, 255}, 0.5f);
  SDL_Color bot{0x14, 0x1C, 0x26, 255};
  for (int y = 0; y < dst.h; ++y) {
    float t = static_cast<float>(y) / (dst.h > 1 ? dst.h - 1 : 1);
    SDL_Color c = theme::mix(top, bot, t);
    rect(SDL_Rect{dst.x, dst.y + y, dst.w, 1}, c);
  }
  std::string ch = utf8Head(title.empty() ? "书" : title, 1);
  int fs = std::max(18, std::min(dst.w, dst.h) / 3);
  int w = measure(ch, fs);
  int lh = lineHeight(fs);
  text(ch, dst.x + (dst.w - w) / 2, dst.y + (dst.h - lh) / 2, theme::withAlpha(theme::TEXT, 210), fs);
}

void Canvas::dropCache() {
  if (cache_) {
    SDL_DestroyTexture(cache_);
    cache_ = nullptr;
  }
  cacheW_ = cacheH_ = 0;
  cachePrevTarget_ = nullptr;
}

void Canvas::beginCache(int w, int h) {
  if (!ren_ || w <= 0 || h <= 0) return;
  if (!cache_ || cacheW_ != w || cacheH_ != h) {
    dropCache();
    cache_ = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!cache_) return;
    SDL_SetTextureBlendMode(cache_, SDL_BLENDMODE_BLEND);
    cacheW_ = w;
    cacheH_ = h;
  }
  cachePrevTarget_ = SDL_GetRenderTarget(ren_);
  SDL_SetRenderTarget(ren_, cache_);
  SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(ren_, 0, 0, 0, 0);
  SDL_RenderClear(ren_);
}

void Canvas::endCache() {
  if (!ren_ || !cache_) return;
  SDL_SetRenderTarget(ren_, cachePrevTarget_);
  cachePrevTarget_ = nullptr;
}

void Canvas::drawCache(int x, int y) {
  if (!ren_ || !cache_) return;
  SDL_Rect src{0, 0, cacheW_, cacheH_};
  SDL_Rect dst{x, y, cacheW_, cacheH_};
  SDL_RenderCopy(ren_, cache_, &src, &dst);
}

void Canvas::setClip(const SDL_Rect& r) { SDL_RenderSetClipRect(ren_, &r); }
void Canvas::clearClip() { SDL_RenderSetClipRect(ren_, nullptr); }

}  // namespace fq
