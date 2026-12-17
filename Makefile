# Makefile - build UnSpike into dist/ (GNU make, from Git Bash or MSYS2).
#
#   make            build unspike.exe, unspike-launcher.exe, unspike-vpx.dll, unspike-dof.exe,
#                   register-vpx.exe, copy them into dist/
#   make guest      rebuild the ARM guest libraries (hwshim, GL bridge) into dist/
#   make full       everything: exes, guest libraries, licences, README
#                   (tools/make-dist.sh; dist's roms, nvram, config and logs are kept)
#   make zip        build the exes, then pack the program into release/UnSpike-<version>.zip
#                   (tools/make-zip.sh; the guest libraries and DLLs come from dist/:
#                   make full zip rebuilds everything first)
#   make clean      clean the build dir
#
# The dependencies' paths are machine-specific: set them in local.mk
# (git-ignored, read if present) or on the command line (make BUILD=...).
# Windows paths with forward slashes and no spaces, e.g. C:/work/dynarmic.
#
#   BUILD     cmake build dir (Ninja, RelWithDebInfo)
#   DYNARMIC  dynarmic checkout (Vita3K/dynarmic): unspike.exe
#   DYNARMIC_AZAHAR  optional: Azahar's dynarmic checkout (azahar-emu/dynarmic,
#             cloned with --recursive): also builds unspike-azahar.exe
#   BOOST     Boost headers (the boost_1_xx_x folder)
#   LLVM      LLVM with clang and lld, for the guest libraries
#   SYSROOT   holds the card's libc.so.6, libdl.so.2, libgcc_s.so.1 in lib/
#   VPX       spike2-vpx checkout
#   OVERLAY   where the guest libraries are built
#   ANGLE     holds ANGLE's libEGL.dll and libGLESv2.dll
#   FFMPEG    LGPL FFmpeg prefix (include/ and static lib/), linked into unspike.exe
#   DIST      the UnSpike folder

-include local.mk

BUILD ?= build
DYNARMIC ?=
DYNARMIC_AZAHAR ?=
BOOST ?=
LLVM ?=
SYSROOT ?=
VPX ?=
OVERLAY ?= $(BUILD)/guest
ANGLE ?= $(BUILD)
FFMPEG ?=
DIST ?= dist
RELEASE ?= release

# cmd.exe takes Windows paths as they are: no MSYS path conversion
MSVC = MSYS2_ARG_CONV_EXCL='*' DYNARMIC_AZAHAR='$(DYNARMIC_AZAHAR)' FFMPEG='$(FFMPEG)' cmd.exe /c "tools\\msvc-build.cmd $(BUILD) $(DYNARMIC) $(BOOST) $(1)"

.PHONY: all exe guest full zip clean check-idle check-exe check-guest

all: exe
	@mkdir -p $(DIST)
	cp $(BUILD)/unspike.exe $(BUILD)/unspike-launcher.exe $(BUILD)/unspike-vpx.dll $(BUILD)/unspike-dof.exe $(BUILD)/register-vpx.exe $(DIST)/
	@if [ -n "$(DYNARMIC_AZAHAR)" ]; then cp $(BUILD)/unspike-azahar.exe $(DIST)/ && echo "dist updated: $(DIST)/unspike-azahar.exe"; fi
	@echo "dist updated: $(DIST)/unspike.exe, unspike-launcher.exe, unspike-vpx.dll, unspike-dof.exe, register-vpx.exe"

# an exe in use cannot be replaced: the game and the launcher must be closed
check-idle:
	@if tasklist 2>/dev/null | grep -qi '^unspike'; then \
	    echo "UnSpike is running: close the game and the launcher, then run make again" >&2; exit 1; fi

check-exe:
	@test -n "$(DYNARMIC)" -a -n "$(BOOST)" -a -n "$(FFMPEG)" || \
	    { echo "set DYNARMIC, BOOST and FFMPEG (in local.mk, or make DYNARMIC=... BOOST=... FFMPEG=...)" >&2; exit 1; }

check-guest:
	@test -n "$(LLVM)" -a -n "$(SYSROOT)" -a -n "$(VPX)" || \
	    { echo "set LLVM, SYSROOT and VPX (in local.mk)" >&2; exit 1; }

exe: check-idle check-exe
	$(call MSVC)

guest: check-idle check-guest
	bash tools/build-guest.sh $(VPX)/tools/spike2_emu $(LLVM) $(SYSROOT) $(OVERLAY)
	@mkdir -p $(DIST)/runtime/guest
	cp -r $(OVERLAY)/lib $(OVERLAY)/gl $(OVERLAY)/sw $(DIST)/runtime/guest/

full: exe guest
	DYNARMIC_AZAHAR=$(DYNARMIC_AZAHAR) bash tools/make-dist.sh $(BUILD) $(OVERLAY) $(ANGLE) $(DYNARMIC) $(VPX) $(DIST)

zip: all
	bash tools/make-zip.sh $(BUILD) $(DIST) $(RELEASE)

clean: check-exe
	$(call MSVC,clean)
