# MySwitch - MyDouyin's core on the Nintendo Switch, plus a host build for
# development and for the integration test.
#
#   make sim      builds build/host/myswitch (SDL2 + ffmpeg + curl on the host)
#   make test     builds and runs the API integration test against a core
#   make nro      cross-builds myswitch.nro with devkitPro (see Makefile.nro)
#
# The host build finds its libraries where the system puts them; HOSTDEPS
# points at a prefix when the packages were unpacked rather than installed.

CC ?= cc
TARGET := myswitch
BUILD := build
SOURCES := src
SOURCES += third_party
INCLUDES := src third_party
HOSTDEPS ?= $(HOME)/hostdeps

HOST_CFLAGS := -std=gnu11 -O2 -g -D_GNU_SOURCE -MMD -MP
HOST_CFLAGS += $(INCLUDES:%=-I%)
HOST_CFLAGS += $(shell pkg-config --cflags sdl2 2>/dev/null)
HOST_CFLAGS += -I$(HOSTDEPS)/usr/include -I$(HOSTDEPS)/usr/include/x86_64-linux-gnu

HOST_LIBS := $(shell pkg-config --libs sdl2 2>/dev/null)
# /usr/lib first: the ffmpeg runtime libraries are installed system-wide, and
# the dev packages unpacked into HOSTDEPS carry only static archives.
HOST_LIBS += -L/usr/lib/x86_64-linux-gnu
HOST_LIBS += -L$(HOSTDEPS)/usr/lib/x86_64-linux-gnu
HOST_LIBS += -lavformat -lavcodec -lswresample -lswscale -lavutil -lcurl -lSDL2 -lGL -lz -lm -lpthread
HOST_LIBS += -Wl,-rpath,$(HOSTDEPS)/usr/lib/x86_64-linux-gnu

SRC := $(wildcard src/*.c) $(wildcard third_party/*.c)
OBJ := $(SRC:%.c=$(BUILD)/host/%.o)

.PHONY: all sim nro test check-switch clean install

all: sim

sim: $(BUILD)/host/$(TARGET)
	@mkdir -p .myswitch
	@cp -f assets/ui_font.ttf assets/ui_font_cjk.ttf .myswitch/ 2>/dev/null || true
	@echo "built $< — 数据目录 ./.myswitch，核心地址写在 .myswitch/config.json"

$(BUILD)/host/$(TARGET): $(OBJ)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(OBJ) $(HOST_LIBS)

$(BUILD)/host/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) -c -o $@ $<

# --- integration test: drives a real core (see test/run.sh) ---

TEST_SRC := test/api_test.c src/json.c src/util.c src/http.c src/coreapi.c
$(BUILD)/host/api_test: $(TEST_SRC)
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) -o $@ $(TEST_SRC) $(HOST_LIBS)

test: $(BUILD)/host/api_test
	./test/run.sh

# type-check the console-only branches against test/shim/switch.h (declares the
# libnx calls switch/src uses). Not a substitute for `make nro`, which uses the
# real devkitA64 headers.
check-switch:
	@for f in src/*.c; do \
	  $(CC) -fsyntax-only -std=gnu11 -D_GNU_SOURCE -D__SWITCH__ -Isrc -Ithird_party \
	    -Itest/shim $(HOST_CFLAGS) $$f || exit 1; \
	done
	@echo "console branches type-check (libnx shim)"

# --- Nintendo Switch ---

nro:
	$(MAKE) -f Makefile.nro

clean:
	rm -rf $(BUILD) .myswitch
	$(MAKE) -f Makefile.nro clean 2>/dev/null || true

install: $(BUILD)/host/$(TARGET)
	@echo "把 myswitch.nro 放到 SD 卡的 /switch/ 下，把 assets/ 的内容放到 /switch/myswitch/"

-include $(OBJ:.o=.d)
