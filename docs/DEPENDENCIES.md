# Dependencies

> **When to read this:** before adding, upgrading or installing ANY dependency or tool, and at every milestone security pass (re-check every row).

**Rule ([CONTRIBUTING.md](../CONTRIBUTING.md) #2):** pin an exact version, check for CVEs (NVD, GHSA, OSV.dev, vendor), verify provenance, and write our own implementation if anything is suspicious or unverifiable. Update the tables below with the date and the result.

```mermaid
flowchart LR
    A[Need a dependency] --> B[Pin exact version]
    B --> C{CVEs in NVD / GHSA /<br/>OSV / vendor?}
    C -- "unpatched, affects us" --> D[Pick patched version<br/>or disable component]
    D --> C
    C -- clean --> E{Provenance OK?<br/>official source, checksums,<br/>maintainers, install scripts}
    E -- no / unsure --> F[Write our own implementation]
    E -- yes --> G[Record here + install]
    G --> H[Re-check every milestone]
```

## Audit 2027-01-01: androidx.webkit for sign-in and the fallback player (Phase 14.4, ADR-0351)

**Result: `androidx.webkit:webkit` 1.18.0 added; no advisory; hashes match Google Maven; nothing else enters the APK.** Nothing was installed on a phone.

| Check | Result |
|---|---|
| Version | **1.18.0**, the newest 1.18.x on Google Maven (`maven-metadata.xml`, 2027-01-01). Used for `WebViewCompat.addDocumentStartJavaScript`, `addWebMessageListener`, `WebViewFeature` and, in the debug self-test only, `ProxyController` |
| Dependencies | the POM asks for `androidx.annotation:annotation` 1.8.1, `annotation-experimental` 1.3.0, `androidx.core:core` 1.1.0 and `org.jspecify:jspecify` 1.0.0; Gradle resolves all four to versions the app already ships (core 1.17.0, annotation-experimental 1.4.1, annotation 1.8.1, jspecify 1.0.0), so the runtime classpath gains only webkit itself |
| CVE | OSV querybatch (Maven) for webkit 1.18.0, annotation-experimental 1.3.0 and core 1.1.0: **0**. GitHub Advisory Database, ecosystem Maven, `androidx.webkit`: **0** |
| Provenance | SHA-1 of the `.aar`, `.pom` and `.module` equal to the `.sha1` Google Maven publishes next to them; `tools/verify-gradle-cache.py` after the build: webkit's three files verified against dl.google.com (737 files in the shared cache: 736 OK; the one unvouched file, `lifecycle-runtime-android` 2.8.0, isn't in this app's resolve and comes from another branch's build) |
| Gradle dependency verification | `app/android/package/gradle/verification-metadata.xml`: SHA-256 `f15a0bd7d51f4bb8dffdd3a2cf5829f9a7de9ad4ba2682fa85d619032050581f` (aar) and `c7bde0832bf18b6213bf0b015cf36c9962d532ff777ae6962b55f3db43c3b5cc` (module), written by Gradle's `--write-verification-metadata sha256` and checked against the hashes above; only the webkit component was added |

**Watch items:** re-check with the other AndroidX rows at each Android audit; move to the newest patch of the line when one ships.

## Audit 2026-12-31: androidx core-splashscreen (Phase 14.5.7, ADR-0328)

**Result: one direct dependency and three transitive ones, all from Google Maven; OSV reports no advisory for any of them; every file matches the SHA-1 Google publishes.** Nothing was installed on a phone.

