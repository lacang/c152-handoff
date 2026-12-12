# Same desktop entry point as M5Stack's examples/PlatformIO_SDL.
M5 ?= ../components/M5GFX
G := $(M5)/src
SDL_CFLAGS ?= $(shell sdl2-config --cflags)
SDL_LIBS ?= $(shell sdl2-config --libs)
CPPFLAGS += -I$(G) -I../main $(SDL_CFLAGS) -DLGFX_SDL -DM5GFX_BOARD=board_M5CoreP4X
CXXFLAGS += -std=c++17 -O2 -ffunction-sections -fdata-sections -MMD -MP
CFLAGS += -O1 -ffunction-sections -fdata-sections -MMD -MP
VPATH = .:../main:$(G):$(G)/lgfx/v1:$(G)/lgfx/v1/panel:$(G)/lgfx/utility:$(G)/lgfx/Fonts/efont:$(G)/lgfx/Fonts/IPA:$(M5)/examples/PlatformIO_SDL/src
SRC := M5GFX lgfx_v1 lgfx_v1_panel lgfx_v1_touch lgfx_v1_platforms LGFXBase lgfx_fonts Panel_M5HDMI lgfx_miniz lgfx_pngle lgfx_qoi lgfx_qrcode lgfx_tjpgd lgfx_efont_cn lgfx_efont_ja lgfx_efont_tw lgfx_efont_kr lgfx_font_japan sdl_main native orbit
OBJ := $(addprefix obj/,$(addsuffix .o,$(SRC)))
ifeq ($(shell uname),Darwin)
 LDFLAGS += -Wl,-dead_strip
else
 LDFLAGS += -Wl,--gc-sections
endif
orbit-sim: $(OBJ)
	$(CXX) $^ $(LDFLAGS) $(SDL_LIBS) -pthread -o $@
obj/%.o: %.cpp
	@mkdir -p obj
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
obj/%.o: %.c
	@mkdir -p obj
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
-include $(OBJ:.o=.d)
