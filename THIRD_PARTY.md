# Third-party material in MoonBass

MoonBass's own code and artwork are original to this repository. The borrowed pieces are:

- **CLAP headers** (`third_party/clap/include/`): the C Lever Audio Plug-in API by Alexandre Bique, MIT
  License. Licence text: [third_party/clap/LICENSE](third_party/clap/LICENSE) (in the SP-16 ZIP: `licenses/MIT-CLAP.txt`).
- **Departure Mono** by Helena Zhang: the interface glyphs in `src/ui/font.h` are taken from this font,
  under the SIL Open Font License 1.1. Licence text: [licenses/OFL-departure-mono.txt](licenses/OFL-departure-mono.txt).
- **Melodee's plug-in screen header** (`src/melodee_screen.h`): copied from Melodee / hdslaveOS, MIT
  licensed so that any plug-in may copy it; the SPDX notice is at the top of the header itself.
- **SP-16 screen extension headers** (`third_party/sp16plugins/sixteen/screen.h` for `org.sixteen.screen/2`,
  `screen-v1.h` for `org.sixteen.screen/1`): copied unchanged from sp16plugins 0.2 (`7e9603d`), MIT License. Licence
  texts: [licenses/MIT-sp16plugins.txt](licenses/MIT-sp16plugins.txt) and
  [licenses/MIT-freesp16-sdk.txt](licenses/MIT-freesp16-sdk.txt).
- **Barlow SemiBold** by the Barlow Project Authors (`assets/fonts/Barlow-SemiBold.ttf`): the SP-16 page's glyphs in
  `src/ui/sp16_font.h` are made from it by `tools/sp16_font.py`, under the SIL Open Font License 1.1. Licence text:
  [licenses/OFL-barlow.txt](licenses/OFL-barlow.txt).
- **GCC runtime libraries** (libgcc and libstdc++), linked into the plug-in binaries: GPL v3 with the GCC Runtime
  Library Exception. Licence texts: [licenses/GPL-3.0.txt](licenses/GPL-3.0.txt) and
  [licenses/GCC-runtime-exception.txt](licenses/GCC-runtime-exception.txt).
