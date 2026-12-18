# MoonBass: a CLAP kick drum synthesizer for the Akai MPC Sample (64-bit ARM Linux, Cortex-A55).
# Build inside a Linux arm64 image with ./build.sh, which runs `make all test`.
#   make            build/MoonBass.clap
#   make test       the tests against the built plug-in (tests/host.cpp) and the sound's fingerprint
#                   (tests/fingerprint.cpp: the output to the bit, against tests/fingerprint.txt)
#   make bench      build/bench: renders a busy pattern; tools/bench.sh counts its instructions
#   make page       build/page: the Orbital Impact page outside a host (renders a hit's frames; tools/bench.sh
#                   counts a frame's instructions)
#   make sanitize   the unit and host tests against a build with AddressSanitizer and UBSan
#   make sp16 ...   the SP-16 edition (below)
# The host test also loads build/test/MoonBass-loadhook.clap, the plug-in with a test hook in its loads (never shipped;
# kept out of build/ itself, where the shipped .clap is the only one).
CXX ?= g++
OUT := build
WARN := -Wall -Wextra -Werror
# The MPC's cores. -ffp-contract=fast lets the compiler fuse multiply-adds; nothing here relies on IEEE errno,
# traps or exceptions.
OPT := -O3 -mcpu=cortex-a55 -ffp-contract=fast -fno-math-errno -fno-trapping-math
CXXFLAGS := -std=c++17 $(OPT) $(WARN) -fno-exceptions -fno-rtti -fvisibility=hidden -fPIC -Ithird_party/clap/include -Isrc
# Only clap_entry is exported; libstdc++ and libgcc are linked in so the MPC needs nothing beyond libc and libm. -s
# leaves out the symbol table (the code is the same; the exported clap_entry stays).
LDFLAGS := -shared -s -static-libgcc -static-libstdc++ -Wl,--gc-sections -Wl,-z,now -Wl,-O1 -Wl,--version-script=src/exports.map

