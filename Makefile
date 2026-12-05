# MoonBass: a CLAP kick drum synthesizer for the Akai MPC Sample (64-bit ARM Linux, Cortex-A55).
# Build inside a Linux arm64 image with ./build.sh, which runs `make all test`.
#   make            build/MoonBass.clap
#   make test       the tests against the built plug-in (tests/host.cpp) and the sound's fingerprint
#                   (tests/fingerprint.cpp: the output to the bit, against tests/fingerprint.txt)
#   make bench      build/bench: renders a busy pattern; tools/bench.sh counts its instructions
#   make page       build/page: the Orbital Impact page outside a host (renders a hit's frames; tools/bench.sh
#                   counts a frame's instructions)
#   make sanitize   the unit and host tests against a build with AddressSanitizer and UBSan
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

clean:
	rm -rf $(OUT)
