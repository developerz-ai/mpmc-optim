if(VCPKG_USE_HEAD_VERSION)
    vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO developerz-ai/mpmc-optim
        HEAD_REF main
    )
else()
    vcpkg_download_distfile(ARCHIVE
        URLS "https://github.com/developerz-ai/mpmc-optim/releases/download/v${VERSION}/mpmc-${VERSION}.tar.gz"
        FILENAME "mpmc-${VERSION}.tar.gz"
        SHA512 @MPMC_SOURCE_SHA512@
    )
    vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
endif()

vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        c MPMC_BUILD_C_API
)
if("c" IN_LIST FEATURES)
    set(config_path lib/cmake/mpmc)
else()
    set(config_path share/cmake/mpmc)
    set(VCPKG_BUILD_TYPE release) # header-only
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        ${FEATURE_OPTIONS}
        -DMPMC_BUILD_BENCHMARKS=OFF
        -DMPMC_BUILD_EXAMPLES=OFF
        -DMPMC_BUILD_TESTS=OFF
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH "${config_path}")
vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share"
    "${CURRENT_PACKAGES_DIR}/share/cmake"
)

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
