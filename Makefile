# Makefile — Wolfenstein 3D for the NEC PC-FX (V810 + KING/HuC6272).
#
# Engine: Wolf4SDL-derived core (src/) compiled little-endian for the V810.
# Platform backend: platform/ (KING video, VCE palette, FX-Pad, CD hooks) —
# vendored/adapted from ../../doom-pcfx/platform, same triple-buffer KRAM
# model, VDC-tile HUD and VDC hardware-sprite weapon.
#
# Toolchain: /opt/v810-gcc (GCC 4.9.4 v810) + libpcfx + pcfx-cdlink.

V810      ?= /opt/v810-gcc
TOP_MAKEFILE := $(firstword $(MAKEFILE_LIST))
# make predefines CC=cc, so ?= can't be used; Makefile.pcfx_llvm overrides it.
ifeq ($(origin CC),default)
CC        := $(V810)/bin/v810-gcc
endif
# Assembler driver for the hand-written .S files (always the GCC toolchain).
ASCC      ?= $(V810)/bin/v810-gcc
LD        := $(V810)/bin/v810-ld
OBJCOPY   := $(V810)/bin/v810-objcopy
CDLINK    ?= ./tools/pcfxtools/pcfx-cdlink

TARGET    := wolf_pcfx
OBJDIR    ?= build

LIBPCFX   ?= ../../libpcfx
INCLUDES  := -Iinclude -Iplatform -Isrc -Isrc/generated \
             -I$(LIBPCFX)/include \
             -I$(V810)/include -I$(V810)/v810/include

# BENCH=1: skip title/menu, boot straight into E1M1 gameplay (see
# WOLF_PCFX_BENCH_MAP1 in src/wl_main.c) -- dev/benchmark-only, off by
# default so normal builds are unaffected.
BENCH     ?= 0
OPT       ?= -O2
POSTCC    ?=
ARCHFLAGS ?= -mv810 -mno-prolog-function -msda=0
CFLAGS    := $(OPT) -fomit-frame-pointer -fno-builtin -ffunction-sections \
             -fdata-sections -std=gnu99 $(ARCHFLAGS) -w \
             -MMD -MP $(INCLUDES) \
             $(if $(wildcard src/generated/lbas.h),-DHAVE_GENERATED_LBAS,) \
             $(if $(wildcard src/generated/cdda_tracks.h),-DHAVE_CDDA_TRACKS,) \
             $(if $(filter 1,$(BENCH)),-DWOLF_PCFX_BENCH_MAP1,) \
             $(EXTRA)

ASFLAGS   ?= -O2 -ffunction-sections -fdata-sections -mv810 -mno-prolog-function -msda=0 -w \
             -MMD -MP $(INCLUDES) $(EXTRA)

LDSCRIPT  ?= platform/pcfx_hot.ld
LDFLAGS   := -L$(LIBPCFX) \
             -L$(V810)/lib -L$(V810)/v810/lib -L$(V810)/lib/gcc/v810/4.9.4 \
             -T $(LDSCRIPT) \
             $(V810)/v810/lib/crt0.o --gc-sections
LIBS      := -lpcfx -lm -lc -lsim -lgcc -lm -lgcc

