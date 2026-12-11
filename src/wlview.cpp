#include "wlview.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <poll.h>

#include <wayland-client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "core.h"
#include "xdg-shell-client.h"

#if defined(__linux__)
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#endif

namespace fq {
namespace {

void wmBasePing(void*, xdg_wm_base* base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
const xdg_wm_base_listener kBaseListener = {wmBasePing};

void xdgSurfaceConfigure(void*, xdg_surface* surf, uint32_t serial) {
  xdg_surface_ack_configure(surf, serial);
}
const xdg_surface_listener kXdgSurfaceListener = {xdgSurfaceConfigure};

void toplevelConfigure(void* data, xdg_toplevel*, int32_t w, int32_t h, wl_array*) {
  auto* self = static_cast<WlView*>(data);
  if (w > 0 && h > 0) self->noteConfigureSize(w, h);
}
void toplevelClose(void*, xdg_toplevel*) {}
void toplevelBounds(void*, xdg_toplevel*, int32_t, int32_t) {}
void toplevelCaps(void*, xdg_toplevel*, wl_array*) {}
const xdg_toplevel_listener kToplevelListener = {toplevelConfigure, toplevelClose, toplevelBounds,
                                                 toplevelCaps};

// 合成器归还 buffer 时把占用标记清掉
void bufferRelease(void* data, wl_buffer*) { *static_cast<uint8_t*>(data) = 0; }
const wl_buffer_listener kBufferListener = {bufferRelease};

int createShmFd(int size) {
  int fd = memfd_create("bili-manga-shm", MFD_CLOEXEC);
  if (fd < 0) {
    char tmpl[] = "/tmp/bili-manga-shm-XXXXXX";
    fd = mkstemp(tmpl);
    if (fd >= 0) unlink(tmpl);
  }
  if (fd < 0) return -1;
  if (ftruncate(fd, size) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

void onGlobal(void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
  auto* self = static_cast<WlView*>(data);
  self->bindGlobal(reg, name, iface, version);
}

void onGlobalRemove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kRegistryListener = {onGlobal, onGlobalRemove};

}  // namespace

bool wlEnvAvailable() {
  const char* d = getenv("WAYLAND_DISPLAY");
  const char* r = getenv("XDG_RUNTIME_DIR");
  return (d && *d) || (r && *r);
}

WlView::~WlView() { shutdown(); }

void WlView::shutdown() {
  for (size_t i = 0; i < buffers_.size(); ++i) {
    if (buffers_[i]) wl_buffer_destroy(buffers_[i]);
    if (bufferData_[i]) munmap(bufferData_[i], (size_t)bufW_ * (size_t)bufH_ * 4u);
  }
  buffers_.clear();
  bufferData_.clear();
  if (toplevel_) xdg_toplevel_destroy(toplevel_);
  if (xdgSurface_) xdg_surface_destroy(xdgSurface_);
  if (surface_) wl_surface_destroy(surface_);
  if (wmBase_) xdg_wm_base_destroy(wmBase_);
  if (shm_) wl_shm_destroy(shm_);
  if (compositor_) wl_compositor_destroy(compositor_);
  if (registry_) wl_registry_destroy(registry_);
  if (display_) {
    wl_display_flush(display_);
    wl_display_disconnect(display_);
  }
  display_ = nullptr;
  registry_ = nullptr;
  compositor_ = nullptr;
  shm_ = nullptr;
  wmBase_ = nullptr;
  surface_ = nullptr;
  xdgSurface_ = nullptr;
  toplevel_ = nullptr;
  ok_ = false;
}

void WlView::bindGlobal(wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
  if (std::strcmp(iface, wl_output_interface.name) == 0) {
    outputs_.push_back(static_cast<wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, 1)));
    return;
  }
  if (strcmp(iface, wl_compositor_interface.name) == 0) {
    compositor_ = static_cast<wl_compositor*>(
        wl_registry_bind(reg, name, &wl_compositor_interface, version < 4 ? version : 4));
  } else if (strcmp(iface, wl_shm_interface.name) == 0) {
    shm_ = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
  } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
    wmBase_ = static_cast<xdg_wm_base*>(
        wl_registry_bind(reg, name, &xdg_wm_base_interface, version < 4 ? version : 4));
  }
}

bool WlView::connectDisplay() {
  display_ = wl_display_connect(nullptr);
  if (!display_) {
    err_ = "wl_display_connect failed";
    return false;
  }
  registry_ = wl_display_get_registry(display_);
  if (!registry_) {
    err_ = "wl_display_get_registry failed";
    return false;
  }
  wl_registry_add_listener(registry_, &kRegistryListener, this);
  wl_display_roundtrip(display_);
  wl_display_roundtrip(display_);

  if (!compositor_) {
    err_ = "wl_compositor not found";
    return false;
  }
  if (!shm_) {
    err_ = "wl_shm not found";
    return false;
  }
  if (!wmBase_) {
    err_ = "xdg_wm_base not found";
    return false;
  }
  xdg_wm_base_add_listener(wmBase_, &kBaseListener, this);
  return true;
}

bool WlView::createBuffers(int w, int h) {
  bufW_ = w;
  bufH_ = h;
  const int stride = w * 4;
  const int size = stride * h;

  buffers_.resize(2, nullptr);
  bufferData_.resize(2, nullptr);

  for (int i = 0; i < 2; ++i) {
    int fd = createShmFd(size);
    if (fd < 0) {
      err_ = "shm fd create failed";
      return false;
    }
    void* data = mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
      close(fd);
      err_ = "shm mmap failed";
      return false;
    }
    wl_shm_pool* pool = wl_shm_create_pool(shm_, fd, size);
    wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!buf) {
      munmap(data, (size_t)size);
      err_ = "wl_shm_pool_create_buffer failed";
      return false;
    }
    busy_[i] = 0;
    wl_buffer_add_listener(buf, &kBufferListener, &busy_[i]);
    buffers_[(size_t)i] = buf;
    bufferData_[(size_t)i] = data;
  }
  return true;
}

