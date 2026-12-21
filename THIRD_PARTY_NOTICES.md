# Third-Party Notices

This project's own source code is licensed under the [MIT License](LICENSE).
It incorporates ported components, test vectors, and build-time / runtime
dependencies from the following third-party projects. Their respective
copyright notices and license terms are preserved below.

---

## 1. Upstream & Ported Projects

### ipatool-rs (`everettjf/ipatool-rs`, v0.3.6)

- **Repository:** https://github.com/everettjf/ipatool-rs
- **License:** MIT
- **Usage:** The native C++20 engine under `app/src/main/cpp/` and the standalone
  macOS `.fpauth` exporter under `fpauth-cli/rust/` were ported and adapted from
  `ipatool-rs` v0.3.6.

```text
MIT License

Copyright (c) 2021 Majd Alfhaily
Copyright (c) 2026 AtomSprout

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### ipatool (`majd/ipatool`)

- **Repository:** https://github.com/majd/ipatool
- **License:** MIT (`Copyright (c) 2021 Majd Alfhaily`, retained in the
  `ipatool-rs` notice above)
- **Usage:** Original App Store protocol design and request conventions
  inherited through `ipatool-rs`.

### UnfairPlay (`DrWhax/unfairplay`, commit `b3a7a432`)

- **Repository:** https://github.com/DrWhax/unfairplay
- **License:** MIT (`Copyright (c) 2021 Majd Alfhaily`; same MIT terms as
  reproduced above)
- **Usage:** Current-format FairPlay SIDB recovery logic under
  `app/src/main/cpp/fairplay/current/` and
  `fpauth-cli/rust/src/fairplay_current/` was ported from `ipatool-rs` /
  `UnfairPlay` (`b3a7a432`).

### ipadecrypt (`londek/ipadecrypt`, commit `0623c6c`)

- **Repository:** https://github.com/londek/ipadecrypt
- **License:** MIT (`Copyright (c) 2026 londek`; same MIT terms as reproduced
  above)
- **Usage:** The iPhone key unwrap in
  `app/src/main/cpp/fairplay/fairplay_credential.{h,cpp}` (turning an
  ipadecrypt credential plus an app's SINF into the license work key) follows
  ipadecrypt's offline decryption path. The iPhone key maker
  (`libiosstore_mint.so`) is ipadecrypt's `internal/credmint` package plus
  `minter/main.go`, built by `scripts/build-minter.sh` from ipadecrypt fetched
  at build time (pinned commit, with `minter/credmint-progress.patch` applied).
  It is not committed to this repository.

### fairplay-decrypt (`EthanArbuckle/fairplay-decrypt`, commit `d81d98b1`)

- **Repository:** https://github.com/EthanArbuckle/fairplay-decrypt
- **License:** **GNU General Public License v3.0 (GPL-3.0)**
- **Usage:** ipadecrypt's credential minting is a port of fairplay-decrypt's
  `credential-retrieval`, and the iPhone helper programs and data tables it
  copies to the iPhone (`credential.ios`, `driver.ios`, `trigger.ios`,
  `arcade-capture.ios`, `static-key-table.bin`, `core4-word-table.bin`) are
  built from fairplay-decrypt at that commit. They are embedded in
  `libiosstore_mint.so`; none of them are committed to this repository.
- **Binary Distribution Note:** If you distribute compiled APKs that bundle
  `libiosstore_mint.so`, you are responsible for complying with the terms of
  the **GPL-3.0** for those programs, including making their corresponding
  source available (fairplay-decrypt at the commit above, and ipadecrypt's
  `internal/credmint/toolchain` build files). The APKs published as this
  repository's GitHub releases attach both `fairplay-decrypt-d81d98b1.tar.gz`
  and `ipadecrypt-0623c6c.tar.gz` as release assets; the minter wrapper and
  build scripts are in the tagged source.

### Additional Ported Formats & Algorithms in `app/src/main/cpp/`

The following C++ modules port or model behavior from open-source Rust crates
used by `ipatool-rs`. Each is used under the MIT License, whose terms are the
same as the text reproduced above; the copyright notices are:

| Module | Reference / Origin | License | Copyright notice |
| --- | --- | --- | --- |
| `core/plist.{h,cpp}` | `plist` 1.10.3 (https://github.com/ebarnard/rust-plist) | MIT | Copyright (c) 2015 Edward Barnard |
| `core/zip.{h,cpp}` | `zip` 9.1.2 (https://github.com/zip-rs/zip2) | MIT | Copyright (c) 2014 Mathijs van de Nes |
| `assets/apfs.{h,cpp}` | `apfs` 0.4.1 (https://github.com/Dil4rd/dpp) | MIT | Copyright (c) 2026 Dil4rd |
| `assets/decmpfs.{h,cpp}` | `cmpfs` 0.1.0 (https://github.com/Dil4rd/dpp) and `ipatool-rs` | MIT | Copyright (c) 2026 Dil4rd |
| `assets/lzfse.{h,cpp}` | Written from Apple's LZFSE reference format; validation mirrors `lzfse_rust` 0.2 (https://github.com/shampoofactory/lzfse_rust) | MIT OR Apache-2.0 (used under MIT) | Copyright (c) 2020 Vin Singh Ghataore |

### Public Cryptographic Test Vectors

Test fixtures under `app/src/main/cpp/tests/data/core/` include public test
vectors, which remain under their upstream terms:

| Fixture | Source | License |
| --- | --- | --- |
| `crypto_ecdh_p256_wycheproof.txt` | Wycheproof (https://github.com/C2SP/wycheproof) | Apache-2.0 |
| `crypto_aes_{128,256}_gcm_boringssl.txt` | BoringSSL (https://boringssl.googlesource.com/boringssl) | See BoringSSL `LICENSE` |
| `crypto_rsa_pkcs1_ring.txt` | `ring` 0.17 (https://github.com/briansmith/ring) | See `ring` `LICENSE` |
| `crypto_ecdh_p256_cavs.txt` | NIST CAVS 14.1 | U.S. Government work |
| `crypto_hpke_rfc9180.txt` | RFC 9180 test vectors | IETF Trust |
| `crypto_rsa_pkcs1_openssl.txt`, `crypto_hpke_p256_aes256gcm_rust.txt` | Generated for this project with OpenSSL 3 / the Rust `hpke` crate (differential tests) | Same as this project (MIT) |

The FairPlay fixtures under `app/src/main/cpp/tests/data/fairplay/`
(`fairplay-*-public-vectors.json`) are taken from `ipatool-rs`
(`tests/fixtures/`) and are covered by its MIT notice above.

---

## 2. Build-Time & Runtime Dependencies

### Unicorn Engine (`unicorn-engine/unicorn`, v2.1.4)

- **Repository:** https://github.com/unicorn-engine/unicorn
- **License:** **GNU General Public License v2.0 (GPLv2)** (based on QEMU;
  public header `unicorn.h` is LGPLv2, while the compiled `libunicorn.so`
  library is GPLv2)
- **Usage:** Neither Unicorn's source code nor prebuilt binaries are committed
  to this repository. `scripts/build-unicorn-android.sh` and
  `scripts/build-unicorn-host.sh` download Unicorn 2.1.4 from upstream at build
  time. `libipaengine.so` dynamically links against `libunicorn.so`, and
  packaged Android APKs bundle `libunicorn.so`.
- **Binary Distribution Note:** If you distribute compiled APKs or binaries that
  bundle `libunicorn.so`, you are responsible for complying with the terms of
  the **GPLv2** (including making available the corresponding complete source
  code, build scripts, and Unicorn's `COPYING` license text). The APKs published
  as this repository's GitHub releases carry the exact upstream source archive
  they were built from (`unicorn-2.1.4.tar.gz`, which includes `COPYING`) as a
  release asset; the build scripts are in the tagged source.

### Android / Kotlin Dependencies (`gradle/libs.versions.toml`)

- **AndroidX (`core-ktx`, `activity-compose`, `lifecycle-*`, `navigation-compose`),
  Jetpack Compose (`ui`, `material3`, `material-icons-extended`)** — Apache-2.0
- **Kotlin, `kotlinx-coroutines`, `kotlinx-serialization`** — Apache-2.0
- **OkHttp** (`com.squareup.okhttp3:okhttp`) — Apache-2.0
- **Coil** (`io.coil-kt:coil-compose`) — Apache-2.0
- **JUnit 4** (`junit:junit`, test only) — Eclipse Public License 1.0 (EPL-1.0)

### Rust Dependencies (`fpauth-cli/rust/Cargo.toml`)

- `aes`, `anyhow`, `libc`, `md-5`, `plist`, `sha2`, `subtle`, `tempfile`,
  `zeroize`, `serde`, `serde_json` — MIT and/or Apache-2.0 (see
  `fpauth-cli/rust/Cargo.lock` for exact versions).

### Go Dependencies (`libiosstore_mint.so`, built via `scripts/build-minter.sh`)

- `golang.org/x/crypto` (`ssh`) and `golang.org/x/sys` — BSD-3-Clause
- `github.com/pkg/sftp` — BSD-2-Clause
- `github.com/kr/fs` — BSD-3-Clause
- `howett.net/plist` — MIT

---

## 3. Trademarks

Apple, App Store, FairPlay, iOS, iPadOS, macOS, and iPhone are trademarks of
Apple Inc., registered in the U.S. and other countries. Android is a trademark
of Google LLC. This project is an independent open-source project and is not
affiliated with, endorsed by, or sponsored by Apple Inc. or Google LLC.
