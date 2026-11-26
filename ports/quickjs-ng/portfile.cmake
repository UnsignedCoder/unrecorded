# Overlay port: quickjs-ng master after v0.18.0 (vcpkg ships 0.16.2; 0.18.0 lacks the 2026-11-15 UAF fixes; ADR-0010, DEPENDENCIES.md).
if(VCPKG_TARGET_IS_WINDOWS)
    vcpkg_check_linkage(ONLY_STATIC_LIBRARY)
endif()

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO quickjs-ng/quickjs
    REF e74f897174b5326485a8365bba3a842797cbef5b # master 2026-11-25 = v0.18.0 + 49 commits (UAF fixes), audited diff
    SHA512 8ece65aabff817b878438d1806bca9710d130fb2a2e60eb912fdd50f15228cb387adbd565bec73f423bb165e5c147ac2cfd58b99daf88e43ee06ed4ba7c57a09
    HEAD_REF master
)

vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        libc          QJS_BUILD_LIBC
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        ${FEATURE_OPTIONS}
)

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/qjs PACKAGE_NAME qjs)

vcpkg_copy_tools(
    TOOL_NAMES qjs qjsc
    AUTO_CLEAN
)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

vcpkg_install_copyright(FILE_LIST
    "${SOURCE_PATH}/LICENSE"
    "${SOURCE_PATH}/libunicode-table.h"
)


