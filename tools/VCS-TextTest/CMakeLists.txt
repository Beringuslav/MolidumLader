cmake_minimum_required(VERSION 3.21)
project(VCS_TextTest LANGUAGES C CXX)

include(FetchContent)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(minhook)

add_library(VcsTextTest MODULE src/VcsTextTest.cpp)
target_compile_features(VcsTextTest PRIVATE cxx_std_17)
target_link_libraries(VcsTextTest PRIVATE minhook d3d9)
set_target_properties(VcsTextTest PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "VCS-TextTest"
)
if(MSVC)
    target_compile_options(VcsTextTest PRIVATE /W4 /permissive- /EHsc)
endif()