bool WlView::init(int w, int h, const char* title, int outputIndex) {
  if (!connectDisplay()) {
    logError("wlview: %s", err_.c_str());
    return false;
  }

  surface_ = wl_compositor_create_surface(compositor_);
  if (!surface_) {
    err_ = "wl_compositor_create_surface failed";
    logError("wlview: %s", err_.c_str());
    return false;
  }
  xdgSurface_ = xdg_wm_base_get_xdg_surface(wmBase_, surface_);
  if (!xdgSurface_) {
    err_ = "xdg_wm_base_get_xdg_surface failed";
    logError("wlview: %s", err_.c_str());
    return false;
  }
  xdg_surface_add_listener(xdgSurface_, &kXdgSurfaceListener, this);

  toplevel_ = xdg_surface_get_toplevel(xdgSurface_);
  if (!toplevel_) {
    err_ = "xdg_surface_get_toplevel failed";
    logError("wlview: %s", err_.c_str());
    return false;
  }
  xdg_toplevel_add_listener(toplevel_, &kToplevelListener, this);
  xdg_toplevel_set_title(toplevel_, title ? title : "bili-manga");
  xdg_toplevel_set_app_id(toplevel_, "bili-manga");
  wl_output* target = nullptr;
  if (outputIndex >= 0 && outputIndex < (int)outputs_.size()) target = outputs_[(size_t)outputIndex];
  logInfo("wlview: %d output(s), fullscreen on #%d", (int)outputs_.size(), outputIndex);
  xdg_toplevel_set_fullscreen(toplevel_, target);
  if (surface_) wl_surface_set_buffer_scale(surface_, 1);
  if (xdgSurface_) xdg_surface_set_window_geometry(xdgSurface_, 0, 0, w, h);

  wl_surface_commit(surface_);
  // 多跑几轮 roundtrip，把 xdg_toplevel.configure 给出的真实尺寸拿到手；
  // 合成器（Weston）会按它自己的输出布局决定窗口多大，猜出来的值一定偏。
  wl_display_roundtrip(display_);
  wl_display_roundtrip(display_);
  wl_display_roundtrip(display_);
  if (pendingW_ > 0 && pendingH_ > 0) {
    w = pendingW_;
    h = pendingH_;
    logInfo("wlview: configure size %dx%d", w, h);
  } else {
    logWarn("wlview: no configure size, using %dx%d", w, h);
  }

  if (!createBuffers(w, h)) {
    logError("wlview: %s", err_.c_str());
    return false;
  }

  ok_ = true;
  logInfo("wlview: shm surface ready %dx%d", w, h);
  return true;
}

void WlView::present(const void* argb, int w, int h) {
  if (!ok_ || closed_) return;
  if (w != bufW_ || h != bufH_) return;

  int slot = -1;
  for (int i = 0; i < 2; ++i) {
    if (!busy_[i]) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    // 两个 buffer 都还在合成器手里：先把积压事件处理掉（release 就在里面），再试一次。
    // 这里必须阻塞等一小会儿——非阻塞地丢帧会让"按了键但画面不动"，
    // 用户看到的就是方向键响应极慢。16ms 约等于一帧，最多等两轮。
    for (int attempt = 0; attempt < 2 && slot < 0; ++attempt) {
      pump(16);
      for (int i = 0; i < 2; ++i) {
        if (!busy_[i]) {
          slot = i;
          break;
        }
      }
    }
  }
  if (slot < 0) {
    static int dropped = 0;
    if (++dropped <= 3) logWarn("wlview: no free buffer, dropped frame %d", dropped);
    return;
  }

  memcpy(bufferData_[(size_t)slot], argb, (size_t)w * (size_t)h * 4u);
  busy_[slot] = 1;

  if (xdgSurface_) xdg_surface_set_window_geometry(xdgSurface_, 0, 0, w, h);
  wl_surface_set_buffer_scale(surface_, 1);
  wl_surface_attach(surface_, buffers_[(size_t)slot], 0, 0);
  wl_surface_damage_buffer(surface_, 0, 0, w, h);
  wl_surface_commit(surface_);
  wl_display_flush(display_);
}

bool WlView::pump(int timeoutMs) {
  if (!display_) return false;
  // 必须真正从 socket 读事件：只用 dispatch_pending 拿不到新事件，
  // 于是 wl_buffer.release 永远不来、busy_ 永远不清零，画面就冻在第一帧。
  while (wl_display_prepare_read(display_) != 0) {
    if (wl_display_dispatch_pending(display_) < 0) {
      closed_ = true;
      return false;
    }
  }
  wl_display_flush(display_);
  struct pollfd pfd {};
  pfd.fd = wl_display_get_fd(display_);
  pfd.events = POLLIN;
  if (poll(&pfd, 1, timeoutMs) > 0) {
    if (wl_display_read_events(display_) < 0) {
      closed_ = true;
      return false;
    }
  } else {
    wl_display_cancel_read(display_);
  }
  if (wl_display_dispatch_pending(display_) < 0) {
    closed_ = true;
    return false;
  }
  return !closed_;
}

}  // namespace fq
