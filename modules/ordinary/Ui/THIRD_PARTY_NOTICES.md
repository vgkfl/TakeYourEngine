# Game UI dependencies

The Ui module privately links RmlUi 6.3 (MIT) and FreeType 2.13.3 under the
FreeType Project License (FTL). RmlUi's robin-hood containers retain Martin
Ankerl's MIT license. This software uses the FreeType Project
(https://freetype.org/).

The official archives, their SHA-256 checksums, and exact source verification
are recorded in `tools/build/prepare_rmlui.py`. Sources remain in the offline
`.cache/third-party` inputs. CMake does not download dependencies.
The build generates a modified copy of RmlUi 6.3's FontFamily.cpp to enable
on-demand glyph loading for primary faces. The original inputs remain intact.

The `GameUi` install component retains the full upstream RmlUi MIT license and
FreeType FTL under `share/licenses/tye-game-ui`. Redistributors of the Ui binary
must retain these notices and upstream license texts.

The Lato Latin regular font bundled by upstream RmlUi is embedded as the
reserved `tye-ui` default family under the SIL Open Font License. `GameUi`
installs its upstream license as `Lato-OFL.txt`. Projects supply additional
licensed font bytes, including CJK fonts when needed; default fonts do not
claim coverage of every script.
