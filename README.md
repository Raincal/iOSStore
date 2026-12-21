<p align="center">
  <img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/ic_launcher.png" alt="iOS Store" width="120" height="120">
</p>

<h1 align="center">iOS Store</h1>

<p align="center">
  Search and download iOS apps from the App Store on Android,<br>
  decrypt them offline and install them to iDroid with one tap.
</p>

<p align="center">
  <a href="https://github.com/WindySha/iOSStore/releases/latest">Download APK</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#about-decryption-important">Decryption setup</a> ·
  <a href="README.zh-CN.md">简体中文</a>
</p>

---

Search, browse and download any iOS app from the App Store on Android. Downloads are automatically decrypted offline with a FairPlay authorization and handed to the [iDroid](https://github.com/tiann/iDroid) app with one tap, which installs them to the iOS home screen running on Android.

1. The app is written in Kotlin + Jetpack Compose.
2. The App Store protocol, request signing (SAP / ADI), Apple framework extraction and FairPlay decryption are implemented in a C++20 native engine, compiled into a `.so` and called through JNI.
3. The `:fpauth-cli` module bundles a standalone Apple silicon macOS command-line tool (Rust) that exports an `.fpauth` offline authorization from a Mac.

Acknowledgements: [@everettjf](https://github.com/everettjf) ([ipatool-rs](https://github.com/everettjf/ipatool-rs))

## Screenshots

<table>
  <tr>
    <th width="33%">Discover</th>
    <th width="33%">Downloads</th>
    <th width="33%">Me</th>
  </tr>
  <tr>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_discover.png" alt="Discover: App Store top charts" width="240"></td>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_downloads.png" alt="Downloads: parallel downloads and offline decryption" width="240"></td>
    <td align="center"><img src="https://raw.githubusercontent.com/WindySha/iOSStore/main/docs/images/screenshot_me.png" alt="Me: preferences, FairPlay authorization and iDroid" width="240"></td>
  </tr>
  <tr>
    <td valign="top">App Store charts for every region, iPhone / iPad and category; tap Get to download.</td>
    <td valign="top">Parallel downloads, decrypted offline when they finish, then installed to iDroid with one tap. Local IPAs can be imported too.</td>
    <td valign="top">Preferences, the FairPlay decryption authorization and the iDroid connection.</td>
  </tr>
</table>

## Features

| Module | Description |
| --- | --- |
| Environment setup | Loads the native engine and the Unicorn ARM64 emulator → generates a device GUID → extracts CoreFP / commerce / AppleMediaServices on demand from Apple's official macOS restore image and verifies them with SHA-256 (about 170 MB of traffic the first time, cached afterwards) → establishes an Apple SAP signing session → checks the account / FairPlay authorization / iDroid. Runs in a foreground service, so switching the app to the background does not interrupt it. |
| Sign-in | Apple ID + password, with two-factor authentication codes supported; credentials are stored by the engine in AES-256-GCM encrypted files, with the key protected by the Android Keystore. |
| Search | Keyword / developer search (iTunes Search API); automatically recognizes App IDs, bundle IDs and apps.apple.com links; iPhone / iPad; 134 storefront regions; search history. |
| Charts | Top Free, Top Paid, Top Grossing, New Apps, New Free Apps and New Paid Apps (iPhone), and Top Free / Top Paid / Top Grossing (iPad) × all categories + 27 app categories + 18 game subcategories × region; top 100 per chart, with version, size and rating filled in through batch Lookup. |
| App details | Icon, name, bundle ID, version, size, price, rating, update / release date, compatibility, age rating, languages, category, seller, what's new, screenshots and description; other apps by the same developer; share link. |
| Get license | Acquires a license for free apps (the same as tapping "Get" in the App Store); can also be acquired automatically when downloading. |
| Download | Background queue, progress notifications, cancel / retry / resume, SINF and iTunesMetadata written automatically; the main executable's `cryptid` is checked when the download finishes. |
| Auto decryption | Once a FairPlay authorization (`.fpauth`) is imported, every encrypted executable / extension / framework is decrypted offline automatically when a download completes, and the plaintext page hashes are verified; manual decryption is also available. |
| Import local IPA | Pick an existing IPA from a file manager / cloud drive; its encryption status is checked and it is decrypted automatically, and it can also be installed to iDroid with one tap. |
| Install to iDroid | Hands the decrypted IPA to iDroid's `InstallActivity` through a FileProvider to install it to the iOS home screen; sharing and saving a copy are also supported. |

## About decryption (important)

> **Important: IPAs downloaded from the App Store are FairPlay-encrypted. You must first extract an** `.fpauth` **offline authorization file from an Apple silicon Mac (M1–M4) and import it to the phone before IPAs can be decrypted offline on the phone and installed to run in iDroid.**

IPAs downloaded from the App Store are encrypted with FairPlay, and iDroid cannot run encrypted apps. Decryption requires the **device authorization keys of the purchasing account**, which can only be obtained from an Apple device signed in with that Apple ID; an Android device cannot generate them on its own.

### Step 1: Prepare a Mac

On an **Apple silicon Mac** (M1–M4), sign in to the Mac App Store with the same Apple ID and install at least one iPhone/iPad app on the Mac, so that it generates a local FairPlay authorization.

### Step 2: Extract and import `authorization.fpauth`

#### Option 1: Extract and send back in one step over ADB (recommended)

Enable USB debugging on the phone and connect it to the Mac. On the phone, open **Me → FairPlay decryption authorization → Authorization guide** in this app (it automatically extracts the bundled tool and listens for the result), then run in **Terminal on the Mac**:

```sh
adb pull /sdcard/Android/data/com.wind.iosstore/files/fpauth/ipadownload-fpauth ./ipadownload-fpauth && chmod +x ./ipadownload-fpauth && sudo ./ipadownload-fpauth -f --adb-push
```

If more than one Android device is connected to the Mac, run `adb devices` to find the device serial number and target that device (replace `<device-serial>`):

```sh
adb -s <device-serial> pull /sdcard/Android/data/com.wind.iosstore/files/fpauth/ipadownload-fpauth ./ipadownload-fpauth && chmod +x ./ipadownload-fpauth && sudo ./ipadownload-fpauth -f --adb-push -s <device-serial>
```

> **Tip**: The commands above use `sudo` to read the macOS system FairPlay authorization store, so you will be prompted for **your Mac login password**.

#### Option 2: Built-in guide (Wi-Fi / file sharing)

The app's **Me → FairPlay decryption authorization → Authorization guide** can also transfer the bundled `ipadownload-fpauth` to the Mac over **local Wi-Fi** or through **file sharing**, run it there and send the result back for import.

#### Option 3: Manual export

Export the authorization with [ipatool-rs](https://github.com/everettjf/ipatool-rs) (in the desktop app, **Decrypt IPA → Export authorization**; on the command line, `ipatool-rs fairplay-export-auth`), copy the exported `authorization.fpauth` to the phone, and import it in this app under **Me → FairPlay decryption authorization → Import authorization file**.

You only need to import it once; after that, IPAs downloaded with the same account are decrypted automatically.

### No Mac? Use a jailbroken iPhone instead

If you have a jailbroken iPhone signed in with the same Apple ID, the app can make a key for that account from it, once. The iPhone needs OpenSSH (from Sileo) and at least one App Store app from that Apple ID installed.

1. Sign in to the same Apple ID in this app.
2. With the iPhone unlocked and on the same Wi-Fi, open **Me → FairPlay decryption authorization → Make key from a jailbroken iPhone**.
3. Enter the iPhone's IP address, SSH user (usually `mobile`) and SSH password, and tap **Make key**. It takes a minute or two and shows each step as it goes. Your phone can lock meanwhile.

The Me screen should then say **iPhone key**, and downloads should decrypt by themselves the same way. This uses [ipadecrypt](https://github.com/londek/ipadecrypt)'s key maker. If you already ran `ipadecrypt bootstrap` on a computer, you can import its 16-byte key file from `~/.ipadecrypt/credentials/` under **Import authorization file** instead.

Keep that key private. Anyone who has it can decrypt apps bought on your account.

## Building

Requirements: JDK 17, Android SDK (compileSdk 35), Android NDK r29 (`29.0.14206865`), SDK CMake 3.22.1 and Ninja. The iPhone key maker needs [Go](https://go.dev/dl/) 1.26 or newer (`scripts/build-minter.sh`, run by Gradle when Go is installed; without Go that option is left out). Building the complete APK also requires the **Rust** toolchain on a **macOS** host (to compile the Apple silicon `aarch64-apple-darwin` command-line tool bundled by `:fpauth-cli`).

```sh
# 1. Build Unicorn 2.1.4 (NDK), output to app/src/main/jniLibs/arm64-v8a/libunicorn.so
scripts/build-native.sh

# 2. Build the APK: Gradle compiles libipaengine.so through externalNativeBuild (CMake)
#    and the bundled macOS authorization tool through :fpauth-cli (step 1 runs automatically if Unicorn is missing)
./gradlew assembleDebug        # or assembleRelease (see "Releases and signing" below)
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Only `arm64-v8a` devices are supported, with `minSdk 26`.

### Releases and signing

[`.github/workflows/apk.yml`](.github/workflows/apk.yml) builds and signs the release APK in CI:

- Pushing a `v*` tag (e.g. `git tag v1.0.0 && git push origin v1.0.0`) publishes a GitHub Release marked as Latest.
- Each build of `main` publishes a versioned `beta-*` pre-release while preserving previous releases.
- Versioning comes from git (`versionName` from the latest `v*` tag, `versionCode` from the commit count), overridable via `VERSION_NAME` / `VERSION_CODE`.

## Project structure

```
app/                              Kotlin / Compose app
  core/       NativeBridge (JNI), Engine (coroutine wrapper), EnvironmentManager, DeviceSecrets (Keystore)
  data/       AppStoreApi (Search / Lookup / RSS charts / reviews), categories, regions, settings
  download/   DownloadManager (queue → download → inspect → decrypt), DownloadService (foreground service)
  idroid/     iDroid detection and install intent
  ui/         setup, login, search, charts, detail (details/versions/reviews/developer), library, downloads, me
app/src/main/cpp/                 C++20 native engine (libipaengine.so)
  core/       error chains, cancellation/progress, files, HTTP abstraction, JSON, plist, URL, ZIP, compression, cryptography, DER
  emu/        Unicorn wrapper (ARM64 / x86-64, timeouts and cancellation)
  assets/     framework extraction from the Apple macOS restore image (AEA → APFS → dyld cache) and the Apple Music APK
  sap/        CoreFP / commerce ARM64 guest and SAP request signing, StoreAgent kbsync
  adi/        CoreADI x86-64 guest (Store ADI device provisioning and X-Apple-AMD)
  store/      login, account/credentials/cookies, licenses, purchases, versions, downloads and IPA patching
  fairplay/   .fpauth authorization and offline FairPlay decryption
  engine/     JSON method dispatch, error classification, IPA inspection
  platform/   android (JNI bridge, OkHttp transport) / host (libcurl, probe)
  tests/      host unit tests
fpauth-cli/                       bundled FairPlay authorization export tool module (Android LAN/ADB distribution + macOS Rust CLI)
scripts/build-unicorn-android.sh  build Unicorn 2.1.4 with the NDK
scripts/build-unicorn-host.sh     build host Unicorn 2.1.4 (for the C++ unit tests)
scripts/build-native.sh           build Unicorn and place it in jniLibs
LICENSE                           MIT License
THIRD_PARTY_NOTICES.md            upstream projects and third-party dependency license notices
```

### Android-specific notes

- Android does not allow apps to read the network interface MAC address: the device identifier is randomly generated by the host app on each install, persisted, and passed to the engine through `init`.
- Android's SELinux policy forbids apps from creating hard links (`link(2)`): every non-overwriting atomic publish uses `renameat2(RENAME_NOREPLACE)`.
- HTTP goes through JNI to the app's OkHttp (`NativeHttp`); cookies, redirect policy and retries are managed by the engine itself.
- All engine state lives in the app's private directory: `files/engine` (encrypted account and kbsync cache, cookies, ADI state, `.fpauth`) and `no_backup/engine-cache` (framework cache). Credentials and cookies written by the old Rust engine are not read, so after upgrading from an old version you need to sign in once more.

## Public APIs at a glance

| API | Purpose |
| --- | --- |
| `itunes.apple.com/search` | Keyword / developer search (`entity=software\|iPadSoftware`) |
| `itunes.apple.com/lookup` | Lookup by App ID (batched), bundle ID or developer ID |
| `itunes.apple.com/{cc}/rss/{feed}/limit=100/genre={id}/json` | 9 chart types × categories |
| `itunes.apple.com/{cc}/rss/customerreviews/page={n}/id={id}/sortby={sort}/json` | Customer reviews |
| Apple Store private APIs (native engine, SAP / ADI signing) | Sign-in, license acquisition, purchases, version list, version metadata, download |

## Disclaimer

- This project is intended only for personal study, technical research, and backing up apps you legitimately own.
- You can only download apps your Apple ID is entitled to (free apps or apps you have purchased); paid apps must first be purchased on an official Apple device. This project does not bypass any payment mechanism.
- This is an independent open-source project and is not affiliated with, sponsored by, or endorsed by Apple Inc.

## License and acknowledgements

- The source code owned by this repository is released under the [MIT License](LICENSE).
- Parts of the code are based on [ipatool-rs](https://github.com/everettjf/ipatool-rs) (MIT), [ipatool](https://github.com/majd/ipatool) (MIT) and [UnfairPlay](https://github.com/DrWhax/unfairplay) (MIT); the iPhone key support follows [ipadecrypt](https://github.com/londek/ipadecrypt) (MIT) and [fairplay-decrypt](https://github.com/EthanArbuckle/fairplay-decrypt) (GPL-3.0); see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for full upstream attribution and the list of third-party dependencies.
- The iPhone helper programs the key maker copies to the iPhone are built from [fairplay-decrypt](https://github.com/EthanArbuckle/fairplay-decrypt) and licensed under **GPL-3.0**. They aren't committed here; `scripts/build-minter.sh` fetches them with ipadecrypt at build time. If you distribute an APK that contains `libiosstore_mint.so`, you must comply with GPL-3.0 for them.
- [Unicorn Engine](https://github.com/unicorn-engine/unicorn), dynamically linked at build time, is licensed under **GPLv2** (neither its source nor its binaries are committed to this repository). If you distribute a compiled APK that contains `libunicorn.so`, you must comply with the applicable GPLv2 obligations.
