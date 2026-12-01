# Third-party sources and licensing

This inventory preserves upstream notices; it does not clear a combined binary for distribution.

| Component | Source/version | Licence and local use |
| --- | --- | --- |
| UxPlay | [Upstream revision 48f5ce47](https://github.com/FDH2/UxPlay/tree/48f5ce47c9ef694afccfac907c9e8828329657fe) | Both receivers build the protocol subset from UxPlay’s GPLv3 distribution. File headers include the RPiPlay GPL-3.0-or-later notice and LGPL-2.1-or-later RAOP notices. [RPiPlay crypto](entry/src/main/cpp/uxplay-lib/crypto.c), [RAOP](entry/src/main/cpp/uxplay-lib/raop.c) |
| PlayFair | UxPlay bundled subset | GPLv3. [Upstream licence](entry/src/main/cpp/uxplay-lib/playfair/LICENSE.md) |
| FairPlay selector-2 primitives | UxPlay bundled `fairplay_v2` | LGPL-2.1-or-later, credited to Omar Roth. [Source notice](entry/src/main/cpp/uxplay-lib/fairplay_v2/fairplay_v2.c) |
| cSRP | Tom Cocagne's SRP-6a implementation, adapted in UxPlay | MIT. Used for PIN pairing on both receivers. [Implementation notice](entry/src/main/cpp/uxplay-lib/srp.c), [header notice](entry/src/main/cpp/uxplay-lib/srp.h) |
| llhttp | UxPlay bundled generated C subset, [9.4.2](entry/src/main/cpp/uxplay-lib/llhttp/llhttp.h) | MIT, credited to Fedor Indutny. [Upstream licence](entry/src/main/cpp/uxplay-lib/llhttp/LICENSE-MIT) |
| libplist | [Upstream project](https://github.com/libimobiledevice/libplist). The [hand-written config](entry/src/main/cpp/libplist/src/config.h) reports 2.3.0. The exact upstream source revision is unrecorded. | Both receivers compile the vendored property-list code. [LGPL-2.1-or-later](licenses/LGPL-2.1.txt). The embedded jsmn parser and Time64 helpers carry their own MIT notices. [jsmn](entry/src/main/cpp/libplist/src/jsmn.c), [Time64](entry/src/main/cpp/libplist/src/time64.c) |
| OpenSSL | [3.4.4](https://github.com/openssl/openssl/tree/openssl-3.4.4) | Both build recipes link static OpenSSL archives for the protocol core. [Apache-2.0](licenses/OpenSSL-LICENSE.txt) |
| FDK-AAC | [2.0.3](https://github.com/mstorsjo/fdk-aac/tree/v2.0.3) | Both receivers compile the decoder subset for AAC-ELD. Vision 5 also uses it for AAC-LC. [Fraunhofer FDK AAC licence](licenses/FDK-AAC-NOTICE) |
| FFmpeg (Vision 5 receiver) | [7.1.5 source release](https://ffmpeg.org/releases/ffmpeg-7.1.5.tar.gz) | The TV build enables the ALAC decoder and links static libavcodec and libavutil. This configuration reports LGPL-2.1-or-later. The phone uses the project's own ALAC decoder. [Licence](licenses/LGPL-2.1.txt), [TV configuration](compat/vision5/audio_deps.py), [phone ALAC source](entry/src/main/cpp/alac_decoder.c) |

External source URLs and SHA-256 digests for OpenSSL and FDK-AAC are pinned in the [source manifest](third_party/sources.json). The FFmpeg pin is in the [TV audio build script](compat/vision5/audio_deps.py). Retain upstream notices and file headers.

The phone HAP packages the SDK's `libc++_shared.so`. The TV receiver links the legacy SDK's static C++ runtime. The corresponding native SDK supplies its LLVM notices in `llvm/NOTICE`. [Phone build](entry/src/main/cpp/CMakeLists.txt), [TV native build](compat/vision5/build_native.py)

Development dependencies include the Apache-2.0 Hypium test framework (`@ohos/hypium` 1.0.21) and, for host video replay, the host's FFmpeg and FFprobe with libx264/libx265 available to generate test pictures. [Package manifest](oh-package.json5), [Hypium lockfile](oh-package-lock.json5), [video replay test](tools/test_video_replay.py)

Local UxPlay changes cover DNS-SD/interfaces, media callbacks, display requests and native events. HarmonyOS window/decoder/audio/NAPI/ArkUI glue is maintained here. Vendored subsets use direct CMake builds where appropriate.

## Unresolved release questions

- GPLv3/FDK-AAC combined-distribution compatibility must be reviewed before publishing a binary. FDK is not Apache-2.0 and must not be described as automatically GPLv3-compatible.
- The FDK licence requires the complete notice in the materials accompanying binary redistribution and free access for recipients to the complete FDK source, including any modifications. The current phone and TV build recipes leave the notice in the source tree. Section 3 describes the separate patent permissions. [FDK licence, sections 2 and 3](licenses/FDK-AAC-NOTICE)
- This source repository does not by itself clear the combined binary or guarantee AppGallery acceptance. No signed device-specific HAP is tracked.
- Third-party trademarks, protocols and platform services remain with their owners.
