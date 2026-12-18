# Native engine (`libipaengine.so`)

C++20 implementation of the App Store protocol, Apple's SAP/ADI request signing,
framework extraction and offline FairPlay decryption used by the app. It started
as a port of ipatool-rs v0.3.6 and keeps its Store protocol behaviour and error
texts; its on-disk state uses its own simple formats (see below).

Kotlin talks to it through `com.ipadownload.core.NativeBridge`
(`init` / `call(method, argsJson, operationId, listener)` / `cancel`); every call
returns `{"ok":true,"value":…}` or `{"ok":false,"error":{kind,title,message,action,detail}}`.

## Layout

| Directory | Contents |
| --- | --- |
| `core/` | errors (`ipa::Error` chains + kinds), cancellation/progress (`ipa::op`), files, HTTP abstraction, JSON, plist, URL, ZIP, zlib (incl. parallel deflate), crypto (AES/SHA with ARMv8 instructions, P-256, HPKE, RSA), DER |
| `emu/` | Unicorn wrapper: ARM64/x86-64 engines, hooks, guarded memory, timeouts and cancellation |
| `assets/` | Apple frameworks from the macOS restore image (HTTP ranges → AEA → APFS → dyld cache) and ADI libraries from the Apple Music APK, SHA-256 pinned and cached |
| `sap/` | CoreFP/commerce ARM64 guest: SAP action signer and StoreAgent kbsync |
| `adi/` | CoreADI x86-64 guest: Store ADI provisioning and `X-Apple-AMD` headers |
| `store/` | login, credentials (AES-GCM sealed files), cookie jar, licenses, purchases, versions, downloads with resume, IPA patching |
| `fairplay/` | `.fpauth` authorization and Mach-O/IPA decryption |
| `engine/` | JSON method dispatcher, error classification, IPA inspection |
| `platform/android` | JNI bridge and HTTP over Kotlin `NativeHttp` (OkHttp) |
| `platform/host` | libcurl HTTP client and `ipaengine-probe` CLI for development |
| `tests/` | host unit, differential and end-to-end tests (`tests/<module>/*.cpp`) |

## Rules worth keeping

- Error message text is part of the contract: `ErrorFormatter.kt` and
  `engine/failure.cpp` classify failures by it.
- State layout: `<state>/account` and `<state>/kbsync-v1` (AES-256-GCM sealed
  files, `store/credentials.h`), `<state>/cookies` (JSON, persistent cookies
  only), `<state>/adi/`, `<state>/fairplay/authorization.fpauth`, and the
  pinned asset caches under `<cache>/ipatool/{sap,adi}/`. An item that cannot be
  read is treated as absent; there is no migration code for older formats.
- Android SELinux forbids `link(2)` for apps: publish files with
  `fs::rename_noreplace` / `TempFile::persist_noclobber`, never hard links.
- Never log secrets (passwords, tokens, keys, signed URLs, cookies).

## Build and test

The app builds the library through Gradle (`externalNativeBuild`, NDK r29).
`scripts/build-native.sh` provides the prebuilt `libunicorn.so`.

Host development build (macOS, Apple clang; ASan + UBSan by default):

```sh
scripts/build-unicorn-host.sh
cmake -S app/src/main/cpp -B build/host -G Ninja -DIPA_HOST=ON \
      -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host
for t in build/host/ipa_test_*; do $t; done          # filter: ipa_test_core crypto_
IPA_NETWORK_TESTS=1 build/host/ipa_test_assets network_   # opt-in live Apple downloads
```

Tests that need private material skip when it is absent; never commit
`build/test-cache/`. The FairPlay end-to-end tests use
`build/test-cache/fairplay/`: an encrypted `<name>.ipa`, the ipatool-rs outputs
`<name>.decrypted.ipa` and `<name>.decrypted.json`, and `authorization.fpauth`
for the same Apple ID. With several samples there, `IPA_FAIRPLAY_SAMPLE=<name>`
picks one.

On-device benchmark CLI (offline methods: `inspectIpa`, `decrypt`, `authorization*`):

```sh
cmake -S app/src/main/cpp -B build/android-probe -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_FLAGS="-fexceptions -frtti" -DIPA_ANDROID_PROBE=ON
cmake --build build/android-probe --target ipaengine-probe
```