# Generated VDC weapon-sprite tables and VDC BG font tiles (built by tools/,
# same pattern as doom-pcfx's gen_pcfx_weapons.py / gen_pcfx_font.py).
WEP_C     := src/generated/pcfx_weapons.c
FONT_C    := src/generated/pcfx_font.c
PALETTE_C := src/generated/wolf_palette.c
CSRC      := $(sort $(wildcard src/*.c)) $(sort $(wildcard platform/*.c)) $(WEP_C) $(FONT_C) $(PALETTE_C)
ASRC      := $(sort $(wildcard platform/*.S))
OBJ       := $(patsubst %.c,$(OBJDIR)/%.o,$(CSRC)) $(patsubst %.S,$(OBJDIR)/%.o,$(ASRC))

ELF       := $(OBJDIR)/$(TARGET).elf
BIN       := $(TARGET).bin
MAP       := $(OBJDIR)/$(TARGET).map

.PHONY: all cd zip clean
all: cd

# Flag stamp: BENCH=1 and EXTRA=... change CFLAGS without changing any source
# file's timestamp, so plain make would happily relink stale objects built with
# the OTHER flags -- which silently invalidates every A/B measurement made off
# that image (this has bitten benchmark passes before). Every object depends on
# a stamp file holding the current CFLAGS, rewritten only when they differ, so
# changing BENCH/EXTRA forces the rebuild it implies and repeating a build with
# unchanged flags stays incremental.
FLAGSTAMP := $(OBJDIR)/.cflags
$(shell mkdir -p $(OBJDIR); \
        [ "$$(cat $(FLAGSTAMP) 2>/dev/null)" = "$(CFLAGS)" ] || \
        printf '%s' "$(CFLAGS)" > $(FLAGSTAMP))

$(OBJDIR)/platform/wolf_save.o: CFLAGS := $(patsubst -O2,-Os,$(CFLAGS))
$(OBJDIR)/src/wl_menu.o: CFLAGS := $(patsubst -O2,-Os,$(CFLAGS))
$(OBJDIR)/src/wl_text.o: CFLAGS := $(patsubst -O2,-Os,$(CFLAGS))
$(OBJDIR)/src/wl_debug.o: CFLAGS := $(patsubst -O2,-Os,$(CFLAGS))
$(OBJDIR)/%.o: %.c $(FLAGSTAMP)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
	$(POSTCC)

$(OBJDIR)/%.o: %.S $(FLAGSTAMP)
	@mkdir -p $(dir $@)
	$(ASCC) $(ASFLAGS) -c $< -o $@

# --- WL6 asset pipeline -------------------------------------------------------
# Original Wolf3D v1.4 data (../*.WL6) baked into a boot pack (resident
# UI: font, menu pics, status bar) plus one contiguous map-pack blob per level
# (geometry + used wall textures + used sprites), mirroring doom-pcfx's
# tools/gen_pcfx_packs.py PSX-Doom-style layout. See tools/wolf_assets.py.
WL6_DIR      ?= ..
GAMEPAL      ?= $(WL6_DIR)/Wolf4SDL/wolfpal.inc
BOOTPACK_BIN     := src/generated/wolf_bootpack.bin
MAPPACKS_BIN     := src/generated/wolf_mappacks.bin
PALETTE_H        := src/generated/wolf_palette.h
VSWAP_LAYOUT_H   := src/generated/wolf_vswap_layout.h

JAG_HUD_PNG      := assets/jaguar/HUD.png
JAG_WEAPONS_PNG  := assets/jaguar/weapons.png

# The Jaguar sheets were ripped from the Atari Jaguar cartridge: id Software's
# artwork, which this port does not redistribute.  A checkout therefore has
# no Jaguar art and the rule below explains how to supply your own copy (or
# use webeditor/server.py, which extracts the HUD sheet straight out of the
# cartridge image).
$(JAG_HUD_PNG) $(JAG_WEAPONS_PNG):
	@echo "ERROR: the Jaguar artwork ($(JAG_HUD_PNG) / $(JAG_WEAPONS_PNG)) is missing."
	@echo "  Those sheets were ripped from the Atari Jaguar cartridge and are"
	@echo "  id Software's data, so they are not shipped with this port."
	@echo "  Supply your own copy:"
	@echo "    - put the files under assets/jaguar/, or"
	@echo "    - build with 'make JAG_HUD_PNG=... JAG_WEAPONS_PNG=...', or"
	@echo "    - use the web editor (webeditor/server.py): it extracts the HUD"
	@echo "      sheet straight out of the Jaguar cartridge image."
	@false

$(BOOTPACK_BIN) $(MAPPACKS_BIN) $(PALETTE_H) $(VSWAP_LAYOUT_H): tools/wolf_assets.py tools/wolf_jag_hud.py $(JAG_HUD_PNG)
	@mkdir -p src/generated generated
	python3 tools/wolf_assets.py --wl6dir $(WL6_DIR) \
	  --bootpack $(BOOTPACK_BIN) --mappacks $(MAPPACKS_BIN) --palette $(PALETTE_H) \
	  --hud-png $(JAG_HUD_PNG)

$(OBJDIR)/platform/pcfx_mappack.o: $(PALETTE_H)
$(OBJDIR)/src/id_ca.o: $(VSWAP_LAYOUT_H)
$(OBJDIR)/src/id_pm.o: $(VSWAP_LAYOUT_H)

# RAINBOW floor/ceiling asset: a tiny static palettized-RLE stream, CD-DMA'd
# into KRAM once at boot so the 3D renderer's floor/ceiling stop costing
# per-column KING KRAM writes (see tools/gen_rainbow_floor.py, platform/
# wolf_video.c's rainbow_* functions, src/wl_draw.c's KingClear()). Not
# linked into the program -- like wolf_bootpack.bin/wolf_mappacks.bin, it's a
# CD `append` asset read by LBA (src/generated/lbas.h).
RAINBOW_FLOOR_BIN := src/generated/wolf_rainbow_floor.bin
RAINBOW_FLOOR_H   := src/generated/wolf_rainbow_floor.h
$(RAINBOW_FLOOR_BIN) $(RAINBOW_FLOOR_H): tools/gen_rainbow_floor.py
	@mkdir -p src/generated
	python3 tools/gen_rainbow_floor.py --out-bin $(RAINBOW_FLOOR_BIN) --out-h $(RAINBOW_FLOOR_H)

# Title screen: assets/other/title.png baked to raw KING 64K-colour (Y8U4V4)
# pixels (tools/gen_wolf_title.py) -- the one screen that shows full RGB
# instead of the 256-colour VGA-derived palette, via a temporary BG0 mode
# switch (platform/wolf_video.c's WV_TitleShow/WV_TitleHide). Like the RAINBOW
# stream and the SFX bank, it's a CD `append` asset read by LBA, not linked in.
TITLE_PNG := assets/other/title.png
TITLE_BIN := src/generated/wolf_title.bin
TITLE_H   := src/generated/wolf_title.h
$(TITLE_BIN) $(TITLE_H): tools/gen_wolf_title.py $(TITLE_PNG)
	@mkdir -p src/generated
	python3 tools/gen_wolf_title.py --png $(TITLE_PNG) \
	  --out-h $(TITLE_H) --out-bin $(TITLE_BIN)

$(OBJDIR)/platform/wolf_video.o: $(RAINBOW_FLOOR_H) $(TITLE_H)

# KING ADPCM sound-effect bank: VSWAP.WL6's 46 digitized sounds resampled to
# 8 kHz and encoded to 4-bit ADPCM (tools/gen_wolf_sfx.py), ~232 KB. Like the
# packs and the RAINBOW stream it is a CD `append` asset read by LBA, not
# linked into the RAM image -- 232 KB of .rodata is not something the V810's
# 2 MB can spare. platform/wolf_sound.c DMAs it into KRAM page 1 at startup.
SFX_BIN := src/generated/wolf_sfx.bin
SFX_H   := src/generated/wolf_sfx.h
$(SFX_BIN) $(SFX_H): tools/gen_wolf_sfx.py tools/wolf_formats.py
	@mkdir -p src/generated
	python3 tools/gen_wolf_sfx.py --wl6dir $(WL6_DIR) \
	  --out-h $(SFX_H) --out-bin $(SFX_BIN)

$(OBJDIR)/platform/wolf_sound.o: $(SFX_H)

# CD-DA music: cdlink converts every ../Music/Song*.wav to a raw audio track
# and emits src/generated/cdda_tracks.h (CDDA_TRACK_SONGnn per stem, see the
# `cddadir`/`cddaheader` lines in cdlink.txt). src/id_sd.c looks tracks up by
# name, so cdlink's alphabetical track assignment doesn't need to match the
# in-game level order.
CDDA_DIR  := ../Music
CDDA_WAVS := $(sort $(wildcard $(CDDA_DIR)/*.wav))
CDDA_H    := src/generated/cdda_tracks.h
$(OBJDIR)/src/id_sd.o: $(if $(wildcard $(CDDA_H)),$(CDDA_H),)

# VDC weapon sprite tables (from VSWAP sprite chunks) and VDC BG font tiles
# (from VGAGRAPH font chunks) — same combined-nibble format as doom-pcfx.
WEP_H := src/generated/pcfx_weapons.h
$(WEP_C) $(WEP_H): tools/gen_wolf_weapons.py tools/lz4_block.py $(JAG_WEAPONS_PNG)
	@mkdir -p src/generated
	python3 tools/gen_wolf_weapons.py --sheet $(JAG_WEAPONS_PNG) \
	  --wl6dir $(WL6_DIR) --out src/generated

FONT_H := src/generated/pcfx_font.h
$(FONT_C) $(FONT_H): tools/gen_wolf_font.py
	@mkdir -p src/generated
	python3 tools/gen_wolf_font.py --wl6dir $(WL6_DIR) --out src/generated

$(OBJDIR)/platform/pcfx_weapon.o: $(WEP_H)
$(OBJDIR)/platform/pcfx_text.o: $(FONT_H)
$(OBJDIR)/src/generated/pcfx_weapons.o: $(WEP_H)

$(CDLINK): tools/pcfxtools/pcfx-cdlink.c tools/pcfxtools/boot.h
	$(MAKE) -C tools/pcfxtools

$(ELF): $(OBJ) $(LDSCRIPT)
	$(LD) $(LDFLAGS) $(OBJ) $(LIBS) -o $@ -Map $(MAP)

$(BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@

out.bin: $(BIN)
	cp $(BIN) out.bin

# Two-pass CD link: pcfx_mappack.c's LBA reads (BINARY_LBA_SRC_..._BIN) only
# get the real values when compiled with -DHAVE_GENERATED_LBAS, which the
# CFLAGS rule above gates on src/generated/lbas.h already existing on disk.
# On a clean build lbas.h doesn't exist yet, so pass 1 compiles it with the
# placeholder LBAs (1400/1500), links, and cdlink emits the REAL lbas.h --
# too late for that already-built object. Force a pass-2 rebuild of just the
# LBA-dependent object (and the binary/link steps downstream of it) so the
# final disc image actually reads the map packs from the right sector
# (mirrors doom-pcfx's Makefile `cd` target, see its two-pass comment).
cd: out.bin cdlink.txt $(CDLINK) $(BOOTPACK_BIN) $(MAPPACKS_BIN) $(RAINBOW_FLOOR_BIN) $(SFX_BIN) $(TITLE_BIN) $(CDDA_WAVS)
	$(CDLINK) cdlink.txt $(TARGET)
	rm -f $(OBJDIR)/platform/pcfx_mappack.o $(OBJDIR)/platform/wolf_video.o \
	      $(OBJDIR)/platform/wolf_sound.o $(OBJDIR)/src/id_sd.o out.bin $(BIN)
	$(MAKE) -f $(TOP_MAKEFILE) out.bin
	$(CDLINK) cdlink.txt $(TARGET)
	@echo "built $(TARGET).cue / $(TARGET).bin  (program $$(stat -c%s $(BIN)) bytes, $(words $(CDDA_WAVS)) CD-DA tracks)"

zip: cd
	zip $(TARGET).zip $(TARGET).cue $(TARGET).bin $(TARGET)_t01.bin $(TARGET)_SONG*.bin
	@echo "created $(TARGET).zip"

# The stripped base image: the finished disc with every piece of id Software's
# data taken out (the boot pack, the map packs, the sound-effect bank, the
# Jaguar weapon sprites and the palette) and a manifest recording where they
# were.  The title screen and the ROM code stay.  The web editor takes this
# image, regenerates the resources from the user's own copies of the game data
# and patches them back in, so the port never has to ship id's data.
#
# It lives next to the web editor, which is what builds discs from it.
BASE_BIN := webeditor/wolf_pcfx_base.bin
base: cd
	python3 tools/make_base_image.py --bin $(TARGET).bin --out $(BASE_BIN) \
	  --bootpack src/generated/wolf_bootpack.bin \
	  --mappacks src/generated/wolf_mappacks.bin \
	  --sfx src/generated/wolf_sfx.bin \
	  --weapons src/generated/pcfx_weapons.c \
	  --palette src/generated/wolf_palette.c --gamepal $(GAMEPAL)
	@echo "created $(BASE_BIN)"

clean:
	rm -rf $(OBJDIR) out.bin $(BIN) $(TARGET).cue $(TARGET).bin src/generated $(TARGET)_t*.bin
	$(MAKE) -C tools/pcfxtools clean

-include $(OBJ:.o=.d)
