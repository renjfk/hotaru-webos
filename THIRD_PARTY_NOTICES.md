# Third-party notices

Hotaru is licensed under the AGPL-3.0 with an additional permission to link OpenSSL ([LICENSE](LICENSE)). The
release package links the components below statically and carries their full license texts in `licenses/`; in
this repository they come with their sources (the `chiaki-ng-core` submodule, the dependency tarballs
`scripts/core-deps.sh` downloads, LVGL in `third_party/`) or are in [LICENSES/](LICENSES).

| Component | Version | License | Copyright | Text in the package |
| --- | --- | --- | --- | --- |
| [chiaki-ng Core](https://github.com/chiaki-ng/chiaki-ng-core) and bundled dependencies | 4e685d3 | AGPL-3.0-or-later with OpenSSL permission, bundled licenses included | Chiaki and chiaki-ng contributors | licenses/chiaki-core.txt |
| [Zig](https://ziglang.org/) runtime, libc++, libc++abi and libunwind | 0.17.1 | See bundled notices | Zig and LLVM contributors | licenses/core-runtime.txt |
| [LVGL](https://lvgl.io) | 8.3.11 | MIT | 2021 LVGL Kft | `licenses/lvgl.txt` |
| [LodePNG](https://lodev.org/lodepng/) (part of LVGL) | 20201017 | Zlib | 2005-2020 Lode Vandevenne | `licenses/lodepng.txt` |
| [Montserrat](https://github.com/JulietaUla/Montserrat) (LVGL's built-in fonts) | | SIL OFL 1.1 | The Montserrat Project Authors | `licenses/OFL-1.1.txt` |
| [Font Awesome Free](https://fontawesome.com) (LVGL's symbol glyphs; the tile icons in `src/vendor/font_icons_72.c`) | | SIL OFL 1.1 (the font) | Fonticons, Inc. | `licenses/OFL-1.1.txt` |
| [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) | 1.8.0 | MIT | Project Nayuki | `licenses/qrcodegen.txt` |
| [OpenSSL](https://www.openssl.org) | 3.5.10 | Apache-2.0 | The OpenSSL Project Authors | `licenses/core-openssl.txt` |
| [curl](https://curl.se) (libcurl) | 8.24.0 | curl (MIT-style) | 1996-2024 Daniel Stenberg and many contributors | `licenses/core-curl.txt` |
| [json-c](https://github.com/json-c/json-c) | 0.17 | MIT | 2009-2012 Eric Haszlakiewicz; 2004-2005 Metaparadigm Pte Ltd | `licenses/json-c.txt` |
| [Opus](https://opus-codec.org) | 1.4 | BSD-3-Clause | 2001-2011 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin and others | `licenses/opus.txt` |
Not part of the package: SDL2 and NDL DirectMedia are the TV's own libraries, linked dynamically.

The console and controller illustrations are original drawings made for this project
([design/menu/art](design/menu/art/README.md)).