**Why:** the system splash on Android 11 and 12+ with one code path (`installSplashScreen` in `MainActivity`, held until Qt's first frame). The framework `SplashScreen` API exists only from API 31, so without the library Android 11 would show a blank window.

| Component | Pin | How it comes in | Checks |
|---|---|---|---|
| `androidx.core:core-splashscreen` | **1.2.0** | `build.gradle`, direct | newest release on Google Maven (`maven-metadata.xml` latest = release = 1.2.0, 2026-12-31); OSV querybatch (Maven): none |
| `androidx.appcompat:appcompat-resources` | 1.7.0 | core-splashscreen's POM | OSV: none. 1.7.1 exists (bug fixes only, no advisory); left at the version the library asks for. Watch item |
| `androidx.vectordrawable:vectordrawable` | 1.1.0 | appcompat-resources | OSV: none |
| `androidx.vectordrawable:vectordrawable-animated` | 1.1.0 | appcompat-resources | OSV: none |

Kotlin stdlib (the library asks for 2.0.21) and `androidx.annotation` 1.8.1 resolve to the versions already audited below (Kotlin stays 2.4.21).

| Check | Result |
|---|---|
| Gradle dependency verification | `verification-metadata.xml` regenerated as BUILD.md says (`--write-verification-metadata sha256`, offline, after one online build): **4 components added, nothing else changed**; `assembleDebug` passes with it in place |
| Provenance | `tools/verify-gradle-cache.py` over the shared Gradle cache: 736 of 737 files OK (252 on Google Maven, 484 on Maven Central), including every file of the four components. The one unvouched file, `lifecycle-runtime-android` 2.8.0, is not in our metadata (another worktree's build put it in the shared cache) |

## Audit 2026-12-31: Media3 session for the playback service (ROADMAP 14.3.1, ADR-0254, ADR-0330)

**Result: `androidx.media3:media3-session` 1.11.2 added. Its tree pulled in Guava 33.3.1-android, which has one advisory, so Guava is constrained to 33.8.0-android. After that, OSV reports 0 advisories on all 36 runtime components.** Nothing was installed on a phone.

**What it adds at run time** (`releaseRuntimeClasspath`): `media3-session`, `media3-common`, `media3-datasource`, `media3-database` **1.11.2** (newest stable: Google Maven's `maven-metadata.xml` lists 1.12 only as alpha, beta and rc), `androidx.media:media` 1.7.0, lifecycle-common/runtime/service 2.8.0 (up from 2.6.2), concurrent-futures 1.2.0 (from 1.1.0), exifinterface 1.3.6, profileinstaller 1.3.1 (from 1.3.0), and `com.google.guava:guava` **33.8.0-android** with failureaccess 1.0.3 and listenablefuture 9999.0-empty-to-avoid-conflict-with-guava. Only `media3-session` is declared. Guava is a `constraints` entry in `app/android/package/build.gradle`, with the advisory as its reason.

| Check | Result |
|---|---|
| CVE: OSV querybatch, Maven ecosystem, the whole runtime classpath (36 components) | first pass: **GHSA-xxph-c9ww-hj94 (CVE-2026-102554)** on `guava` 33.3.1-android (Media3's pin; fixed in 33.7.2-android) → **constrained to 33.8.0-android**, the newest Android-flavour release on Maven Central. **Final pass: 0.** |
| Provenance | `tools/verify-gradle-cache.py`: **727 of 727 files (363 module versions) OK**: 243 on Google Maven, 484 on Maven Central. One file, `lifecycle-runtime-android` 2.8.0's AAR, is cached under the name its Gradle Module Metadata gives it (`lifecycle-runtime-release.aar`), so the script first reported "no repository publishes a .sha1". The script now reads the cached `.module` for the published file name (a plain file name only) and checks that instead. Its SHA-1 `cf0da082…d89f9` equals Google Maven's. |
| Gradle dependency verification | the new components' SHA-256 entries were generated with `--write-verification-metadata sha256` and copied into `app/android/package/gradle/verification-metadata.xml` (15 components added, none changed or removed; 293 in all). `assembleDebug --offline` passes with it. |
| Use | `PlaybackService` (`MediaSessionService`), `EnginePlayer` (`SimpleBasePlayer`), `MediaButtonReceiver`, `ThumbnailBitmapLoader`; the debug `SessionProbe` uses `MediaController`. There's no ExoPlayer and no network data source, so Media3 never fetches anything: artwork comes from the engine's `ThumbnailCache`, https only. |

**Watch items:** drop the Guava constraint when a Media3 release pins a fixed Guava. The local Jam server used for the 14.3.6 run (`server/jam`, `npm ci --omit=dev`) had `ws` 8.23.0 under four DoS advisories (GHSA-rx28-c24h-x234, -w7p6-25gg-jppr, -8862-65x6-997w, -25qv-j4h4-x525); fixed in 5b988b0 (ws 8.23.4, "Audit 2027-01-01: `server/jam` ws 8.23.0 → 8.23.4"). The run listened on 127.0.0.1 only.

## Audit 2026-12-30: Android app Gradle and Kotlin dependencies (Phase 14.2.1, ADR-0289)

**Result: one advisory in the Kotlin toolchain is fixed by pinning Kotlin 2.4.21; 49 advisories (distinct GHSA ids) in AGP's build tooling are fixed by forcing patched releases; after that, OSV reports 0 advisories across all 278 resolved components.** Nothing was installed on a phone.

**What the app adds at run time** (`debugRuntimeClasspath`, from `app/android/package/build.gradle`): `androidx.core:core` **1.17.0** (Qt 6.12.1's template pin, which Qt's own Java code needs) and what it pulls in: core-viewtree 1.0.0, annotation(-jvm) 1.8.1, annotation-experimental 1.4.1, arch.core 2.2.0, collection(-jvm) 1.4.2, concurrent-futures 1.1.0, interpolator 1.0.0, lifecycle-common/runtime 2.6.2, profileinstaller 1.3.0, startup-runtime 1.1.1, tracing 1.2.0, versionedparcelable 1.1.1, guava listenablefuture 1.0; plus kotlin-stdlib **2.4.21**, kotlinx-coroutines(-android, -core) 1.8.1, jetbrains annotations 23.0.0 and jspecify 1.0.0. The Kotlin glue uses only these and the Android framework; Media3 comes with 14.3 and its own gate.

**What the build adds:** AGP 9.2.1 (already audited in the toolchain row below) and, pinned explicitly on the buildscript classpath, `org.jetbrains.kotlin:kotlin-gradle-plugin` **2.4.21** (newest stable on Maven Central, 2026-12-30).

| Check | Result |
|---|---|
| CVE: OSV querybatch, Maven ecosystem, every component in `verification-metadata.xml` (278: runtime, buildscript classpath, lint and UTP) | first pass: **GHSA-r937-wjx7-w2jp (CVE-2026-53914)** on `kotlin-gradle-plugin` 2.2.10 (AGP 9.2.1's built-in Kotlin): unsafe deserialization in the Kotlin build cache, fixed in 2.4.20 → **pinned 2.4.21**. Then AGP's tooling: BouncyCastle 1.79 (bcprov: GHSA-574f-3g2m-x479, -9pwp-9qqc-pr26 Critical; -cggx-vw4r-j93f, -p93r-85wp-75v3, -qp49-qgx5-5m26 High; -c3fc-8qff-9hwx; bcpkix: -wg6q-6289-32hp), Guava 33.3.1-jre (GHSA-xxph-c9ww-hj94), commons-lang3 3.16.0 (GHSA-j288-q9x7-2f5v), httpclient 4.5.6 (GHSA-7r82-7xv7-xcpj), jose4j 0.9.5 (GHSA-3677-xxcr-wjqv), jdom2 2.0.6 (GHSA-2363-cqg2-863c), and netty 4.1.110.Final in UTP (codec, codec-http, codec-http2, common, handler, handler-proxy: 37 distinct GHSA ids) → **forced** to BouncyCastle 1.87, Guava 33.8.0-jre, commons-lang3 3.22.0, httpclient/httpmime 4.5.14, jose4j 0.9.7, jdom2 2.0.6.1, netty 4.1.142.Final (each the newest release on Maven Central in its line, all past the fixed versions). **Final pass: 0.** |
| Provenance | `tools/verify-gradle-cache.py`: **666 of 666 files (344 module versions) OK**, each cached file's SHA-1 equal to the `.sha1` published next to it: 200 on Google Maven, 465 on Maven Central, 1 on the Gradle plugin portal. This contacted dl.google.com, repo.maven.apache.org and plugins.gradle.org. |
| Repository filtering | `google()` serves only `com.android.*`, `androidx.*`, `com.google.android.*`, `com.google.testing.platform`; Maven Central serves everything else (no group can come from the other repository) |
| Gradle dependency verification | `app/android/package/gradle/verification-metadata.xml`, SHA-256 for every artifact; a build with it in place passes offline (`assembleDebug`, `lintVitalAnalyzeRelease`), and any other file fails the build |
| Compatibility of the forced tooling | `assembleDebug` and `lintVitalAnalyzeRelease` pass; the APK installs and runs on the API 30 emulator. UTP isn't run by us (instrumented tests use `adb am instrument`), so its forced netty is only resolved, not exercised |

**Watch items:** drop the forces when an AGP release ships the fixed libraries; Kotlin moves with security releases only, re-checked with this table.

## Audit 2026-12-30: Android emulator, x86_64 Qt and vcpkg (Phase 14.0, ADR-0249)

**Result: three new SDK packages, each verified byte for byte against Google's archive; no advisory for the Android Emulator itself; upstream QEMU advisories reviewed (test-only tool, our own guest).** Nothing was installed on a phone, and no adb command ran without `-s emulator-NNNN`.

The method is the one used for the NDK below. sdkmanager installed the packages from `channel-0` (stable). Each archive was then downloaded again from `dl.google.com` into a scratch folder (`C:\dev\android-verify\emu`), its SHA-1 checked against Google's repository manifests fetched over HTTPS on 2026-12-30 (`repository2-3.xml` for the emulator, `sys-img/google_apis/sys-img2-3.xml` for the images), and unpacked and compared file by file with the installed tree (`C:\dev\android-verify\scripts\compare.py`). Each installed tree has exactly one extra file, sdkmanager's `package.xml`. All three use `android-sdk-license`, which was already accepted. The newer emulator 37.4.5 is on the `dev` channel under the preview license, so it wasn't taken.

| Component | Pin | Provenance | CVE check |
|---|---|---|---|
| Android Emulator | **37.3.10** (build 16970787, stable) | `emulator-windows_x64-16970787.zip` SHA-1 `7599293267e61ce67423f87848ff8219da09258b` = manifest; **386 of 386 files identical**; `emulator.exe` and `qemu-system-x86_64.exe` Authenticode valid, signer `CN=Google LLC` | NVD keyword "android emulator": 5 records, all for other vendors' products (MEmu, Andy, Lenovo, a Tapflow npm package); none for Google's emulator. Upstream QEMU: reviewed below |
| System image API 30 | `system-images;android-30;google_apis;x86_64` **r16** | `x86_64-30_r16.zip` SHA-1 `6ae21030eaadc041078444d3798e4b399f3e787d` = manifest; 17 of 17 identical | Android 11 gets no more security patches from Google; it's a test target only, with no account and no network use beyond the host |
| System image API 37 | `system-images;android-37.0;google_apis;x86_64` **r8** | `x86_64-37.0_r08.zip` SHA-1 `a266cfbcf4d6c769b166c0af4d68eff0e4f4a5e3` = manifest; 32 of 32 identical. The zip's own `source.properties` says `Pkg.Revision=7`; sdkmanager's `package.xml` records 8, so `dev-shell-android.ps1` reads `package.xml` | test target only |
| Qt for Android x86_64 | 6.12.1, `C:\dev\Qt\6.12.1\android_x86_64` | the same SHA-256-pinned archives as the desktop and arm64 builds (`tools/qt-6.12.1.sha256`); same configure; `llvm-readelf` on `libQt6Core`/`libQt6Quick`: 16 KB `LOAD` alignment, `BIND_NOW`, stack protector | as the Qt rows below |
| vcpkg for `x64-android-ytm` | the baseline's ports, unchanged | the same ten ports and versions as `arm64-android-ytm` (OpenSSL 3.5.10 overlay) | as the arm64 rows below |
| Gradle cache after the x86_64 Qt build | `C:\dev\gradle` | `tools/verify-gradle-cache.py`: **389 of 389 files OK** (nothing new was resolved) | covered by AGP row |

**Google APIs, not Play Store images.** The Google APIs images are `userdebug` builds (adb root is available for tests), and need no Google account. The app doesn't use Play services. The 16 KB-page variant (`google_apis_ps16k`, also r8) exists for API 37.0 and is the natural next image when the engine's own `.so` files need a 16 KB runtime check.

**Upstream QEMU (the emulator is a QEMU fork).** NVD lists QEMU guest-to-host advisories in 2026 (for example CVE-2026-81627, i386 VAPIC). Google doesn't publish which of them its fork carries. They need a malicious guest. Ours runs Google's own signed image and our test binaries, the console and adb ports listen on localhost only, and the emulator is never shipped. Reviewed, accepted for a test tool. Re-check at every milestone, and keep the emulator on the latest stable.

**vcpkg `x64-android-ytm`.** All ten ports built and installed at API 30 with the same flags as arm64: openssl 3.5.10 (26 min, under load), nghttp2, zlib, brotli, curl 8.23.0 `[brotli,http2,openssl,ssl]`, miniaudio, nlohmann-json, quickjs-ng (6.7 min), sqlite3, valijson. The curl 8.24.0 watch item below applies here too.

## Audit 2026-12-29: Android toolchain (Phase 14.0, ADR-0248)

**Result: every new pin is verified and no advisory is open for what we build.** Three findings changed the plan, and each is reviewed below: **OpenSSL 3.6 is out of support**, so Android uses an overlay of **3.5.10 LTS**. **Gradle 9.5.1**, which Qt's template wraps, has **12 advisories**, so our APKs build with **9.9.4**. And **Qt 6.12.1 has two FreeType CVEs** that matter on Android, where FreeType draws every glyph, so the 6.12.2 bump is a watch item. Nothing is installed on a phone.

```mermaid
flowchart LR
    SRC["Qt 6.12.1 source archives<br/>(tools/qt-6.12.1.sha256)"] --> QA["Qt for Android arm64-v8a<br/>C:\dev\Qt\6.12.1\android_arm64_v8a"]
    HOST["host Qt msvc2022_64<br/>(QT_HOST_PATH)"] --> QA
    NDK["NDK r30 30.0.16248370<br/>(byte-compared with Google's zip)"] --> QA
    NDK --> VC["vcpkg arm64-android-ytm<br/>(OpenSSL 3.5.10 overlay)"]
    QA --> APK["app-android-hello APK<br/>(androiddeployqt + Gradle 9.9.4)"]
    VC --> ENG["engine (compile probe)"]
    JDK["Temurin 21.0.13.1+2"] --> APK
    GC["Gradle cache<br/>(tools/verify-gradle-cache.py)"] --> APK
```

**Android SDK and NDK (already installed by Android Studio's SDK manager; nothing new downloaded into the SDK).** Qt 6.12's supported configuration is NDK r30 (Clang 21), JDK 21, build-tools 37.0.0, platform android-37, min API 28; our minSdk is **30** (Android 11, ADR-0260), and Qt is built for 28, which runs on 30 and up. To verify what was on disk, the three archives were downloaded again from `dl.google.com` into a scratch folder, checked against the SHA-1 in Google's signed-over-HTTPS repository manifest `repository2-3.xml` (all three on `channel-0`, stable), then unpacked and compared file by file with the installed trees (`C:\dev\android-verify\scripts\compare.py`). Each installed tree has exactly one extra file, the `package.xml` sdkmanager writes.

| Component | Pin | Provenance | CVE check |
|---|---|---|---|
| Android NDK | r30, `30.0.16248370` ("Latest LTS") | `android-ndk-r30-windows.zip` SHA-1 `9bf167a1985fa7d4a036186b78f702eab9179408` = manifest; **8627 of 8627 files byte-identical** | OSV commit `83bbb5ac` (tag r30): 0; NVD: nothing for r30 |
| Android SDK build-tools | `37.0.0` | `build-tools_r37_windows.zip` SHA-1 `e9c97e26b5b5678002e9d3fed632c841ae62d99f` = manifest; 169 of 169 identical | NVD/OSV: none |
| Android SDK platform | `android-37.0` (`platform-37.0_r02.zip`) | SHA-1 `ed8ebf7f8822a4de5686d427f237d2fa30ff7410` = manifest; 11384 of 11384 identical | n/a (stubs, never shipped) |
| JDK | Temurin `21.0.13.1+2` | `java.exe` Authenticode valid, signer `CN=Eclipse Foundation`; it's the Latest 21 release on adoptium/temurin21-binaries (2026-11-18) | OSV/NVD: no open record for 21.0.13.1 |
| Gradle (Qt's bundled wrapper, builds Qt's own Java jars) | `9.5.1` | wrapper jar SHA-256 `497c8c2a…a9c7` and dist `bafc141b…7b031f` = gradle.org/release-checksums | **12 advisories**, reviewed below |
| Gradle (our APKs) | `9.9.4` | dist SHA-256 `b2e9488498a2495d12f499d55c9a16fc48b1961ef051d384e13276e333de9f9b` and wrapper jar `621008af…cdaf8` = gradle.org/release-checksums; the dist hash is pinned as `distributionSha256Sum` in `tools/android-hello/android/gradle/wrapper/gradle-wrapper.properties`, so the wrapper refuses any other file | OSV Maven `org.gradle:gradle-core` 9.9.4: 0 |
| Android Gradle Plugin | `9.2.1` (Qt 6.12's template) | Google Maven, checked by `tools/verify-gradle-cache.py` | OSV Maven `com.android.tools.build:gradle`: 0; no Android security bulletin entry |
| Gradle cache (AGP and its Maven dependencies) | `GRADLE_USER_HOME=C:\dev\gradle` | `tools/verify-gradle-cache.py` re-hashes every cached jar/pom/module (SHA-1 = its cache folder name) and compares it with the `.sha1` published next to it on Google Maven, Maven Central or the Gradle plugin portal: **389 of 389 files (201 module versions) OK** after the APK build, 152 against Google Maven and 237 against Maven Central (322 of 322 after Qt's own resolve) | covered by AGP row |
| OpenSSL (Android only, curl's TLS) | **3.5.10 LTS**, overlay `ports/openssl` | release tarball from github.com/openssl/openssl releases, SHA-256 `809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03` = published `.sha256`; **PGP signature Good** from subkey `C46E D3F2 CBEF DA1F DAAD A442 64ED 7B1D CCE7 1CB2` of `B146 647E 45A7 B339 47AB 226B 2A2C 87D1 6169 2D40`, a key listed on openssl-library.org/source (checked in a throwaway `GNUPGHOME`); the portfile pins the SHA-512 | OSV commit `938b2b47` (tag `openssl-3.5.10`): **CVE-2026-72896**, reviewed below |
| MSYS2 make 4.4.1-3, perl 5.42.3-2 (build only, OpenSSL's Configure) | vcpkg baseline | SHA-512 pinned in vcpkg's `vcpkg_acquire_msys.cmake` at our baseline | never shipped |
| Qt for Android (qtbase, qtshadertools, qtsvg, qtimageformats, qtdeclarative) | 6.12.1 | **the same archives and SHA-256 pins** as the desktop build (`tools/qt-6.12.1.sha256`, shared code in `tools/qt-source.ps1`) | see Qt row below |

**OpenSSL: why 3.5.10 and not the baseline's 3.6.5.** On Android, curl has no Schannel, so `curl[ssl]` resolves to OpenSSL; it's a new dependency on this platform only (Windows still uses Schannel, and its vcpkg graph is unchanged). openssl-library.org/source lists the supported lines as 4.1, 4.0 and **3.5 LTS (EOL 2030-04-08)**: 3.6 got 13 months as a non-LTS line and is out of support, so 3.6.5 would get no more fixes. 4.x is a major API change for one dependency we don't call directly; 3.5 LTS is the conservative pick. mbedTLS was considered and rejected: its 3.6 LTS ends 2027-03-28. The overlay is vcpkg's own 3.6.5#2 port (same 10 patches, which all apply) built from the signed release tarball instead of a git ref. Two changes for 3.5: OpenSSL's 3.5 Makefile has no `build_inst_sw` target (`build_sw` is the 3.5 one), and on Android the Configure options drop what we don't use: `no-tests no-docs no-dtls no-rfc3779 no-srp no-ssl3 no-comp no-engine no-dynamic-engine`. The triplet sets `OPENSSL_NO_AUTOLOAD_CONFIG`, so the library never reads an `openssl.cnf`.

- **CVE-2026-72896 (3.5.10, reviewed, not affected):** CCM nonce truncation in the `EVP_CIPHER` CCM path. The advisory itself says OpenSSL's TLS implementation sets the parameters before the key and never reaches the path. We only use OpenSSL through curl's TLS. Allowlisted.
- **The Dec 22 and Dec 29 advisories** are all Low and fixed in 3.5.11, which isn't tagged yet (404 on 2026-12-29). Watch item: move the overlay to 3.5.11 when the tarball and its signature are published.

**Gradle 9.5.1 (Qt's bundled wrapper): 12 advisories, reviewed.** OSV finds them only under the Maven name `org.gradle:gradle-core` (the commit query and `gradle-tooling-api` both return 0). They are GRADLE-2026-0003 to -0012, -0014 and -0015 (GHSA-mvvg-497x-hmj8, GHSA-xwqc-3h47-hg64, GHSA-j5m7-59rp-24f5, GHSA-pcp8-98xm-c6pr, GHSA-gqrr-4j89-5267, GHSA-3cfg-jpcr-gfp3, GHSA-35pj-rg5r-8rpv, GHSA-4mf6-7pm2-6wm8, GHSA-7f7r-77ff-fr6f, GHSA-99wf-vhq9-wm2x, GHSA-586q-8676-p43g, GHSA-882j-w269-vr32), all fixed in 9.9.4; the 9.5.x fixes are subscription-only. 9.5.1 ran once, at Qt build time, on Qt's own `src/android/jar` project:

| Class | Advisories | Why it doesn't reach us |
|---|---|---|
| Gradle daemon and local registry issues | several | need a second local user on this single-user build machine |
| TestKit | GRADLE-2026-0012 | Linux only; no TestKit |
| SFTP repositories, dependency verification metadata, `includeModule` filters | -0010, -0011, -0015 | not used: Qt's Gradle files have no SFTP repo, no verification metadata and no `includeModule` (grep), no `.kts` and no `buildSrc` |
| Version-catalog and Kotlin DSL injection | several | need a malicious build script or a malicious publisher; Qt's scripts come from the verified Qt archive and no remote catalog is used |
| Fallback after a TLS failure | GRADLE-2026-0005 | mitigated: every file it fetched was checked afterwards by `tools/verify-gradle-cache.py` |

Our own APKs use 9.9.4 (`tools/android-hello/android/gradle/wrapper/gradle-wrapper.properties` overrides the wrapper of Qt's template: androiddeployqt copies the target's `QT_ANDROID_PACKAGE_SOURCE_DIR` after the template). AGP 9.2.1 builds with Gradle 9.9.4: the hello APK built clean (`BUILD SUCCESSFUL`, 35 tasks). Gradle prints a generic deprecation notice (incompatible with Gradle 10); that's for the Qt 6.13 template bump to deal with.

**Qt 6.12.1 on Android.** Same pins and the same OSV result (0) as the desktop rows. The vendor page (qt.io/security-advisories) lists five 2026 advisories against 6.12.1: CVE-2026-149259 and CVE-2026-149248 (Qt Interface Framework) and CVE-2026-150057 (QHttpServer) are in modules we don't build. **CVE-2026-124632** (FreeType bitmap-font information disclosure) and **CVE-2026-124650** (stack overflow with color fonts) are in Qt's bundled FreeType, which on Android renders every font. The app ships no font files and loads none at run time (no `FontLoader`, no `addApplicationFont`), so only the system's fonts reach FreeType: reviewed, low risk, but **move both Qt builds to 6.12.2 when it ships** (not released on 2026-12-29). Hardening in the Qt for Android build, from its configure summary: stack protector, libc++ hardening, RELRO + `-z now`, `-ftrivial-auto-var-init=pattern`. Stack-clash protection is off: Qt's configure skips its test for every Clang (kitware issue 21998), although NDK Clang supports it on aarch64; the vcpkg triplet turns it on for our dependencies. OpenSSL and SQL are off in Qt (`-no-openssl -no-feature-sql`): the app's network goes through the engine's curl.

**vcpkg for `arm64-android-ytm`** (triplet `triplets/arm64-android-ytm.cmake`, mirrors `x64-windows-ytm`): static libraries, `-fstack-protector-strong -fstack-clash-protection -fPIC -ftrivial-auto-var-init=pattern`, `-D_FORTIFY_SOURCE=2` (release), `-z relro -z now -z noexecstack -z max-page-size=16384` (Android 15+ 16 KB pages), and the same per-port settings as Windows for sqlite3 and curl. Ports and versions are the baseline's (no change to `vcpkg.json` pins); `webview2` and `wil` are already Windows-only by the manifest's `platform` field. All ten target ports built and installed at API 30 (the arm64 compile at API 28 had also passed before the minSdk decision): openssl 3.5.10 (8.2 min), nghttp2 1.71.0, zlib 1.4, brotli 1.2.1, curl 8.23.0 `[brotli,http2,openssl,ssl]`, miniaudio 0.11.26, nlohmann-json 3.12.0#2, quickjs-ng 0.18.0#1, sqlite3 3.54.1 `[omit-load-extension]`, valijson 1.1.4. gtest (tests feature) is not built for Android.

**curl 8.23.0: 19 new advisories (all platforms, not just Android).** `tools/cve-check.ps1` now reports CURL-CVE-2026-111480 to -125701. curl's `vuln.json` dates them 2026-12-09, all fixed in **curl 8.24.0** (same day). Six are Medium. They include Schannel advisories (our Windows TLS: refcount UAF, TLS 1.3 setting, automatic session resumption), OpenSSL-provider use-after-frees (our Android TLS), and core UAFs (pause from a callback, `duphandle` header list, failed-redirect upload reader). They are **not allowlisted**: the fix is a vcpkg baseline with curl 8.24.0, which changes the Windows build too and is outside this toolchain step. The local vcpkg clone (2026-11-25) doesn't have it yet. Nothing on Android ships curl yet, because the engine doesn't compile there.
## Audit 2026-12-30: utf8proc 2.12.0 and libcrypto in the engine (Phase 14.1.2, 14.1.4)

**Result: utf8proc 2.12.0 is added (Android search folding; on Windows only in the tests feature) and passes the gate with no advisory. OpenSSL 3.5.10 is still the newest 3.5 LTS release, and its one allowlisted CVE still doesn't reach us now that the engine calls libcrypto directly. A Windows build of OpenSSL for the tests was rejected (it would bring three unaudited build tools, two with fixes pending); the POSIX crypto backend runs the shared vectors in the pinned Alpine image instead.** `tools/cve-check.ps1`: 54 pins, 13 advisories reviewed, 0 unreviewed, 0 errors.

**utf8proc (new).** The Android search fold needs NFKD and lower-casing; the NDK's ICU C API starts at API 31 and our minSdk is 30 (ADR-0260), so 14.1.4 uses utf8proc (one C file plus generated Unicode tables, MIT).

| Check | Result |
|---|---|
| Version | **2.12.0**, the newest release (2026-09-25, released by maintainer stevengj); Unicode 17 tables. The vcpkg baseline port is the same version (port last changed `a3f46e12`, 2026-09-26), so no overlay |
| Repository | github.com/JuliaStrings/utf8proc (moved from JuliaLang/utf8proc; GitHub redirects) |
| Tag | `v2.12.0` = commit `79cdd5ab40c79afa559f689ffc13b76812dee1ac`, signature verified by GitHub |
| Archive | the port's SHA-512 (`364ea5a8…93725`) matches the GitHub tag archive we downloaded, and its contents are byte-identical to the maintainer's release asset `utf8proc-2.12.0.tar.gz` (SHA-256 `a393fbef160835fb315bc3e91ba8d86f7a73a7cec9e6198b6c60b848b498bfeb`, the digest GitHub shows for the asset) |
| CVE | OSV commit query: 0; OSV Debian `utf8proc`: 0; NVD keyword `utf8proc`: 0; GHSA repository advisories: 0 |
| Install scripts | plain CMake library build; the only `file(DOWNLOAD)` is under testing, which the port turns off (`UTF8PROC_ENABLE_TESTING=OFF`) |
| Linkage | Android: static (`arm64-android-ytm`). Windows: the tests feature only (`SearchFoldParity`, `ytm_search_utf8proc_tests`), a DLL next to the test programs; the shipped app never loads it. The Windows triplet was not changed, because a triplet edit changes the ABI hash of every port |

**OpenSSL 3.5.10, re-checked.** Still the newest 3.5.x on github.com/openssl/openssl releases (2026-12-01; 4.1.1 and 4.0.4 are the other lines); 3.5.11 is not tagged, so the watch item stays. Since 14.1.2 the engine calls libcrypto itself on Android: `EVP_Digest` (SHA-1/256/512), `HMAC`, and EVP AES-256-GCM. **CVE-2026-72896** (CCM nonce truncation) is still not reachable: no CCM cipher anywhere in `engine/`; the allowlist reason now says so. The Android build adds **`no-legacy`** (the engine needs only the default provider), so the Configure options now cover the 14.1.2 gate list (the portfile change; this worktree's Android tree was not rebuilt with it because the disk was full, the container check below was): `no-legacy no-engine no-apps no-docs`, plus `no-dtls no-rfc3779 no-srp no-ssl3 no-comp no-dynamic-engine no-tests no-autoload-config`.

**Rejected: OpenSSL for x64-windows to run the vectors on the desktop.** vcpkg's OpenSSL build on Windows needs Strawberry Perl 5.42.2.1, NASM 3.01 and jom 1.1.7, three build tools that haven't been through this gate. Perl 5.42.2.1 has three NVD entries fixed in 5.42.3 (CVE-2026-8376, CVE-2026-13221, CVE-2026-57432; Strawberry 5.42.3.2 is out), and NASM 3.02 is out. It would also put OpenSSL in the Windows graph, which this file keeps out (Schannel). Instead `tools/android/check-crypto-posix.ps1` (BUILD.md) builds libcrypto 3.5.10 from the verified tarball (SHA-512 = the portfile pin) with the Android Configure options inside the pinned `node:26.13.1-alpine3.23@sha256:39d8c143…` image already audited for the Jam server, and runs the same known-answer suite as `ytm_engine_tests` against `Platform/Posix/Hash.cpp`, `AesGcm.cpp` and `SecureMemory.cpp`. Result 2026-12-30: **0 failures** (SHA-1/256/512, RFC 4231 HMAC, RFC 5869 HKDF and its limits, AES-256-GCM cases 13 to 16, plus 200 random HKDF cross-checks against OpenSSL's `EVP_KDF`). The container installs `build-base perl linux-headers` from Alpine's signed repositories; nothing reaches the host or a shipped build.

## Audit 2026-12-30: curl 8.24.0 overlay (security update, ADR-0270)

**Result: curl moves from 8.23.0 to 8.24.0, the newest release, and `tools/cve-check.ps1` passes again.** 8.23.0 had **19 advisories** (curl's `vuln.json`, all dated 2026-12-09, all fixed in 8.24.0 the same day; six Medium): CURL-CVE-2026-111480 to -111484, -111878, -111950 to -111954, -115528, -115529, -124332 to -124335, -125700, -125701. Some reach our build: the **Schannel** ones (-124335 refcount UAF, -115529 automatic client session resumption, -124332 user-set TLS 1.3 ignored on old Windows), the core UAFs (-111480 pause from inside a callback, -125700 borrowed header list after `duphandle`, -111954 upload reader after a failed redirect), -111950 (TLS session cache reused across schemes) and -124333 (pinning bypass with early data). The OpenSSL, GnuTLS, wolfSSL, libssh2, SCP, cookie-jar, `-OJ` tool and HTTP/3 ones don't, because we build none of those, but the bump fixes all of them anyway, and Android's `curl[openssl]` gets them too.

```mermaid
flowchart LR
    T["curl-8.24.0.tar.gz<br/>curl.se/download"] --> H{"SHA-256 = curl.se/info<br/>SHA-512 pinned in portfile"}
    A[".asc signature"] --> G{"gpg --verify<br/>throwaway GNUPGHOME"}
    K["key 27ED…12C2<br/>= curl docs/VERIFY.md"] --> G
    H --> P["ports/curl overlay<br/>(vcpkg's baseline port, unchanged)"]
    G --> P
    P --> B["curl[brotli,http2,ssl,sspi]<br/>x64-windows-ytm (Schannel)"]
```

**Route: an overlay port, not a new baseline.** `ports/curl` is vcpkg's own curl port at our baseline `2ab92b4e`, copied byte for byte (portfile, `dependencies.patch`, cmake wrapper, usage, all features including `openssl` for Android and `sspi`), with one change: the source is the official release tarball (`vcpkg_download_distfile`, SHA-512 pinned) instead of GitHub's on-the-fly archive. Because the release tarball already carries the final `curlver.h` (`8.24.0`, `2026-12-09`), the port's two `curlver.h` edits are dropped. vcpkg master's curl port for 8.24.0 differs from ours only in the version and archive hash, with an identical `dependencies.patch`, and the patch applies to the 8.24.0 tarball with line offsets only. A baseline move was rejected: it changes every port and vcpkg's scripts at once. The triplet's curl hardening (HTTP(S) only, no NTLM/Negotiate/Digest/AWS/Bearer, no cookie/HSTS/alt-svc/netrc engines, no MIME/WebSockets/DoH) is unchanged, and so is the feature set vcpkg resolves: `curl[brotli,core,http2,ssl,sspi]`.

| Check | Result |
|---|---|
| Version | **8.24.0** (2026-12-09). curl.se/info says it's the newest; next release 2027-02-03 |
| Archive | `https://curl.se/download/curl-8.24.0.tar.gz`, 4,534,211 bytes. SHA-256 `879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4` = curl.se/info. SHA-512 `54c0058c…44cbe4` pinned in `ports/curl/portfile.cmake`, so vcpkg refuses any other file |
| Signature | `curl-8.24.0.tar.gz.asc`: **GOODSIG / VALIDSIG** from RSA key `27ED EAF2 2F3A BCEB 50DB 9A12 5CC9 08FD B71E 12C2` (Daniel Stenberg), made 2026-12-09, checked in a throwaway `GNUPGHOME` with only `daniel.haxx.se/mykey.asc` imported |
| Key | Fingerprint matches the one curl publishes in `docs/VERIFY.md` at tag `curl-8_24_0` (fetched from GitHub, a second origin) |
| Mirror | The GitHub release assets (`curl-8_24_0`) are byte-identical: same `.asc`, same tarball SHA-256. The portfile lists GitHub as the fallback URL; the SHA-512 is what counts |
| Tag | `curl-8_24_0` = commit `e84766b621302deca6061aa5687a24e73bfaabbe` (`git ls-remote`). OSV commit query: **0** (8.23.0's `3163ec06`: the 19 above) |
| `vuln.json` | 0 records affect 8.24.0 |
| Install scripts | Same portfile logic as vcpkg's baseline port; nothing new runs at install time |

**Verified in the build (2026-12-30).** vcpkg built `curl[brotli,core,http2,ssl,sspi]:x64-windows-ytm@8.24.0` from the overlay ("Applying patch dependencies.patch", installed `curlver.h` = 8.24.0). `HttpClient.CurlBuildIsHttpOnlyWithoutRiskyAuthOrCookieEngine` reads `curl_version_info()` at run time: only `http`/`https`, no NTLM/SPNEGO/Kerberos, SSL + HTTP/2 + brotli on, backend Schannel. A loopback-only Schannel smoke (throwaway program and `openssl s_server` on 127.0.0.1 with a self-signed certificate, outside the repo, no external traffic) completed a handshake and an HTTP 200 with the certificate as `CAINFO`, and was refused without it (`SEC_E_UNTRUSTED_ROOT`) and for the wrong host name. `win-debug` builds clean (no warnings) and `win-release` configures with the same curl package (ABI `fd0e99dd…`). `ctest --preset win-debug` (live and Jam labels excluded): 844 tests, 838 passed in the parallel run; the 6 failures were timing budgets on a machine saturated by parallel Android builds (Player underrun counts, TaskPool shutdown, SearchEngine 20 ms debug bound, PageCache cold start). Run alone, all but `PageCache.AColdStartReadsAFullCacheQuickly` passed, and that one's time followed the CPU load (516 ms at 51 %, 1.4 s at 100 %, budget 500 ms). None of the six touch the HTTP stack. `ytm_qml_tests` passed (236 s).

## Audit 2026-12-30: curl[websockets] (feature change, ADR-0275, ROADMAP 14.1.7)

Not a new library: the same signed curl 8.24.0 tarball and overlay, with the port's `websockets` feature turned on and `-DCURL_DISABLE_WEBSOCKETS=ON` removed from all three triplets (a triplet's `VCPKG_CMAKE_CONFIGURE_OPTIONS` come after the port's feature options, so the triplet line would have won). Android needs it for the Jam and Connect sockets (no WinHTTP there); Windows gets it so the same curl transport runs in the conformance tests next to WinHTTP.

| Check | Result |
|---|---|
| Version | 8.24.0, unchanged (overlay SHA-512 unchanged) |
| Advisories | 0 records in `vuln.json` and on OSV affect 8.24.0 (Audit above). WebSocket history: CURL-CVE-2025-10148 (predictable mask, 8.11.0 to 8.15.0) is fixed since 8.16.0 |
| Exposure | `ws`/`wss` appear in `curl_version_info()->protocols`. `HttpClient` sets `CURLOPT_PROTOCOLS_STR` to `https` (`http` for loopback) and redirects to `https` only, so no YouTube, update or Spotify request can become a WebSocket. Only `CurlJamTransport` opens `ws`/`wss`, with its own protocol list |
| Lock | `docs/dependencies.lock.json` curl entry lists `features`; `tools/cve-check.ps1` now fails when the manifest's feature list differs from it |
| Tests | `HttpClient.CurlBuildIsHttpOnlyWithoutRiskyAuthOrCookieEngine` allows `ws`/`wss` and requires `wss` |

## Re-check 2026-11-28: every pin (nothing upgraded)

**Result: no pinned component is affected by a known, unmitigated vulnerability.** One advisory matches a pinned version and is reviewed as not affecting us (SQLite CLI, below). One fix isn't released for our Redis line yet: we're exposed only in theory (mitigated, below). The table is the CVE result for every row in the older sections below, as of today; their own CVE columns record what was known at their audit date.

**How it was checked.** OSV.dev `/v1/querybatch` for every pin: npm and NuGet packages, the Go module (Caddy), GitHub Actions, and **the release-tag commit** of every C/C++ project and runtime (resolved with `git ls-remote`; the method was validated with curl 8.11.0's commit, which returns 99 records). We also checked NVD (keyword search, CVEs published 2026-11-20 to 11-28), GitHub Security Advisories (each upstream repo's own advisories as well as the reviewed database), and the vendors' own pages: curl's `vuln.json`, sqlite.org/cves.html, qt.io/security-advisories, the Microsoft Edge security release notes, nodejs.org's release index (`security` flag), Caddy's and Redis's release notes, and the Docker Hub digests of every pinned image. In `server/jam` (Node 26.13.1, `npm ci --ignore-scripts` from the lockfile), `npm audit` found **0 vulnerabilities**, and `npm audit signatures` verified **10 registry signatures and 2 attestations**. The new `tools/cve-check.ps1` (next section) reproduces the OSV and npm part.

**OSV lag, seen today:** OSV hasn't indexed GHSA-37g9-w4hg-h9qr (ws, 2026-11-12) or the five Caddy advisories of 2026-11-04 (GHSA-f278-mgc7-46j3 and others), and npm audit doesn't report GHSA-37g9 either: repository advisories reach the reviewed databases days to weeks later. Its Go and GitHub Actions data also misses known old advisories (Caddy 2.11.5, `actions/download-artifact` 4.1.2 both come back clean). So a clean automated run is a floor; the milestone re-check still reads the vendor pages.

| Component | Pin | Last audit | 2026-11-28 result |
|---|---|---|---|
| curl (schannel, HTTP/HTTPS only) | 8.23.0 | 11-25 | **Not affected.** `vuln.json`: nothing published after 8.23.0 (2026-10-14); every record's fix is ≤ 8.23.0. Next release expected early December. OSV commit: 0 |
| nghttp2 | 1.71.0 | 11-25 | Not affected. OSV commit: 0; newest repo GHSA is GHSA-6933-cjhr-5qg6 (fixed before 1.70) |
| zlib | 1.4 | 11-25 | Not affected. OSV commit: 0; no newer release |
| brotli | 1.2.1 | 11-25 | Not affected. OSV commit: 0; the two brotli NVD hits this week are in actix-http and MISP, not the library |
| sqlite3 | 3.54.1 | 11-26 | **Reviewed, not affected: CVE-2026-119586** (published 2026-10-30, OSV `last_affected` = the 3.54.1 commit): command injection through the **CLI shell's** `.recover` output. sqlite.org: "not a bug in the core SQLite library". We ship only `sqlite3.dll` (no `tool` feature, checked in `out/dist`) and never open user-supplied databases. Allowlisted in `docs/cve-allowlist.json` |
| quickjs-ng | master `e74f8971` | 11-26 | Not affected. OSV commit: 0. One upstream commit since the pin (`8e7b152c`, 2026-11-26: `ArrayBuffer.prototype.transfer` throws RangeError instead of TypeError), a spec fix, not memory safety; no new GHSA since 2026-07-31; no release after v0.18.0 |
| nlohmann-json | 3.12.0 | 11-25 | Not affected. OSV: 0 |
| valijson | 1.1.4 | 11-25 | Not affected. OSV: 0. 1.1.5 (2026-11-23) has no advisory; still aging |
| miniaudio | 0.11.26 | 11-25 | Not affected. OSV: 0 |
| webview2 SDK (NuGet) | 1.0.4370.26 | 11-25 | Not affected. OSV NuGet: 0 |
| wil | 1.0.260126.7 | 11-25 | Not affected. OSV: 0 |
| gtest (tests only) | 1.18.0 | 11-25 | Not affected. OSV: 0 |
| Qt (qtbase, qtdeclarative, qtsvg, qtimageformats; qtshadertools build-only) | 6.12.1 | 11-25 | **Not affected.** Two new Qt CVEs were published on 2026-11-27, both fixed in 6.12.1 per qt.io. **CVE-2026-123706** is an out-of-bounds write in Quick VectorImage with certain SVGs, on GPUs without 32-bit index buffers (affects 6.9.0 to 6.12.0); we don't ship the VectorImage module either, since `qml/QtQuick/VectorImage` in dist holds only an empty `Helpers` folder and there's no `Qt6QuickVectorImage.dll`. **CVE-2026-118968** is a WAV decoding DoS in Qt Multimedia (6.11.0 to 6.12.0), a module we don't ship. No Qt advisory lists 6.12.1 as affected. OSV commit queries: 0 |
| DirectX Shader Compiler (`dxcompiler.dll`, `dxil.dll`) | 1.8.2502.11 | **new row** | Not affected. Shipped by windeployqt from Windows SDK 10.0.26100 for Qt's D3D12 backend, Microsoft-signed (Authenticode valid). NVD: no records; OSV NuGet `Microsoft.Direct3D.DXC`: 0. It only compiles our own build-time shaders. It was never listed here, so it now has a row in the lock file |
| WebView2 Fixed Version runtime (dev builds) | 158.0.4370.45 | 11-25 | Current. It *is* the newest Edge Stable security release (2026-11-25); the in-the-wild CVE-2026-125350 was fixed in 157.0.4341.46. Release builds use the Evergreen runtime |
| Inno Setup (build tool) | 7.1.1 | 11-26 | Not affected. NVD/OSV: only CVE-2025-15595 (≤ 6.2.1). 7.2.0 (2026-11-23) is **7.2.0-preview-1, a pre-release**: stay on 7.1.1. Correction: `57f93bac` is the annotated tag object, and the release commit is `2527da77` (both resolve to the same release) |
| Node.js (image + server dev) | 26.13.1 | 11-26 | Not affected. Still the newest 26.x and flagged `security` in nodejs.org's index; there's no release after it except 27.0.0 alphas |
| ws | 8.23.0 | 11-26 | Not affected (OSV, npm audit: 0). **8.23.1 (2026-11-27)** is a bug-fix release with no advisory: it parses `permessage-deflate` window bits strictly (we turn compression off), checks `Sec-WebSocket-Version` strictly, handles errors from redirect requests (client side) and stops masking cross-realm ArrayBuffers in place. Optional; see the recommendations |
| postgres, prom-client, @opentelemetry/api, tdigest, bintrees | 3.4.9, 15.1.3, 1.10.0, 0.1.3, 1.0.2 | 11-27 | Not affected (OSV, npm audit: 0). New: npm marks **prom-client 15.1.3 deprecated** ("replaced by @prometheus-io/client"). That's not a vulnerability, but the 15.x line may stop getting fixes: a watch item |
| typescript, @types/node, undici-types, @types/ws (dev) | 6.0.3, 25.9.9, 7.24.6, 8.18.2 | 11-26 | Not affected. OSV: 0 |
| Caddy | 2.11.9 (digest unchanged on Docker Hub) | 11-28 | Not affected. Five repo advisories of 2026-11-04 (php_fastcgi dot-segments, file_server key exposure through a `./caddy` data-dir fallback, rewrite re-decoding, `/file/./` matching, GHSA-r766-rf9f-588h) affect ≤ 2.11.7 and are fixed in 2.11.8; we run 2.11.9 and use none of those directives. OSV Go + commit: 0 |
| Redis (Phase 11 stack) | 8.10.3 (digest unchanged) | 11-27 | **Affected in theory, mitigated.** Redis #16127 binds TLS session resumption to its listener and to the checks that admitted the client. It shipped as a *security fix* in 8.12-rc3/8.12.0 and isn't on the 8.10 branch. The attack is resuming a session on another listener (the cluster bus) or after `tls-auth-clients` / `tls-expected-peer-name` change at runtime. Our nodes have one TLS listener each (`--port 0 --tls-port 6379`; Sentinel is a separate process), no cluster mode, and TLS settings fixed at start; the `jam` ACL user has no `CONFIG`. The 8.10 branch also carries an unreleased ZRANGESTORE use-after-free fix (#16153); the `jam` ACL doesn't grant `ZRANGESTORE`. Correction to the Phase 11 row: Redis **does** use TLS (M11-26), it isn't "no TLS". OSV commit: 0 |
| PostgreSQL | 18.7 (digest unchanged) | 11-27 | Not affected. This week's NVD Postgres hits are pgjdbc, PEM, psqlODBC and FDW extensions, none of which we use; OSV commit: 0 |
| HAProxy | 3.2.27 (digest unchanged) | 11-27 | Not affected: no new NVD record; still the newest 3.2. Manual check (no OSV coverage) |
| Prometheus, Grafana (OSS), Toxiproxy | 3.16.0, 13.2.7, 2.13.0 (digests unchanged) | 11-27 | Not affected. CVE-2026-10084 (Grafana, 2026-11-24) is Enterprise SAML single logout: we run the OSS image with no SAML. OSV commit: 0 |
| AL2023 hosts (docker, containerd, runc, SSM agent, dnf-automatic) | as in the AWS table | 11-28 | No new NVD records for runc/containerd this week; `dnf-automatic` applies ALAS updates daily. **Corrected 2026-12-10 (ADR-0237):** it applied nothing (AL2023 keeps `dnf` on the AMI's release); the daily `unrecorded-jam-os-update.timer` (`--releasever=latest --security`) replaced it |
| GitHub Actions (checkout, cache, upload/download-artifact, attest-build-provenance) | SHA-pinned | 11-26 | OSV GitHub Actions: 0, though coverage there is weak (see above) |

**Recommended upgrades (for you to decide; nothing was changed):**

| Component | Now | Recommend | Why | Provenance notes for the new pin |
|---|---|---|---|---|
| Redis (Phase 11 stack) | 8.10.3 | **8.10.4 when it ships**, or 8.12.x once it's two weeks old (8.12.0 GA was 2026-11-22, so not before 2026-12-06) | #16127 TLS resumption binding (mitigated for us) and #16153 ZRANGESTORE UAF (not reachable) | Docker Official Image `library/redis`, pin the `-alpine` index digest, built from docker-library/redis; release notes on github.com/redis/redis |
| ws | 8.23.0 | Optional 8.23.1 after 2026-12-11 (two weeks old) | Hardening only: stricter header parsing; no advisory | Same sole maintainer (lpinca), registry `ws`; re-run `npm audit signatures`; diff `lib/` against 8.23.0 (four small fixes, #2355, #2358, #2359, #2367) |
| prom-client | 15.1.3 | No change now. Evaluate `@prometheus-io/client` at the next server milestone | Upstream deprecation, not a vulnerability | New package name and new maintainers: run it through the full gate (owners, provenance, dependency tree) before switching |

## Automated CVE check (`tools/cve-check.ps1`)

```mermaid
flowchart LR
    VJ["vcpkg.json + baseline<br/>(git show in VCPKG_ROOT)"] --> X{"cross-check<br/>pins vs lock"}
    OV["ports/*/portfile.cmake REF"] --> X
    LK["docs/dependencies.lock.json<br/>(release commits, other pins)"] --> X
    PIN["files that pin<br/>(Dockerfile, setup.sh, compose,<br/>build-qt.ps1, workflows)"] --> X
    NL["server/jam/package-lock.json"] --> Q
    X -- "drift: exit 2" --> E((fail))
    X --> Q["one POST /v1/querybatch<br/>names, versions, commits only"]
    Q --> OSV[("OSV.dev")]
    NA["npm audit --omit=dev --json"] --> R
    OSV --> R{"advisory ids<br/>vs docs/cve-allowlist.json"}
    R -- "unreviewed: exit 1" --> E
    R -- "all reviewed: exit 0" --> OK((pass))
```

- **What it reads:** `vcpkg.json` (direct and `tests` dependencies, `overrides`) and the port versions at its `builtin-baseline`. Those come from `versions/baseline.json` in the local vcpkg clone (`-VcpkgRoot`, else `VCPKG_ROOT`, else `C:\dev\vcpkg`). It also reads the overlay portfiles, `docs/dependencies.lock.json`, and every package in `server/jam/package-lock.json`, dev ones included.
- **The lock file:** `docs/dependencies.lock.json` gives each vcpkg port its upstream release commit (the query OSV understands for C/C++ projects) and lists the pins that no manifest holds: Qt, Node, Caddy, the images, Inno Setup, DXC, the WebView2 runtime and the GitHub Actions. Each entry has a `check` (a file that must contain the exact pinned string) or is compared with the baseline or portfile, so **a pin changed without updating the lock file fails the check** (exit 2). When you bump a pin, update its version, tag and commit there in the same commit.
- **Network:** two destinations only. One POST to `https://api.osv.dev/v1/querybatch` sends ecosystem, name and version, or a commit hash; names and versions are refused unless they match a strict pattern. `npm audit` sends the lockfile's names and versions to the npm registry. Nothing else is fetched (no `/v1/vulns` details, no GitHub). Responses are data: advisory ids must match `^[A-Za-z][A-Za-z0-9._:-]{2,63}$`, so anything else shows as `<malformed id>` and counts as unreviewed. Text is stripped of control characters, and nothing from a response is run.
- **Allowlist:** `docs/cve-allowlist.json` holds reviewed advisories as `id` + `component` + `version` + `reason` + `reviewed`. An entry matches only that exact version, so a bump brings the advisory back. Entries that match nothing are printed as notes.
- **Exit codes:** 0 means no unreviewed advisory; 1 means unreviewed advisories; 2 means the check couldn't run (network, parse error, lock drift, missing vcpkg clone or npm).
- **Wired in:** `tools/package.ps1` runs it before the build and stops on exit 1 or 2 (`-SkipCveCheck` bypasses it, for offline packaging only). The local CI (`tools/ci/run-ci.ps1`) runs it as the `cve` step: a failure makes the run red but doesn't stop build and test.
- **Limits:** OSV lags (see the re-check above). There's no coverage for HAProxy or the WebView2 runtime (both printed as `manual check`), and none for OS packages inside the images (no image scanner is installed: adding one, e.g. Trivy or Docker Scout, needs its own pass through this gate). Commit queries only match records that carry git ranges. Run it any time with `powershell -ExecutionPolicy Bypass -File tools\cve-check.ps1`.

## Audit 2026-11-26: Jam server npm packages (Phase 10, `server/jam`)

**Runtime:** Node **26.13.1 LTS** ("Lithium", 2026-11-10, a security release and the newest 26.x on 2026-11-27), both locally and in the Docker image (pinned by digest). Local install (2026-11-27, M10-19): the official `node-v26.13.1-win-x64.zip` from nodejs.org/dist, SHA-256 matched against `SHASUMS256.txt.asc`, whose signature verified as Good with releaser key `5BE8 A3F6 C8A5 C01D 106C 0AD8 20B1 A390 B168 D356` (Antoine du Hamel, listed in the nodejs/node README), and `node.exe` Authenticode-signed by the OpenJS Foundation; unpacked to `C:\dev\node-26.13.1` and put first on PATH by `tools\dev-shell.ps1` only (the system Node 25.9.0, end of life, is not used by the project). `npm ci --ignore-scripts` from the lockfile, `npm audit`: 0 vulnerabilities; `npm test` on 26.13.1: 100 tests, 89 pass, 0 fail, 11 skipped (need the Redis/Postgres dev stack). Node runs `.ts` files directly (type stripping), so there is **no build step and no bundler**. Tests use the built-in `node:test`; HTTP, crypto (Ed25519, SHA-256, random tokens) and `fetch` in tests are built-ins too. Node 25 has a WebSocket *client* only (undici), no server, so one WebSocket server package is unavoidable.

**Install rules:** `server/jam/.npmrc` sets `ignore-scripts=true` and `save-exact=true`; every version in `package.json` is exact and `package-lock.json` is committed with `resolved` + `integrity` (all from `https://registry.npmjs.org/`). `npm ci --ignore-scripts` reproduces it. The lockfile has no `hasInstallScript` entry.

```mermaid
flowchart LR
    subgraph RT["runtime (ships in the image)"]
        WS["ws 8.23.0<br/>0 dependencies"]
    end
    subgraph DEV["dev only (typecheck)"]
        TS["typescript 6.0.3<br/>0 dependencies"]
        TN["@types/node 25.9.9"] --> UT["undici-types 7.24.6"]
        TW["@types/ws 8.18.2"] --> TN
    end
```

| Package | Pin | Role | CVE check (npm audit, OSV.dev, GHSA) | Provenance | Verdict |
|---|---|---|---|---|---|
| **ws** | **8.23.0** | WebSocket server (runtime) | OSV lists 7 advisories for `ws`, all fixed before 8.23.0: GHSA-2mhh-w6q8-5hxw, GHSA-6663-c963-2gqg, GHSA-5v72-xg48-5rpm (all < 3.x), GHSA-6fc8-4gx4-v693 (ReDoS, ≤ 7.4.5), GHSA-3h5v-q93c-6h6q (CVE-2024-37890, many headers, fixed 8.17.1), GHSA-58qx-3vcg-4xpx (CVE-2026-45736, uninitialised memory, fixed 8.20.1), GHSA-96hv-2xvq-fx4p (CVE-2026-48779, tiny-fragment memory exhaustion, fixed 8.21.0). **8.23.0 (2026-11-12) fixes a further remote memory-exhaustion DoS** (Ping flood while not reading, buffered auto-Pongs; new `maxPendingAutoPongs` option), released together with 7.5.14 / 6.2.7 / 5.2.8, not yet in OSV. That fix is why we pin 8.23.0 rather than an older line, and we set `maxPendingAutoPongs: 8`. `npm audit`: 0. | Registry `ws`, repo github.com/websockets/ws, sole maintainer lpinca (maintainer since 2016, no ownership change). Registry signature verified (`npm audit signatures`). **0 dependencies**; the two optional native add-ons (`bufferutil`, `utf-8-validate`) are **not installed**, and `WS_NO_BUFFER_UTIL=1` / `WS_NO_UTF_8_VALIDATE=1` are set before ws loads so a planted copy is never `require`d. No install scripts (only lint/test scripts). `lib/` (13 files, ~5,000 lines) scanned: no `eval`, `new Function`, `child_process` or computed `require`; the only non-relative requires are Node built-ins and the two guarded optional add-ons. MIT. | **USE** with `perMessageDeflate: false`, `maxPayload` 16 KiB, `maxFragments`, `maxPendingAutoPongs`, `clientTracking: false`, `noServer` (we own the HTTP server, Origin checks and limits). |
| **typescript** | **6.0.3** (2026-04-16) | `tsc --noEmit` type checking only | OSV: no advisories. `npm audit`: 0. | Microsoft, repo github.com/microsoft/TypeScript, registry signature verified. **0 dependencies, no install scripts.** We stay on 6.0 (the last JavaScript compiler): **7.0.x is the Go port and pulls 20 platform-specific native binary packages** as optional dependencies, which this gate would have to vet one by one for no gain. | **USE** (dev only, never in the image). |
| **@types/node** | **25.9.9** (2026-10-01) | Node type declarations | OSV: none. | DefinitelyTyped, published by the `types` bot (Microsoft). Declarations only (`.d.ts`), nothing executes. Deliberately **not** the newest 25.9.12 (published the day before this audit): an 8-week-old pin is a cheap hedge against a fresh malicious publish. | **USE** (dev only). |
| **undici-types** | **7.24.6** (transitive of @types/node) | Declarations for Node's fetch/undici | OSV: none (undici's own CVEs are runtime code; this package is `.d.ts` only). | nodejs/undici, maintainers matteo.collina and ethan_arrowood; **npm provenance attestation verified** (SLSA, GitHub Actions). | **USE** (dev only). |
| **@types/ws** | **8.18.2** (2026-09-29) | ws type declarations | OSV: none. | DefinitelyTyped, depends only on `@types/node`. Lacks the 8.23 options (`maxPendingAutoPongs`, `maxFragments`), which we pass through a typed cast. | **USE** (dev only). |

**Rejected:**

| Candidate | Why not |
|---|---|
| **uWebSockets.js** (roadmap's first choice) | `npm view uWebSockets.js` is a 404: the project distributes only through GitHub. Installing means pulling a git tag (latest v20.72.0, 2026-11-24, two days old) whose tree is 15 **prebuilt `.node` binaries** (5 to 7 MB each; darwin, linux and win32 for Node ABIs 127, 137 and 147) next to a `source_commit` file. The GitHub release has **no assets, no checksums, no signatures and no build attestation** tying a binary to that source; `npm audit` and OSV don't cover it. **There is no binary for Node 25 at all** (ABI 141), so it would not even load on the runtime installed here. A native module runs with full process privileges, so an unverifiable binary is unverifiable code on the Jam host. **Fails the gate** (ADR-0064). The Phase 11 load test decides whether `ws` is fast enough; if not, building uWS from source with a pinned commit is the fallback. |
| **ajv** 8.20.0 | Clean CVE record, but it **compiles schemas to JavaScript with `new Function`**, which our "no eval" rule forbids, and adds 4 packages (fast-deep-equal, fast-uri, json-schema-traverse, require-from-string) for features we don't use. Replaced by our own ~250-line validator for the keyword subset we use (`server/jam/src/protocol/validator.ts`, ADR-0065). |
| **vitest** 5.1.2 | 13 direct dependencies (chai, tinyexec, picomatch, magic-string, es-module-lexer, …) plus vite's tree with native binaries (esbuild/rollup platform packages, some with install scripts). `node:test` gives us `test`, `assert`, `--test` discovery and TypeScript through type stripping with zero packages (ADR-0064). |
| JSON-Schema-to-TS generators (json-schema-to-typescript and similar) | Each brings a dependency tree (lodash, prettier, …). Our generator is `protocol/jam/tools/gen-types.ts`, ~200 lines, and refuses unknown keywords (ADR-0065). |

## Phase 10 Jam client (2026-11-27): nothing new installed

The gate question was whether the C++ Jam client needed a WebSocket library or an Ed25519 library. It needed neither (ADR-0071, ADR-0072).
- **libcurl 8.23.0:** has WebSocket support, but our triplet builds it with `CURL_DISABLE_WEBSOCKETS=ON` and only the HTTP and HTTPS protocols (`curl_version_info` reports `HTTP HTTPS`). It stays that way: re-enabling WebSockets would widen curl's surface for the whole app. *(Superseded 2026-12-30 by ADR-0275: Android has no WinHTTP, so `curl[websockets]` is on; see "Audit 2026-12-30: curl[websockets]".)*
- **WinHTTP's WebSocket API** (`WinHttpWebSocketCompleteUpgrade`) ships with Windows, and the engine already linked `winhttp`. It is used for the Jam's WebSocket and REST calls, on its own sessions with cookies, redirects and automatic logon off.
- **Ed25519:** CNG has none (`BCRYPT_ECC_CURVE_25519` is X25519 only). We use our own RFC 8032 implementation on CNG's SHA-512, tested against the RFC vectors and Node's `crypto`. No vendored code.
- **valijson** (already pinned) validates the Jam frames against the embedded `protocol/jam/schemas`.
- **`server/jam` npm packages:** unchanged (ws 8.23.0, from the server audit). `npm ci --ignore-scripts` on the lockfile is needed only to run the integration tests; `npm audit` reports 0 vulnerabilities.
- **`tools/drift-meter`:** only Windows system libraries (`mmdevapi`, `ole32`) and our own radix-2 FFT.

## Audit 2026-11-28: Jam production on AWS (plan 10.9)

Nothing new in the repo's build or in the app. The servers add one image and the host's distribution packages (ADR-0184, ADR-0185):

| Component | Pin | Role | CVE check | Provenance | Verdict |
|---|---|---|---|---|---|
| **Caddy** | `caddy:2.11.9-alpine@sha256:003a97808e781aa9f7e75cc2f43d34d461099031faf5e20faefb9f61126836f0` (index digest; v2.11.9 of 2026-11-05, three weeks old) | TLS on 443, Let's Encrypt IP certificates (`shortlived` profile), reverse proxy to the Jam container | OSV (Go module `github.com/caddyserver/caddy/v2` at 2.11.9): none. 2.11.9 itself fixed GHSA-q34h-28rj-5hjm and GHSA-9cr8-wmhh-39pm (FastCGI, not used) and updated go-jose (GHSA-mgcc-cww5-fp2q); 2.11.6 fixed GHSA-6365-7ppr-5r92 (`reverse_proxy` with `forward_auth`; we use no `forward_auth`) and CVE-2026-52844 (`path_regexp`, not used). Caddy's IP-certificate fix (issue #7399, IPv6) is in the 2.11 line; we use IPv4 | Docker Official Image (library/caddy), built from caddyserver/caddy-docker at d322e668 (image annotations), base alpine:3.24. Pulled by digest on each host | **USE**: admin off, uid 1000, read-only, no capabilities |
| Amazon Linux 2023 | AMI `ami-08ac456738a92e157` (eu-west-1), release 2023.12.20261127 | host OS | Amazon tracks it in ALAS. Since ADR-0237 a daily timer runs `dnf upgrade --releasever=latest --security` (the release lock meant `dnf-automatic` installed nothing). Security-only: a release whose advisories are missing from the metadata is not picked up, and kernel updates wait for a manual reboot | AWS-owned AMI (verified provider in the launch wizard) | **USE** |
| docker, containerd, runc | `docker-25.0.18-1.amzn2023.0.4`, `containerd-2.3.7-1.amzn2023.0.4`, `runc-1.4.3-1.amzn2023.0.3` (from the AL2023 repo at install; updated by the daily OS update timer, ADR-0237) | container runtime | Amazon's patched builds (ALAS). runc 1.4.3 is past the November 2025 container-escape fixes (CVE-2025-31133, -52565, -52881); Docker 25.0.18 is past CVE-2024-41110 (authz plugins, not used anyway) | AL2023 repository, signed by Amazon (dnf GPG check on) | **USE**: Unix socket only |
| dnf-automatic | `4.14.0-1.amzn2023.0.9` | was meant for daily security updates | none known | AL2023 repository | **DROPPED** (ADR-0237): it upgrades within the locked AL2023 release, so it installed nothing. setup.sh no longer installs it and disables its timer; the package stays on existing nodes, unused |
| amazon-ssm-agent | `3.3.5828.0-1.amzn2023` (preinstalled) | administration without SSH | none open | preinstalled by AWS | **USE** |
| Let's Encrypt | service, not software | IP certificates, 160 h | n/a | ISRG; issuer YE2 | **USE** (ADR-0185) |

**Not chosen:** certbot or lego (a second component beside the proxy), sslip.io / nip.io hostnames (a third party's DNS on every connection), an AWS load balancer or CloudFront (cost, or plain HTTP to the origin). An arm64 build of our image exists but wasn't verified (it fails under QEMU on the laptop), so the nodes run the tested amd64 image.

## Open findings pass (2026-11-27): nothing new installed

- **M0-09 (ADR-0140):** `ncrypt.dll` (CNG key storage, Microsoft Platform Crypto Provider) is an OS library. It is linked and delay-loaded from System32 like the other non-KnownDLLs (M9-08).
- **M9-06 (ADR-0143):** `wintrust.dll` and `crypt32.dll` are OS libraries and were already delay-loaded.
- **M6-23 (ADR-0142):** Media Foundation's in-box `mfmp4srcsnk.dll` and `MSAudDecMFT.dll` are OS components, loaded from System32 only. The MP4 validator is our own code.
- **M9-47 (ADR-0144):** `signtool.exe` comes from the Windows SDK that is already installed with the build tools. `tools/signing.ps1` uses the newest SDK copy and refuses it unless its Authenticode signer is Microsoft Corporation. The optional Azure Artifact Signing client (`Microsoft.Azure.ArtifactSigningClientTools`, its `Azure.CodeSigning.Dlib.dll`) is not installed. When the user sets it up, it goes through the gate: pin the version, check CVEs, and check provenance via winget's Microsoft-signed package. The script also refuses a dlib that isn't Microsoft-signed.

## Phase 9 packaging and brand (2026-11-26)

| Tool | Pin | Source | CVE check | Provenance | Verdict |
|---|---|---|---|---|---|
| **Inno Setup** (build tool, not shipped) | **7.1.1** (tag `is-7_1_1`: tag object `57f93bac`, commit `2527da77`; released 2026-10-28) | `https://github.com/jrsoftware/issrc/releases/download/is-7_1_1/innosetup-7.1.1-x64.exe` (linked from jrsoftware.org/isdl.php) | NVD keyword search: only **CVE-2025-15595** (DLL hijacking, Inno Setup **≤ 6.2.1**, fixed long before 7.x). OSV: same single record (`last_affected` 6.2.1). GHSA: no advisories on `jrsoftware/issrc`. 7.1.1 is not affected. | SHA-256 `8a5a6711c3766a6e5fb74f280ba0e3551e719ce94538d901fdbd1f8f9920b3f0` matches GitHub's asset digest. `gh release verify-asset` checks the GitHub release attestation: **OK**. Authenticode **Valid**, signer `CN=Pyrsys B.V., O=Pyrsys B.V., Noord-Holland, NL` (the vendor's documented publisher since 6.4.2), issuer Sectigo Public Code Signing CA R36, thumbprint `E0AB19C8D38CBF9C44709925122A7A02F8C70CB7`, RFC 3161 timestamp. Downloaded into its own empty folder and run from another working directory. | **USE.** Installed **per user** without admin: `/VERYSILENT /CURRENTUSER /DIR="%LOCALAPPDATA%\Programs\Inno Setup 7" /NOICONS` (exit 0); `ISCC.exe` is signed by the same publisher. `tools/package.ps1` and the release workflow re-check the signer (and the workflow the hash) before every use. |

Nothing else was installed. Brand assets are made by `tools/brand/make_brand.py` with the Python standard library only (no Pillow or ImageMagick). The release workflow adds three GitHub actions, pinned to full SHAs resolved through the GitHub API: `actions/upload-artifact` v7.0.2 (`cf430e03…`), `actions/download-artifact` v8.0.2 (`9000827c…`) and `actions/attest-build-provenance` v4.2.2 (`4d101475…`, released 2026-08-06). `actions/cache/restore` and `/save` use the same commit as the already pinned `actions/cache` v6.1.0.

**What ships, and its licence notices:** the installer adds no runtime code of its own beyond Inno Setup's uninstaller stub (`unins000.exe`, Inno Setup licence: free for any use, including commercial). The app-local **Microsoft Visual C++ runtime** (`msvcp140*.dll`, `vcruntime140*.dll`, `concrt140.dll`, `vccorlib140.dll` from the VS 2026 `VCToolsRedistDir`) is redistributable under the Visual Studio licence terms.

## Audit 2026-11-27: Phase 11 (Jam scale-out) npm packages and images

**Install rules unchanged:** `.npmrc` keeps `ignore-scripts=true` and `save-exact=true`; `npm install --ignore-scripts --save-exact`; the lockfile has no `hasInstallScript`; `npm audit`: 0 vulnerabilities; `npm audit signatures`: 10 registry signatures verified, 2 attestations. **Runtime note:** this laptop still runs Node 25.9.0, which is end of life (ADR-0067); the images and the load/chaos harness run Node 26.13.1 LTS by digest. Moving the laptop to 26 LTS needs its own gate pass and was not done here.

```mermaid
flowchart LR
    subgraph RT["runtime, new in Phase 11"]
        PC["prom-client 15.1.3"] --> OT["@opentelemetry/api 1.10.0"]
        PC --> TD["tdigest 0.1.3"] --> BT["bintrees 1.0.2"]
        PJ["postgres 3.4.9<br/>0 dependencies"]
    end
    OWN["our own code instead of a package:<br/>RESP2 Redis client (TLS via node:tls),<br/>SQL migration runner, dev TLS certificate generator"]
```

| Package | Pin | Role | CVE check (npm audit, OSV.dev, GHSA) | Provenance | Verdict |
|---|---|---|---|---|---|
| **prom-client** | **15.1.3** | Prometheus metrics (11.6.1) | OSV: none. `npm audit`: 0. | siimon/prom-client, maintainers siimon, simenb, zbjornson (long-standing); registry signature verified; no install scripts (`prepare` runs only for git installs). Uses `require` internally (CJS), outside our source-hygiene scope. | **USE** with a per-instance `Registry`, closed label sets. |
| **@opentelemetry/api** | **1.10.0** (transitive) | exemplar hook in prom-client | OSV: none. | open-telemetry/opentelemetry-js; **npm provenance attestation verified**. 0 dependencies. Not used by us. | **USE** (transitive). |
| **tdigest** | **0.1.3** (transitive) | quantiles for prom-client Summary (we use Histograms only) | OSV: none. | welch/tdigest. **Flag:** republished 2026-08-26 after years at 0.1.2, the pattern of a hijacked dormant package. Diffed both tarballs: `tdigest.js` identical; 0.1.3 only drops `dist/` and `.travis.yml` and edits the README; no scripts. | **USE** (transitive, diffed; M11-24). |
| **bintrees** | **1.0.2** (transitive) | tree for tdigest | OSV: none. | vadimg/js_bintrees, unchanged since 2018; no scripts. | **USE** (transitive). |
| **postgres** (postgres.js) | **3.4.9** (2026-04-05) | Postgres client for the worker and migrations (11.3) | OSV: none (3.4.9 and 4.1.1). `npm audit`: 0. | porsager/postgres, sole maintainer porsager (author since 2019); registry signature verified; **0 dependencies**; scripts are build/test only. Tagged templates bind values. **4.x** (4.0.0 of 2026-10-29, 4.1.1 of 2026-11-11) is one month old: stays out until it has aged and been reviewed. | **USE** (ADR-0094). |

**Not chosen:**

| Candidate | Gate result | Why not |
|---|---|---|
| **@redis/client 6.3.1** (node-redis) | OSV: none; 0 dependencies; Redis Inc. maintainers | Passed, but 11.4 needs exact fail-fast semantics (no offline queue, timeout-drops-socket, Sentinel + ROLE check, one ordered connection); the 6.x line had 15 releases in six months, 6.4.0 three days before the audit. Own RESP2 client instead (ADR-0092). |
| **ioredis 6.1.0** | OSV: none | 5 dependencies (debug, denque, redis-errors, standard-as-callback, @ioredis/commands) for the same features. |
| **pg 8.23.1** | OSV: none | 6 direct dependencies (pg-pool, pg-protocol, pg-types and its postgres-* tree, pgpass, pg-connection-string) and an optional native peer; postgres.js does the same with none. |
| **node-pg-migrate 9.0.0** (roadmap) | not installed | Requires pg as a peer plus glob, jiti and yargs (dozens of transitive packages) for forward-only SQL files: our ~70-line runner (checksums, advisory lock, transaction) replaces it (ADR-0094). |
| X.509 generators (node-forge, selfsigned, @peculiar/x509) for the dev Redis TLS certificates (M11-26) | not installed | Dev-only tooling, and node:crypto already makes the keys and signatures; `deploy/make-tls.ts` DER-encodes the certificates itself (ADR-0176). No image ships openssl, and a host openssl isn't guaranteed. |

**Docker images (all pinned by index digest in `deploy/compose.yaml`; pulled 2026-11-27):**

| Image | Tag and digest | CVE / vendor check | Provenance | Verdict |
|---|---|---|---|---|
| Redis | `redis:8.10.3-alpine` `sha256:7958cfbb…911935c3` | Redis advisories 2026: CVE-2026-23479/25243 (RESTORE, reported exploited)/25588/25589/23631 fixed in 8.2.6 / 8.4.3 / 8.6.3; CVE-2026-81934 (TLS use-after-free, high) fixed per CCCS AV26-859 in 8.10.1 / 8.2.9; RediShell CVE-2025-49844 fixed 8.2.2. 8.10.3 is past all of them. 8.12.0 (2026-11-24) not chosen: two days old. | Docker Official Image (library/redis), built from docker-library/redis. | **USE**, ACL allowlists, TLS on a single listener with client certificates (M11-26; corrected 2026-11-28, it isn't "no TLS"), no modules (M11-01, -02, -05, -06). Re-check 2026-11-28: #16127 TLS resumption fix not in 8.10.x yet, mitigated (see above). |
| PostgreSQL | `postgres:18.7-alpine` `sha256:0115267a…5f360ee247e71` | 18.7 (2026-11-12) is the release that fixed 52 CVEs (CVE-2026-6460 and others); no later advisory. | Docker Official Image (library/postgres). | **USE** (M11-09). |
| HAProxy | `haproxy:3.2.27-alpine` `sha256:7816a980…49ebcfeb` | 3.2 is LTS. 2026 advisories: QUIC CVE-2026-26080/26081 (fixed 3.2.12; QUIC not used), HPACK CVE-2026-55204, HTTP/3 CVE-2026-33555; 3.2.27 (2026-11-19) is the newest 3.2. | Docker Official Image (library/haproxy). | **USE**, no QUIC, nbthread 4 (M11-11). Envoy not chosen (ADR-0096). |
| Prometheus | `prom/prometheus:v3.16.0` `sha256:e0498764…fddd0f06` | No open advisory for 3.16; admin API off by default. | Official Prometheus image (prometheus/prometheus, Docker Hub `prom`). | **USE**, loopback only. |
| Grafana | `grafana/grafana:13.2.7` `sha256:9fd7619d…fcfd92b0d` | Grafana advisories: CVE-2026-88858 fixed 13.2.5, CVE-2026-17183 (Enterprise); 13.2.7 (2026-11-24) is a same-day patch across all lines (security release pattern), so newest wins over "two weeks old" here. | Official Grafana Labs image (`grafana/grafana`, the OSS image; `grafana-oss` is the old name). | **USE**, anonymous off, no plugin preinstall (M11-14). |
| Toxiproxy | `ghcr.io/shopify/toxiproxy:2.13.0` `sha256:5d3dae09…cd107aa` | No advisories (Go, no CVE history). Chaos only. | Shopify's GitHub Container Registry, release v2.13.0 (2026-10-14). | **USE** in the chaos profile only, API on loopback (M11-15). |
| Node | `node:26.13.1-alpine3.23` `sha256:39d8c143…bfa39f` | as Phase 10 (ADR-0067). | Docker Official Image. | **USE** for the app, the load test and the chaos harness. |

## Phase 8 UI (2026-11-26): nothing new installed

- **Qt ShaderTools 6.12.1** (`qsb`, `qt_add_shaders`): part of the already pinned and audited Qt 6.12.1 build, used at **build time only** to compile `app/shaders/meshgradient.frag` to `.qsb`. Nothing new ships.
- **C++/WinRT headers** (`winrt/*.h`) and `windowsapp.lib`: part of the Windows SDK 10.0.26100 already used for the build (Microsoft, installed with Visual Studio). Used only in `app/Private/Lyrics/Platform/Win/ShareSheetWin.cpp` for the share sheet. No package, no NuGet, no generated projection.

## Ongoing watch items
- **quickjs-ng** has no CVE feed: check upstream commits monthly and re-vendor (last checked 2026-11-28: one spec fix since the pin).
- **libcurl**: 8.24.0 is an overlay (`ports/curl`, ADR-0270), so vcpkg won't move it. At the next release (due 2027-02-03) or advisory, repeat the tarball, signature and SHA-512 steps (Audit 2026-12-30) and update the lock entry, or drop the overlay once the baseline has a newer curl.
- **Redis 8.10.4** (TLS resumption fix #16127, ZRANGESTORE UAF #16153) for the Phase 11 stack.
- **prom-client** is deprecated upstream in favour of `@prometheus-io/client`.
- **curl 8.24.0** (2026-12-09) fixes 19 advisories in our 8.23.0, Schannel ones included: bump the vcpkg baseline (Audit 2026-12-29). **Urgent; not done on the Android branch.**
- **Qt 6.12.2**: fixes the FreeType CVE-2026-124632 / CVE-2026-124650 that matter on Android; move both Qt builds when it ships.
- **OpenSSL 3.5.11** (Android overlay): the Dec 22 and Dec 29 Low advisories; move when the signed tarball is out.
- **Gradle**: our APKs use 9.9.4 over Qt's 9.5.1 template pin; drop the override when Qt's template moves past 9.9.4. Re-run `tools/verify-gradle-cache.py` after any Android build that resolves something new.
- **OSV lag**: `tools/cve-check.ps1` misses advisories for days to weeks, so keep reading the vendor pages at every milestone.
- Re-run the audit before every release and at every milestone; `tools/cve-check.ps1` runs automatically in packaging and local CI.

---

## Audit 2026-11-25 (pre-Phase 0 install)
# Dependency security audit: ytm-desktop (2026-11-25)

Research only; nothing installed. Sources: vendor security pages, GitHub releases/advisories, OSV API (queried directly), NVD API (partially; rate-limited), PyPI/NuGet JSON. **Caveat:** OSV's GIT-ecosystem matching for very new tags often returns empty because they aren't indexed yet, so "no OSV hits" ≠ "clean". CVE IDs below are as published by the vendors/trackers; I did not independently confirm every NVD record.

## Key findings (read first)

1. **vcpkg's latest release baseline (2026.10.16) ships stale, vulnerable ports:** zlib 1.3.2 (CVE-2026-85091), brotli 1.2.0, nghttp2 1.70.0, and quickjs-ng 0.16.2, which is missing the 0.17/0.18 memory-safety fixes. vcpkg `master` already has zlib 1.4, brotli 1.2.1, nghttp2 1.71.0 and FFmpeg 9.1. quickjs-ng is still 0.16.2 on master.
2. **Qt 6.8 open-source LTS is over.** 6.8.9/6.8.10 are commercial-only, and download.qt.io no longer has a 6.8 directory. The current open-source LTS is **Qt 6.12** (released 2026-09-30, latest patch **6.12.1**).
3. **aqtinstall 3.3.0 (the latest PyPI release, June 2025) probably can't install Qt 6.11+ on Windows x64.** That support ("Support Qt 6.11+ for Windows X64 (#1000)") is still listed under *Unreleased* in its changelog.
4. **quickjs-ng no longer accepts private security reports and no longer issues CVEs** (per its SECURITY.md). CVE feeds won't warn us about it, so we have to watch its commits ourselves.
5. **Toolchain:** Node v25 reached end of life on 2026-06-01. Git for Windows 2.53.0 has known NTLM-leak CVEs. Python 3.14.3 is 7 patch releases behind.

## Dependency table

| Dependency | Pin | Source | CVE status | Provenance notes | Verdict |
|---|---|---|---|---|---|
| **vcpkg** (registry) | Release tag `2026.10.16` = `9eec002df1cd109f8f104cd966a763daf9751489` **plus `overrides`** (or a vetted master commit, e.g. `2ab92b4e3e752f1f9d4bf4385f840c52d211e1ef` of 2026-11-25, after reviewing it) | github.com/microsoft/vcpkg | No advisories on these tags. GHSA-p322-v6vw-vrq9 (OpenSSL packaging on Windows, fixed 2026.03.18) doesn't apply to us because we use schannel; make sure no port pulls in openssl. | Microsoft-owned, signed commits. Ports run CMake/portfile scripts at install time; this is code execution from the registry. | **USE WITH CONDITIONS**: pin baseline and override the ports listed below |
| **vcpkg-tool** | `2026-10-29` | github.com/microsoft/vcpkg-tool | None found | The release ships SHA-256 checksums and a GitHub release attestation. `scripts/vcpkg-tool-metadata.txt` pins SHA-512 hashes for the non-Windows binaries. **Unverified:** whether the Windows bootstrap checks a hash; check the Authenticode signature of `vcpkg.exe` by hand. | **USE** |
| **Qt 6** (qtbase, qtdeclarative, qtshadertools, qtsvg, qtimageformats) | **6.12.1** LTS, msvc2022_64 | download.qt.io/official_releases/qt/6.12/6.12.1 | 6.12.1 fixes every 2025–2026 entry on the Qt CVE list. Relevant ones: QtSvg CVE-2026-8168 and CVE-2026-6210; VectorImage CVE-2026-105923 and CVE-2025-14576; Quick Context2D CVE-2026-79616; QtCore JSON/CBOR CVE-2026-101201 and CVE-2026-105924; QtNetwork HTTP/2 CVE-2026-95620 and CVE-2026-96432; QtNetwork HTTP CVE-2026-116337 (fixed only in 6.12.1 / 6.8.10). Fallback 6.11.3 is still exposed to CVE-2026-105924 and CVE-2026-116337. | Official binaries; download.qt.io publishes sha256 lists. Qt Commercial added CRA-compliance claims in 6.12. | **USE (pin 6.12.1)**. Don't use QtNetwork for untrusted traffic (curl is the HTTP stack). Don't feed QtSvg or image formats remote content you don't control without size limits. Leave out qtimageformats plugins we don't need (only ship the codecs used for album art). |
| **aqtinstall** | 3.3.0 (PyPI) | pypi.org/project/aqtinstall → github.com/miurahr/aqtinstall | No CVEs or OSV entries. No record of a malicious release found. | **Single maintainer** (miurahr). Uploads use Trusted Publishing with PyPI attestations. It verifies SHA-256 from download.qt.io; that hash comes from the same origin, so it protects against bad mirrors but not a compromise of download.qt.io. Has an `--UNSAFE-ignore-hash` flag; never use it. Pure Python wheel, no install scripts. **Qt 6.11+ Windows x64 support is unreleased.** | **USE WITH CONDITIONS**: first test whether 3.3.0 installs 6.12.1. If it can't, use the official `qt-online-installer` CLI (Qt account required) instead of installing aqtinstall from an unreleased git commit. Install in an isolated venv with `--require-hashes`. |
| **libcurl** | **8.23.0** (2026-10-14); **8.24.0 since 2026-12-30** (overlay `ports/curl`, see Audit 2026-12-30, ADR-0270) | curl.se / github.com/curl/curl | 8.23.0 fixes 21 CVEs, including **CVE-2026-92392 (HIGH, HTTP/2 upload UAF, affects 8.12.0–8.22.0)**. Earlier 2026 HTTP/2 UAFs: CVE-2026-18924 (server push) and CVE-2026-10536. Many 2026 CVEs involve Negotiate/NTLM/Digest auth, proxy and cookie connection reuse. None name schannel. | Tarballs GPG-signed by Daniel Stenberg. The next release is likely around early December 2026 (8-week cadence). | **USE WITH CONDITIONS**: build HTTP(S)-only (`HTTP_ONLY`); turn off NTLM, Negotiate/SSPI auth, Digest auth, proxy auth, cookie/HSTS file persistence, and WebSockets unless needed; disable HTTP/2 server push. |
| **nghttp2** | **1.71.0** (2026-11-02) | github.com/nghttp2/nghttp2 | CVE-2026-27135 (assertion DoS; fixed well before 1.70). CVE-2026-58055 is in nghttpx, the proxy, not the library. | Library-only build (`ENABLE_LIB_ONLY`) | **USE (1.71.0 via override)** |
| **brotli** | **1.2.1** (2026-10-21) | github.com/google/brotli | OSV links 1.2.0 to CVE-2026-115946 (a Perl binding that bundles brotli, fixed when the bundled copy went to 1.2.1). I couldn't verify the upstream bug details. | Google | **USE (1.2.1 via override)** |
| **zlib** | **1.4** (2026-11-04) | zlib.net / github.com/madler/zlib | 1.3.2 and older: **CVE-2026-85091** (gzwrite heap overflow, CVSS 7.4), CVE-2026-4738, CVE-2026-22184 (untgz contrib). curl uses only inflate, so real exposure is low, but upgrade anyway. | Signed tarballs on zlib.net. 1.4 raises the minimum CMake to 3.15. | **USE (1.4 via override)** |
| **nlohmann/json** | **3.12.0** (2025-04-11) | github.com/nlohmann/json | No CVEs or OSV entries for 3.11.3 or 3.12.0 | Release notes include SHA-256 for `json.hpp`. Single main maintainer, no change. | **USE**: upgrading from vendored 3.11.3 to 3.12.0 is optional, not security-driven. Verify `json.hpp` against the published hash. |
| **valijson** | **1.1.4** (vcpkg master) | github.com/tristanpenman/valijson | None found | v1.1.5 came out 2026-11-23, two days ago; let it age. Small single-maintainer project. Regex-based `pattern` keywords can cause ReDoS with `std::regex`, so only use our own schemas. | **USE (1.1.4)** |
| **quickjs-ng** | **v0.18.0** (2026-11-01), **vendored** (vcpkg has only 0.16.2) | github.com/quickjs-ng/quickjs | Fixed before 0.18.0: CVE-2026-0821, CVE-2026-1144, CVE-2026-1145, CVE-2026-37630, CVE-2026-3979, CVE-2026-120438/39/40; GHSA-m53g-qx47-3h38 (critical RCE, fixed in 0.15.0); 8 GHSAs from 2026-07-31 (fixed in 0.16.0). 0.17.0 fixed an OOB read in JS_NewTypedArray. 0.18.0 fixed UAFs on OOM and in WeakMap. CVE-2026-88378 (OOB write in `JS_ReadFunctionTag`) is in bytecode loading, which upstream treats as out of scope. The steady flow of memory-safety bugs means we should expect more. | **No CVEs or private reports any more**, so we have to track commits ourselves. | **USE WITH CONDITIONS**: run the engine in a separate low-privilege process (AppContainer / low integrity, job object with memory and CPU limits), not just in-process limits. Never call `JS_ReadObject` on untrusted bytecode. Disable SharedArrayBuffer/Atomics, `std`/`os` modules and workers. Re-vendor monthly. |
| **FFmpeg** | **9.1** "Gauss" (2026-11-20); fallback **9.0.2** | ffmpeg.org (git tag `n9.1`) | Recent CVEs in components we use: **mov.c CVE-2026-40962** (CENC overflow, fixed 8.1) and **CVE-2026-96611** (HEIF ispe overflow, fixed 9.0). The other 2026 CVEs are in components we compile out: MagicYUV CVE-2026-8461, AV1, RASC, LCL, RSCC, TIFF, VobSub, MACE6, LCEVC (CVE-2026-125262, ≤9.0.2), libmodplug (CVE-2026-135706, fixed 9.1). I found **no 2025–2026 CVEs for matroskadec, aacdec, opusdec or swresample**, but my NVD keyword search was rate-limited, so I can't rule it out. **Minimum safe version: 9.0.** | Tarballs PGP-signed (`FCF986EA15E6E293A5644F10B4322F04D67658D8`); git tags EdDSA-signed | **USE WITH CONDITIONS**: `--disable-everything --enable-demuxer=matroska,mov --enable-decoder=opus,aac --enable-parser=opus,aac --enable-protocol=file` (or custom AVIO only), `--disable-network --disable-programs --disable-autodetect`; LGPL only; verify the signature. |
| **libopus** | Not needed (FFmpeg has a native Opus decoder). If needed: **1.6.1** | gitlab.xiph.org/xiph/opus | None found | Xiph | **SKIP** (use 1.6.1 if it turns out to be needed) |
| **miniaudio** | **0.11.25** (or 0.11.26, 2026-10-31) | github.com/mackron/miniaudio | CVE-2024-41147 (FLAC decoder OOB write, 0.11.21) | Single maintainer | **USE WITH CONDITIONS**: `MA_NO_DECODING`, `MA_NO_ENCODING`, `MA_NO_FLAC/MP3/WAV`, `MA_ENABLE_ONLY_SPECIFIC_BACKENDS` + `MA_ENABLE_WASAPI`. We only feed it PCM. |
| **GoogleTest** | **1.18.0** | github.com/google/googletest | None | Test-only; never ships | **USE** |
| **WebView2 SDK** | NuGet `Microsoft.Web.WebView2` **1.0.4370.26** | nuget.org (Microsoft-signed package) | No OSV/NuGet advisories. Security depends on the **Evergreen runtime**, which Microsoft updates. | Verify the NuGet author signature | **USE WITH CONDITIONS**: Evergreen runtime only (never Fixed Version). Restrict navigation to accounts.google.com / music.youtube.com. Disable host objects, DevTools and `AreDefaultScriptDialogsEnabled` in release builds. |
| **WIL** | **v1.0.260126.7** | github.com/microsoft/wil / NuGet | None | Microsoft | **USE** |

## Installed toolchain

| Tool | Installed | Latest | Status |
|---|---|---|---|
| CMake | 4.3.1 | 4.5.1 (2026-11-19) | No CVEs found (not searched deeply). Upgrade optional. |
| Ninja | 1.13.2 | 1.13.2 | Current. OK. |
| Git for Windows | 2.53.0 | **2.56.1.windows.1** | **Vulnerable:** CVE-2025-66413 (NTLM hash leak on clone, fixed 2.53.0(2)), CVE-2026-32631 (symlink → NTLM leak, fixed 2.53.0.windows.3), CVE-2026-62960 (bundle-URI SMB/NTLM leak; I couldn't confirm the fix version). **Upgrade.** |
| Node.js | v25.9.0 | 24.22.3 LTS / 26.13.1 LTS | **v25 is an odd, non-LTS line, EOL since 2026-06-01.** It gets no security fixes, and the 2026 security releases list 25.x as affected. **Switch to Node 24 or 26 LTS.** |
| Python | 3.14.3 | 3.14.10 | Behind on several 2026 tarfile/zipfile fixes: CVE-2026-11940 (HIGH), CVE-2026-7774, CVE-2026-114583, CVE-2026-115791. I didn't confirm exactly which patch release fixes each. **Upgrade** (it runs aqtinstall, which extracts archives). |

## Action items

1. **Upgrade the toolchain first:** Git for Windows → 2.56.1, Node → 24 or 26 LTS (uninstall 25), Python → 3.14.10.
2. **vcpkg:** pin `builtin-baseline` to `9eec002d…` (2026.10.16) and add `overrides` for zlib 1.4, brotli 1.2.1, nghttp2 1.71.0, FFmpeg 9.1 (or 9.0.2) and valijson 1.1.4. You can also move the baseline to a reviewed master commit that already has these. Commit `vcpkg-configuration.json`, and turn on binary caching with hashes.
3. **Qt:** target **6.12.1 LTS**, not 6.8. Test whether aqtinstall 3.3.0 can install it. If not, use the official Qt online installer CLI. Check the sha256 against download.qt.io.
4. **quickjs-ng:** vendor v0.18.0 at an exact commit, run it out-of-process in an AppContainer with job-object limits, and check upstream commits every month (there's no CVE feed).
5. **curl:** add feature-minimizing CMake options (HTTP only, no NTLM/Negotiate/Digest/proxy auth, no cookie/HSTS files) and watch for the December 2026 curl release.
6. **FFmpeg / miniaudio:** use the whitelist-only configure flags above. Add fuzzing (libFuzzer / OSS-Fuzz corpora) for our demux → decode path.
7. **Verify signatures** for FFmpeg (PGP), curl (GPG) and zlib, and the hashes for nlohmann `json.hpp` and the vcpkg-tool attestation. Never use `--UNSAFE-ignore-hash`.
8. **Set up an ongoing OSV/Dependabot-style scan** of the vcpkg manifest and re-run this audit before each release. Several "clean" results above only mean OSV hasn't indexed those tags yet.


## Audit 2026-11-26: SQLite (Phase 5.9 listening history)

| Dependency | Pin | CVE status | Provenance | Verdict |
|---|---|---|---|---|
| **sqlite3** | **3.54.1** (vcpkg baseline 2ab92b4e) | 3.54.1 is the fixed release for the 2026 FTS5 heap overflow / OOB read, the COLLATE-chain expression-depth stack exhaustion, and the Session-extension NULL derefs (USN-8565-1). One low-severity pending issue (authorizer bypass in `lookupName()` with RIGHT/FULL JOIN USING) doesn't apply: we don't use the authorizer. | Port downloads the official autoconf amalgamation from sqlite.org, SHA-512 pinned in the portfile | **USE WITH CONDITIONS:** no default features (no json1), `omit-load-extension`; triplet flags `SQLITE_DQS=0`, `OMIT_DEPRECATED`, `OMIT_SHARED_CACHE`, `TRUSTED_SCHEMA=0`, `MAX_EXPR_DEPTH=100`, …; runtime `DBCONFIG_DEFENSIVE`, SQL length limit, prepared statements only, never opens user-supplied DB files |

Sources: SUSE CVE tracker (CVE-2026-119373/119374/119376/119377), Ubuntu USN-8565-1, Debian tracker CVE-2026-50812/50813.

## Audit 2026-11-26: quickjs-ng 0.18.0 build + yt-dlp-ejs 0.8.0 (Phase 3.2)

| Dependency | Pin | Source | CVE status | Provenance | Verdict |
|---|---|---|---|---|---|
| **quickjs-ng** | **v0.18.0** = commit `d7215b0ad3fc2c562e8317fd9bca058fd4863804`, overlay port `ports/quickjs-ng` | github.com/quickjs-ng/quickjs | As in the 2026-11-25 audit: all known CVEs and GHSAs fixed by 0.18.0. There's no CVE feed; check commits monthly. | The tag resolves to the commit above (`git ls-remote`). The archive SHA-512 `0163688b…5198923` was computed by vcpkg and cross-checked with `Get-FileHash` on the downloaded tarball. Built without the `libc` feature, so no `std`/`os` modules. | **USE**: only in `ytm-jsbox.exe`. Low integrity, job object (512 MB, 1 process, UI limits), explicit handle list. Isolation is verified by tests (RID 0x1000, `IsProcessInJob`). |
| **yt-dlp-ejs** | **0.8.0** (2026-03-17), vendored JS files | PyPI `yt-dlp-ejs` → github.com/yt-dlp/ejs | OSV: no advisories for 0.8.0. | Wheel SHA-256 `79300e5f…24f4bdb4` matches PyPI. A PyPI provenance attestation shows it was published by GitHub Actions, repo `yt-dlp/ejs`, workflow `release.yml`. License: Unlicense, bundling meriyah 6.1.4 (ISC) and astring (MIT). `core.min.js` (6.9 KB) read in full: it AST-matches the URL-builder function, wraps it, and stubs `location`/`document`/`navigator` with empty objects. It makes no network or host calls; the two `XMLHttpRequest` hits are stub definitions. `lib.min.js` (151 KB, meriyah and astring) was scanned for host APIs; the `import(` hits are parser token handling. File hashes are recorded in `third_party/yt-dlp-ejs/0.8.0/README.md`. | **USE**: hash-pinned in `CipherSolver`. Runs only inside ytm-jsbox (ADR-0016). |

## Audit 2026-11-26: quickjs-ng re-pin past v0.18.0 (M6 security pass)

| Dependency | Pinned | Source | CVE / advisory check | Provenance | Verdict |
|---|---|---|---|---|---|
| **quickjs-ng** | master **`e74f897174b5326485a8365bba3a842797cbef5b`** (2026-11-25) = v0.18.0 + 49 commits; overlay port `0.18.0#1` | github.com/quickjs-ng/quickjs | No CVE feed (upstream stopped issuing them). Commits since v0.18.0 fix memory-safety bugs that no release contains yet: UAFs in `Map/Set.prototype.clear`, `FinalizationRegistry.prototype.unregister`, generators captured in their prologue, modules with pending TLA and failed resolution (2026-11-15); stale typed-array length in the C API; plus limits on closure/captured variables and object property count, and keyed/seeded hashing (hash-flooding hardening). | `gh api compare v0.18.0...e74f897`: no build-system or CI-script changes that reach our build (only `.github/workflows/ci.yml` upstream, unused). The 174 KB diff was scanned for process/network/file/dynamic-load calls: the only hits are `LoadLibraryA("advapi32.dll")` + `RtlGenRandom` for OS-entropy seeding (Microsoft-signed, allowed by the box's signed-DLL policy) and `fopen` in the `qjs` CLI (not linked). Authors are the core maintainers and regular contributors. Archive SHA-512 `8ece65aa…7c57a09` computed with `Get-FileHash` and enforced by vcpkg on download. | **USE**: only inside `ytm-jsbox.exe`, now a capability-less AppContainer (ADR-0010b). Move to the next tagged release when it ships. |

## Phase 9 (2026-11-26): no new dependency

Windows integration (9.1 to 9.6) uses only Win32, Qt and the C++/WinRT projection headers that ship with the Windows SDK 10.0.26100 (`winrt/Windows.Media.h`, linked through `windowsapp.lib`), confined to `app/Private/Platform/Win/SmtcSession.cpp` and the test probe. Discord Rich Presence is our own IPC client (ADR-0050), not the Discord Game SDK or discord-rpc. Qt Widgets (for QSystemTrayIcon) was deliberately not added (ADR-0047).

## Phase 13 MCP branch (2026-11-27): no new dependency

- The MCP JSON-RPC 2.0 layer, the stdio shim protocol and the pipe transport are our own code (ADR-0012, ADR-0110, ADR-0114). No MCP SDK was installed.
- `unrecorded-mcp.exe` links nothing new: the already-pinned header-only **nlohmann/json** (see above) and Win32 system libraries only (`kernel32`, `advapi32`; `wintrust` and `crypt32` delay-loaded from System32). It is built with the static CRT, so it ships no VC runtime DLLs.
- Input schemas use the already-pinned **valijson** through `SchemaValidator`, with schemas we ship only (no client-supplied schema is ever compiled: the ReDoS note above still holds).
- The MCP Inspector / conformance suite (m8) was **not** installed; it stays a planned, sandboxed CI-only tool that must pass this gate first.

### Migration and sync (2026-11-28, ADR-0191 to ADR-0195)

No new dependency. PKCE uses CNG (`BCryptGenRandom`, SHA-256 via `Hash::Sha256`), the OAuth loopback listener uses Winsock (`ws2_32`, a KnownDLL that libcurl already links, so the M9-08 delay-load list is unchanged), Spotify calls use the existing libcurl `HttpClient` (now with PUT and DELETE), JSON the existing nlohmann_json through `ParseJson` limits.

### Audit 2027-01-01: `server/jam` ws 8.23.0 → 8.23.4

OSV lists four advisories for ws 8.23.0 (GHSA-rx28-c24h-x234, GHSA-w7p6-25gg-jppr, GHSA-8862-65x6-997w, GHSA-25qv-j4h4-x525), all fixed in **8.23.4**. Gate: 8.23.4 is the newest release on the registry; OSV reports nothing for it; same registry package and maintainer; `npm audit`: 0 vulnerabilities; lockfile integrity `sha512-fCvBW950sCPQdxt9hnxMvBNfEuoVX+yoX47AfFV1lrNkH2UVa51ek9M44MbNYqJ8yL6akB3JNdzSYGjeDv3DMw==`. Installed with `--save-exact --ignore-scripts`; the server suite passes (162 pass, 14 skipped, 0 fail). No deployed server was touched: a redeploy picks it up.
