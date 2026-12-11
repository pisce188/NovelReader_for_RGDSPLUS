# novel_reader —— 多源小说掌机客户端（RG SD Plus 双屏）
# 目标平台：RK3568 aarch64 Linux（静态链接，依赖 ../third_party/prefix）

PREFIX  ?= ../third_party/prefix
CXX     ?= g++
CC      ?= gcc
BUILD   ?= build
TARGET  ?= $(BUILD)/novel_reader

SRC_DIR := src
SRCS := core.cpp http.cpp brightness.cpp sysinfo.cpp storage.cpp catalog.cpp reader.cpp \
        backend.cpp platform.cpp wlview.cpp xdg-shell-protocol.c ui.cpp \
        ime.cpp scenes.cpp reader_scene.cpp main.cpp
OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(patsubst %.cpp,$(BUILD)/obj/%.o,$(SRCS)))

CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wno-unused-parameter -D_REENTRANT -MMD -MP
INCS := -I$(SRC_DIR) -I$(PREFIX)/include -I$(SRC_DIR)/third_party -I$(PREFIX)/include/SDL2 -I$(PREFIX)/include/freetype2
LIBS := -L$(PREFIX)/lib -lSDL2_ttf -lSDL2 -lfreetype -lxkbcommon -lwayland-client -lwayland-cursor -lwayland-egl -lwayland-util -lffi -lssl -lcrypto -lz -lm -ldl -lpthread

STATIC ?= 0
ifeq ($(STATIC),1)
  LIBS += -static
endif

.PHONY: all clean static shot dist
all: $(TARGET)

$(TARGET): $(OBJS) | $(BUILD)
	$(CXX) $(OBJS) $(LIBS) -no-pie -o $@
	@echo "built $@"

$(BUILD)/obj/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) -O2 $(INCS) -MMD -MP -c $< -o $@

$(BUILD)/obj/%.o: $(SRC_DIR)/%.cpp | $(BUILD)/obj
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(EXTRA_CXXFLAGS) $(INCS) -c $< -o $@

$(BUILD) $(BUILD)/obj:
	mkdir -p $@

static:
	$(MAKE) STATIC=1 TARGET=$(BUILD)/novel_reader-static
	cp -f $(BUILD)/novel_reader-static $(BUILD)/novel_reader-static.dbg
	strip -s $(BUILD)/novel_reader-static

# 动态 libc + 静态 SDL（与设备上 FreeManga 的链接方式一致）。
# 全静态时 SDL_CreateRenderer 在 offscreen 驱动下会 SIGSEGV，改用动态 libc 后正常。
mixed:
	$(MAKE) STATIC=0 TARGET=$(BUILD)/novel_reader-mixed
	strip -s $(BUILD)/novel_reader-mixed

# 无头出图（容器内）：SDL dummy 视频 + 软件渲染，帧写到 build/shot.bmp
shot: $(TARGET)
	SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software NOVELDL_ROOT=$(CURDIR) \
	  $(TARGET) --shot $(BUILD)/shot.bmp

clean:
	rm -rf $(BUILD) dist

-include $(OBJS:.o=.d)
