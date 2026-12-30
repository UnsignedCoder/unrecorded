# Project triplet: standard x64-windows (dynamic CRT, DLL libs) plus per-port hardening
# from the 2026-11-25 dependency audit (docs/DEPENDENCIES.md, ADR-0010).
#
# Verified by tests/engine/Net/HttpClientTests.cpp (CurlBuildIsHttpOnly...), which reads
# curl_version_info() at runtime. That test caught that curl 8.23 dropped the HTTP_ONLY
# switch, so every protocol is now disabled by name.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)

if (PORT STREQUAL "sqlite3")
    # Hardened build (MCP plan audit, ADR-0011): no double-quoted string literals, no
    # extension loading, no deprecated APIs or shared cache, untrusted schema by default,
    # bounded expression depth (2026 COLLATE-chain stack exhaustion class).
    set(VCPKG_C_FLAGS "${VCPKG_C_FLAGS} -DSQLITE_DQS=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_SHARED_CACHE -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_LIKE_DOESNT_MATCH_BLOBS -DSQLITE_MAX_EXPR_DEPTH=100 -DSQLITE_TRUSTED_SCHEMA=0")
    set(VCPKG_CXX_FLAGS "${VCPKG_CXX_FLAGS}")
endif ()

if (PORT STREQUAL "webview2")
    # Link the WebView2 loader statically: no WebView2Loader.dll next to the exe that could be
    # planted or swapped (DLL hijacking, see docs/SECURITY.md M0).
    set(VCPKG_LIBRARY_LINKAGE static)
endif ()

if (PORT STREQUAL "curl")
    # HTTP(S) client only (plus ws/wss, below). Strips every protocol and auth scheme we never use, which removes
    # most of curl's 2026 CVE surface (NTLM/Negotiate/Digest, connection-reuse auth bugs,
    # non-HTTP protocols). Cookies come from our own CredentialStore and go out as an
    # explicit header, so curl's cookie, HSTS, alt-svc and netrc file engines are off too.
    set(VCPKG_CMAKE_CONFIGURE_OPTIONS
        # --- protocols: http/https (and ws/wss) only ---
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
        # ws/wss stay: curl[websockets] carries the Jam transport on Android, and on Windows the
        # same transport runs in the conformance tests (ADR-0275). HttpClient limits itself to
        # http/https (CURLOPT_PROTOCOLS_STR), so YouTube traffic can't reach them.
        -DCURL_DISABLE_DOH=ON
        # --- auth schemes (we set Authorization ourselves; Basic kept for proxies) ---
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
