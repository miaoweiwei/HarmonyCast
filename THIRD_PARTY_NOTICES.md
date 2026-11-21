# Third-party sources and licensing

This inventory preserves upstream notices; it does not clear a combined binary for distribution.

| Component | Source/version | Licence and local use |
| --- | --- | --- |
| UxPlay | https://github.com/FDH2/UxPlay at `48f5ce47c9ef694afccfac907c9e8828329657fe` | GPLv3 distribution with individual LGPL-2.1-or-later and other file headers retained. Vendored protocol subset: `entry/src/main/cpp/uxplay-lib`. |
| PlayFair | UxPlay bundled subset | GPLv3; original `playfair/LICENSE.md` retained. |
| FairPlay selector-2 primitives | UxPlay bundled `fairplay_v2` | LGPL-2.1-or-later per original header; no claim of Apple certification. |
| llhttp | UxPlay bundled generated C subset | MIT; original `llhttp/LICENSE-MIT` retained. |
| libplist | 2.3.0, https://github.com/libimobiledevice/libplist | LGPL-2.1-or-later; headers and `licenses/LGPL-2.1.txt` retained. Local hand-written configuration/direct CMake build; embedded helper notices also apply. |
| OpenSSL | 3.4.4, https://github.com/openssl/openssl | Apache-2.0; `licenses/OpenSSL-LICENSE.txt`. Cross-built locally, not committed as binaries. |
| FDK-AAC | 2.0.3, https://github.com/mstorsjo/fdk-aac | Fraunhofer FDK AAC licence; full `licenses/FDK-AAC-NOTICE`. Downloaded locally and decoder subset compiled for AAC-ELD and TV AAC-LC. |
| FFmpeg (Vision 5 only) | [7.1.5 source release](https://ffmpeg.org/releases/ffmpeg-7.1.5.tar.gz) | FFmpeg contributors, LGPL-2.1-or-later. The build statically links the ALAC decoder and required libavutil code. See `licenses/LGPL-2.1.txt` and the checksum and build configuration in `compat/vision5/audio_deps.py`. |

External source URLs and SHA-256 digests are pinned in `third_party/sources.json` and the TV audio build script. Retain upstream notices and file headers.

Local UxPlay changes cover DNS-SD/interfaces, media callbacks, display requests and native events. HarmonyOS window/decoder/audio/NAPI/ArkUI glue is maintained here. Vendored subsets use direct CMake builds where appropriate.

## Unresolved release questions

- GPLv3/FDK-AAC combined-distribution compatibility must be reviewed before publishing a binary. FDK is not Apache-2.0 and must not be described as automatically GPLv3-compatible.
- FDK requires its complete notice and source availability to binary recipients, imposes additional conditions, and grants no patent licence. AAC patent permissions are separate.
- This source repository does not by itself clear the combined binary or guarantee AppGallery acceptance. No signed device-specific HAP is tracked.
- Third-party trademarks, protocols and platform services remain with their owners.
