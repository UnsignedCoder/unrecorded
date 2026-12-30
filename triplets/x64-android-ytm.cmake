# Project triplet for the Android x86_64 emulator (ROADMAP 14.0, ADR-0248): arm64-android-ytm.cmake
# for the emulator's ABI. Keep it identical to that file apart from the ABI lines. vcpkg's x64-android
# triplet plus the hardening and per-port settings of x64-windows-ytm.cmake, where they apply.
# Keep the per-port blocks in sync with x64-windows-ytm.cmake (a shared include() would not be
# part of vcpkg's ABI hash, so a change there would not rebuild the cached packages).
#
# Static libraries linked into the app's one native library; the C++ runtime is the NDK's
# libc++_shared (VCPKG_CRT_LINKAGE dynamic), the same one Qt for Android uses.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Android)
# The app's minimum API level: 30, Android 11 (user decision, ADR-0260 on phase/14-android). Keep in
# sync with ANDROID_PLATFORM / ANDROID_MIN_SDK_VERSION in CMakePresets.json and with
# arm64-android-ytm.cmake. Qt itself is built for its own minimum (28), which runs on 30 and up.
set(VCPKG_CMAKE_SYSTEM_VERSION 30)
set(VCPKG_MAKE_BUILD_TRIPLET "--host=x86_64-linux-android")
set(VCPKG_CMAKE_CONFIGURE_OPTIONS -DANDROID_ABI=x86_64)

# Hardening. The NDK r30 toolchain already adds -fstack-protector-strong, -D_FORTIFY_SOURCE=2,
# -fPIC (always on for Android), -Wformat -Werror=format-security, --build-id and 16 KB page
# alignment; they are repeated here so the build does not depend on the toolchain's defaults
# (autotools ports such as OpenSSL get flags only through vcpkg, not the NDK's CMake file).
# _FORTIFY_SOURCE needs optimisation, so it goes on the release flags only.
set(VCPKG_C_FLAGS "-fstack-protector-strong -fstack-clash-protection -fPIC -ftrivial-auto-var-init=pattern")
set(VCPKG_CXX_FLAGS "${VCPKG_C_FLAGS}")
set(VCPKG_C_FLAGS_RELEASE "-D_FORTIFY_SOURCE=2")
set(VCPKG_CXX_FLAGS_RELEASE "-D_FORTIFY_SOURCE=2")
set(VCPKG_LINKER_FLAGS "-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -Wl,-z,max-page-size=16384")

if (PORT STREQUAL "sqlite3")
    # Same hardened build as Windows (ADR-0011).
    set(VCPKG_C_FLAGS "${VCPKG_C_FLAGS} -DSQLITE_DQS=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_SHARED_CACHE -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_LIKE_DOESNT_MATCH_BLOBS -DSQLITE_MAX_EXPR_DEPTH=100 -DSQLITE_TRUSTED_SCHEMA=0")
endif ()

if (PORT STREQUAL "openssl")
    # Android only: curl's TLS backend here (Windows uses Schannel). The overlay port
    # (ports/openssl, 3.5 LTS, ADR-0248) compiles out DTLS, RFC 3779, SRP, SSL3, compression and
    # engines; this stops OpenSSL from loading an openssl.cnf it finds on the device.
    set(OPENSSL_NO_AUTOLOAD_CONFIG ON)
endif ()

if (PORT STREQUAL "curl")
    # Same HTTP(S)-only curl as Windows (see x64-windows-ytm.cmake for the reasons).
    set(VCPKG_CMAKE_CONFIGURE_OPTIONS
        -DANDROID_ABI=x86_64
        # --- protocols: http/https only ---
        -DCURL_DISABLE_DICT=ON
        -DCURL_DISABLE_FILE=ON
        -DCURL_DISABLE_FTP=ON
        -DCURL_DISABLE_GOPHER=ON
        -DCURL_DISABLE_IMAP=ON
        -DCURL_DISABLE_IPFS=ON
        -DCURL_DISABLE_LDAP=ON
        -DCURL_DISABLE_LDAPS=ON
        -DCURL_DISABLE_MQTT=ON
        -DCURL_DISABLE_POP3=ON
        -DCURL_DISABLE_RTSP=ON
        -DCURL_DISABLE_SMTP=ON
        -DCURL_DISABLE_TELNET=ON
        -DCURL_DISABLE_TFTP=ON
        # ws/wss stay: the Jam transport needs curl[websockets] (ADR-0275). HttpClient limits
        # itself to http/https (CURLOPT_PROTOCOLS_STR), so YouTube traffic can't reach them.
        -DCURL_DISABLE_DOH=ON
        # --- auth schemes ---
        -DCURL_ENABLE_NTLM=OFF
        -DCURL_DISABLE_DIGEST_AUTH=ON
        -DCURL_DISABLE_NEGOTIATE_AUTH=ON
        -DCURL_DISABLE_KERBEROS_AUTH=ON
        -DCURL_DISABLE_AWS=ON
        -DCURL_DISABLE_BEARER_AUTH=ON
        # --- file-backed state engines ---
        -DCURL_DISABLE_COOKIES=ON
        -DCURL_DISABLE_HSTS=ON
        -DCURL_DISABLE_ALTSVC=ON
        -DCURL_DISABLE_NETRC=ON
        # --- unused APIs ---
        -DCURL_DISABLE_MIME=ON
        -DCURL_DISABLE_BINDLOCAL=ON
    )
endif ()
