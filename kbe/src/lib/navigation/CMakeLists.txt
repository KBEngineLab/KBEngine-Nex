find_package(RecastNavigation CONFIG REQUIRED)
find_package(libzip CONFIG REQUIRED)
if(VCPKG_INSTALLED_DIR AND VCPKG_TARGET_TRIPLET)
    # vcpkg 的搜索顺序可能优先命中 debug/lib，按构建配置查找对应的库。
    set(fastlz_prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    find_library(FASTLZ_RELEASE_LIBRARY NAMES fastlz PATHS "${fastlz_prefix}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(FASTLZ_DEBUG_LIBRARY NAMES fastlz PATHS "${fastlz_prefix}/debug/lib" NO_DEFAULT_PATH)
else()
    find_library(FASTLZ_RELEASE_LIBRARY NAMES fastlz REQUIRED)
endif()
set(FASTLZ_LIBRARY_RELEASE "${FASTLZ_RELEASE_LIBRARY}")
set(FASTLZ_LIBRARY_DEBUG "${FASTLZ_DEBUG_LIBRARY}")
include(SelectLibraryConfigurations)
select_library_configurations(FASTLZ)

add_library(navigation STATIC
    navigation.cpp
    navigation_handle.cpp
    navigation_mesh_handle.cpp
    navigation_tile_handle.cpp
    navigation_tile_cache.cpp
)

kbe_configure_target(navigation)
target_link_libraries(navigation PUBLIC
    common
    helper
    math
    resmgr
    thread
    tmxparser
    RecastNavigation::Detour
    RecastNavigation::DetourCrowd
)
target_link_libraries(navigation PRIVATE RecastNavigation::DetourTileCache libzip::zip ${FASTLZ_LIBRARY})