SOURCES := src/moonbass.cpp
HEADERS := $(wildcard src/*.h src/ui/*.h)

.PHONY: all test bench page clean fingerprint-update sanitize
all: $(OUT)/MoonBass.clap

$(OUT)/MoonBass.clap: $(SOURCES) $(HEADERS) src/exports.map Makefile
	@mkdir -p $(OUT)
	$(CXX) $(CXXFLAGS) $(SOURCES) $(LDFLAGS) -o $@

# The same plug-in with a hook at each step of a load (HDSLAVE_LOAD_HOOK), for one host test only: never shipped.
$(OUT)/test/MoonBass-loadhook.clap: $(SOURCES) $(HEADERS) src/exports.map Makefile
	@mkdir -p $(OUT)/test
	$(CXX) $(CXXFLAGS) -DHDSLAVE_LOAD_HOOK $(SOURCES) $(LDFLAGS) -o $@

$(OUT)/host: tests/host.cpp tests/wav.h src/melodee_screen.h Makefile
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 -O2 $(WARN) -Ithird_party/clap/include tests/host.cpp -ldl -o $@

$(OUT)/fingerprint: tests/fingerprint.cpp tests/fingerprint_scenarios.h Makefile
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 -O2 $(WARN) -Ithird_party/clap/include tests/fingerprint.cpp -ldl -o $@

# Engine-level checks (tests/unit.cpp), built with the shipped OPT flags as the bench is.
$(OUT)/unit: tests/unit.cpp src/engine.h src/params.h Makefile
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 $(OPT) $(WARN) -fno-exceptions -fno-rtti -Isrc tests/unit.cpp -o $@

test: $(OUT)/MoonBass.clap $(OUT)/test/MoonBass-loadhook.clap $(OUT)/host $(OUT)/fingerprint $(OUT)/unit $(OUT)/page
	$(OUT)/host $(OUT)/MoonBass.clap $(OUT) $(OUT)/test/MoonBass-loadhook.clap
	$(OUT)/unit
	$(OUT)/page check
	$(OUT)/fingerprint $(OUT)/MoonBass.clap tests/fingerprint.txt > /dev/null

# The sound's hashes after a change meant to change the sound (see tests/fingerprint.cpp).
fingerprint-update: $(OUT)/MoonBass.clap $(OUT)/fingerprint
	$(OUT)/fingerprint $(OUT)/MoonBass.clap > tests/fingerprint.txt

# The unit and host tests against a build with AddressSanitizer and UBSan (any error stops it), in build/san/.
SAN := -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g -O1
sanitize: $(SOURCES) $(HEADERS) tests/host.cpp tests/unit.cpp tests/page.cpp tests/wav.h src/melodee_screen.h Makefile
	@mkdir -p $(OUT)/san
	$(CXX) -std=c++17 $(SAN) -mcpu=cortex-a55 $(WARN) -fPIC -shared -Ithird_party/clap/include -Isrc $(SOURCES) -o $(OUT)/san/MoonBass.clap
	$(CXX) -std=c++17 $(SAN) -mcpu=cortex-a55 $(WARN) -fPIC -shared -Ithird_party/clap/include -Isrc -DHDSLAVE_LOAD_HOOK $(SOURCES) -o $(OUT)/san/MoonBass-loadhook.clap
	$(CXX) -std=c++17 $(SAN) $(WARN) -fno-exceptions -fno-rtti -Isrc tests/unit.cpp -o $(OUT)/san/unit
	$(CXX) -std=c++17 $(SAN) $(WARN) -Ithird_party/clap/include tests/host.cpp -ldl -o $(OUT)/san/host
	$(CXX) -std=c++17 $(SAN) $(WARN) -fno-exceptions -fno-rtti -Isrc tests/page.cpp -o $(OUT)/san/page
	$(OUT)/san/host $(OUT)/san/MoonBass.clap $(OUT)/san $(OUT)/san/MoonBass-loadhook.clap
	$(OUT)/san/unit
	$(OUT)/san/page check

$(OUT)/bench: tests/bench.cpp $(SOURCES) $(HEADERS) Makefile
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 $(OPT) $(WARN) -g -Ithird_party/clap/include -Isrc tests/bench.cpp -o $@

bench: $(OUT)/bench

$(OUT)/page: tests/page.cpp $(HEADERS) Makefile
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 $(OPT) $(WARN) -g -fno-exceptions -fno-rtti -Isrc tests/page.cpp -o $@

page: $(OUT)/page

# --- The SP-16 edition --------------------------------------------------------------------------------------------
# The same sources for the Pioneer TORAIZ SP-16 (32-bit ARM, Cortex-A9 with NEON, glibc 2.13), with its own page
# (src/screen_sp16.h, org.sixteen.screen/2 and /1), remote-controls pages and a timer: MOONBASS_SP16. Built in the
# sp16plugins toolchain image, for example
#   MOONBASS_IMAGE=sp16-toolchain:gcc11-egl ./build.sh -j2 sp16-test sp16-preview
#   make sp16           build/MoonBass-sp16.clap (installed on the unit as Plugins/MoonBass.clap)
#   make sp16-test      the glibc check, then under qemu-arm as a Cortex-A9: the host tests (tests/host.cpp), the
#                       engine checks, the SP-16 page and its glue (tests/sp16.cpp, captures in build/sp16/), and the
#                       ARM build's own fingerprint (tests/fingerprint-sp16.txt: another compiler, other bits)
#   make sp16-preview   an arm64 Linux copy for DriftOS's Mac preview: build/preview/data/driftos/Plugins/MoonBass.clap
#   make sp16-fingerprint-update   tests/fingerprint-sp16.txt from the ARM build, after a change meant to change the sound
SP16_VERSION := 0.2.2-sp16.3
SP16_CXX ?= arm-linux-gnueabi-g++
SP16_OPT := -O3 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -ffp-contract=fast -fno-math-errno -fno-trapping-math
SP16_FLAGS := -DMOONBASS_SP16 -DMOONBASS_VERSION='"$(SP16_VERSION)"' -Ithird_party/sp16plugins
SP16_HEADERS := $(HEADERS) $(wildcard third_party/sp16plugins/sixteen/*.h)
SP16_RUN ?= qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot
# The test programs link libstdc++ and libgcc in, as the plug-in does, so they run on the toolchain's glibc 2.13.
SP16_TEST_FLAGS := -std=c++17 -O2 $(WARN) -Wno-psabi -Ithird_party/clap/include -Ithird_party/sp16plugins
SP16_TEST_LINK := -static-libstdc++ -static-libgcc -ldl

.PHONY: sp16 sp16-test sp16-preview sp16-fingerprint-update sp16-sanitize
sp16: $(OUT)/MoonBass-sp16.clap
sp16-preview: $(OUT)/preview/data/driftos/Plugins/MoonBass.clap

$(OUT)/MoonBass-sp16.clap: $(SOURCES) $(SP16_HEADERS) src/exports.map Makefile
	@mkdir -p $(OUT)
	$(SP16_CXX) $(subst $(OPT),$(SP16_OPT),$(CXXFLAGS)) $(SP16_FLAGS) $(SOURCES) $(LDFLAGS) -o $@

$(OUT)/sp16/MoonBass-loadhook.clap: $(SOURCES) $(SP16_HEADERS) src/exports.map Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) $(subst $(OPT),$(SP16_OPT),$(CXXFLAGS)) $(SP16_FLAGS) -DHDSLAVE_LOAD_HOOK $(SOURCES) $(LDFLAGS) -o $@

$(OUT)/preview/data/driftos/Plugins/MoonBass.clap: $(SOURCES) $(SP16_HEADERS) src/exports.map Makefile
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SP16_FLAGS) $(SOURCES) $(LDFLAGS) -o $@

$(OUT)/sp16/host: tests/host.cpp tests/wav.h src/melodee_screen.h Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) $(SP16_TEST_FLAGS) -DMOONBASS_SP16 $< $(SP16_TEST_LINK) -o $@

$(OUT)/sp16/page-test: tests/sp16.cpp tests/png.h Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) $(SP16_TEST_FLAGS) $< $(SP16_TEST_LINK) -o $@

$(OUT)/sp16/fingerprint: tests/fingerprint.cpp tests/fingerprint_scenarios.h Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) $(SP16_TEST_FLAGS) $< $(SP16_TEST_LINK) -o $@

$(OUT)/sp16/unit: tests/unit.cpp src/engine.h src/params.h Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) -std=c++17 $(SP16_OPT) $(WARN) -Wno-psabi -fno-exceptions -fno-rtti -DMOONBASS_SP16 -Isrc $< -static-libstdc++ -static-libgcc -o $@

sp16-test: $(OUT)/MoonBass-sp16.clap $(OUT)/sp16/MoonBass-loadhook.clap $(OUT)/sp16/host $(OUT)/sp16/page-test $(OUT)/sp16/fingerprint $(OUT)/sp16/unit
	sp16-check-glibc $(OUT)/MoonBass-sp16.clap
	$(SP16_RUN) $(OUT)/sp16/host $(OUT)/MoonBass-sp16.clap $(OUT)/sp16 $(OUT)/sp16/MoonBass-loadhook.clap
	$(SP16_RUN) $(OUT)/sp16/unit
	$(SP16_RUN) $(OUT)/sp16/page-test $(OUT)/MoonBass-sp16.clap $(OUT)/sp16
	$(SP16_RUN) $(OUT)/sp16/fingerprint $(OUT)/MoonBass-sp16.clap tests/fingerprint-sp16.txt > /dev/null

sp16-sanitize: $(SOURCES) $(SP16_HEADERS) tests/host.cpp tests/sp16.cpp tests/wav.h tests/png.h src/melodee_screen.h Makefile
	@mkdir -p $(OUT)/sp16/san
	$(CXX) -std=c++17 $(SAN) -mcpu=cortex-a55 $(WARN) -fPIC -shared -Ithird_party/clap/include -Isrc $(SP16_FLAGS) $(SOURCES) -o $(OUT)/sp16/san/MoonBass-sp16.clap
	$(CXX) -std=c++17 $(SAN) -mcpu=cortex-a55 $(WARN) -fPIC -shared -Ithird_party/clap/include -Isrc $(SP16_FLAGS) -DHDSLAVE_LOAD_HOOK $(SOURCES) -o $(OUT)/sp16/san/MoonBass-loadhook.clap
	$(CXX) -std=c++17 $(SAN) $(WARN) -Ithird_party/clap/include -Ithird_party/sp16plugins -DMOONBASS_SP16 tests/host.cpp -ldl -o $(OUT)/sp16/san/host
	$(CXX) -std=c++17 $(SAN) $(WARN) -Ithird_party/clap/include -Ithird_party/sp16plugins tests/sp16.cpp -ldl -o $(OUT)/sp16/san/page-test
	$(OUT)/sp16/san/host $(OUT)/sp16/san/MoonBass-sp16.clap $(OUT)/sp16/san $(OUT)/sp16/san/MoonBass-loadhook.clap
	$(OUT)/sp16/san/page-test $(OUT)/sp16/san/MoonBass-sp16.clap $(OUT)/sp16/san

# The bench (tests/bench.cpp) for the SP-16, with a marker either side of each process call: tools/bench-sp16.sh.
$(OUT)/sp16/bench: tests/bench.cpp $(SOURCES) $(SP16_HEADERS) Makefile
	@mkdir -p $(OUT)/sp16
	$(SP16_CXX) -std=c++17 $(SP16_OPT) $(WARN) -Wno-psabi -fno-exceptions -fno-rtti -no-pie -DMOONBASS_BENCH_MARKERS $(SP16_FLAGS) -Ithird_party/clap/include -Isrc \
		tests/bench.cpp -static-libstdc++ -static-libgcc -o $@

sp16-fingerprint-update: $(OUT)/MoonBass-sp16.clap $(OUT)/sp16/fingerprint
	$(SP16_RUN) $(OUT)/sp16/fingerprint $(OUT)/MoonBass-sp16.clap > tests/fingerprint-sp16.txt

clean:
	rm -rf $(OUT)
