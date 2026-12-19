cmake_minimum_required(VERSION 3.28)
project(sutra VERSION 0.5.1 LANGUAGES CXX)

# GCC 14+ / Clang 19+: <chrono> tzdb, std::jthread, and libstdc++ std::expected
# (gated on __cpp_concepts >= 202002L, which Clang 18 does not report).
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++ modules here. Scanning would also run in try_compile checks and needs clang-scan-deps,
# which the clang-19 package does not ship (FindThreads then fails).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(SUTRA_SKIP_UI "Do not run pnpm; embed whatever is in ui/dist" OFF)
option(SUTRA_SANITIZE "Build with ASan + UBSan" OFF)
option(SUTRA_TSAN "Build with TSan (not combinable with SUTRA_SANITIZE)" OFF)

find_package(Boost CONFIG REQUIRED COMPONENTS beast asio)
find_package(ZLIB REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Catch2 3 CONFIG REQUIRED)
find_package(qjs CONFIG REQUIRED)
find_package(croncpp CONFIG REQUIRED)
find_package(lexbor CONFIG REQUIRED)
find_package(pugixml CONFIG REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(unofficial-libmariadb CONFIG REQUIRED)

if(NOT SUTRA_GIT_SHA)  # -DSUTRA_GIT_SHA=<sha> where there is no .git (the Dockerfile)
  execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                  OUTPUT_VARIABLE SUTRA_GIT_SHA OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT SUTRA_GIT_SHA)
  set(SUTRA_GIT_SHA unknown)
endif()

include(cmake/EmbedAssets.cmake)

# nodes/*.json (but schema.json) -> embedded_manifests() as raw string literals. Re-run at
# configure time; editing a manifest re-configures, and an unchanged output is not rewritten.
file(GLOB SUTRA_MANIFESTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/nodes/*.json)
list(REMOVE_ITEM SUTRA_MANIFESTS ${CMAKE_SOURCE_DIR}/nodes/schema.json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SUTRA_MANIFESTS})
set(_manifests "")
foreach(_f IN LISTS SUTRA_MANIFESTS)
  file(READ ${_f} _text)
  get_filename_component(_name ${_f} NAME)
  string(APPEND _manifests "    {\"${_name}\", R\"sutra_manifest(${_text})sutra_manifest\"},\n")
endforeach()
set(SUTRA_EMBEDDED_MANIFESTS ${CMAKE_BINARY_DIR}/generated/embedded_manifests.cpp)
file(WRITE ${SUTRA_EMBEDDED_MANIFESTS}.tmp "// Generated from nodes/*.json by CMakeLists.txt. Do not edit.
#include \"core/manifest.hpp\"

namespace sutra {
namespace {
using M = std::pair<std::string_view, std::string_view>;
const M kManifests[] = {
${_manifests}    {\"\", \"\"},  // keeps the array non-empty
};
}  // namespace

std::span<const M> embedded_manifests() { return std::span{kManifests}.first(std::size(kManifests) - 1); }
}  // namespace sutra
")
configure_file(${SUTRA_EMBEDDED_MANIFESTS}.tmp ${SUTRA_EMBEDDED_MANIFESTS} COPYONLY)

# Applied to our targets only, never to third-party code.
add_library(sutra_warnings INTERFACE)
target_compile_options(sutra_warnings INTERFACE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)
if(SUTRA_SANITIZE)
  target_compile_options(sutra_warnings INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(sutra_warnings INTERFACE -fsanitize=address,undefined)
endif()
if(SUTRA_TSAN)
  # GCC warns that Boost.Asio's atomic_thread_fence is invisible to TSan; Asio's own state is
  # mutex-guarded, so the warning is noise here.
  target_compile_options(sutra_warnings INTERFACE -fsanitize=thread $<$<CXX_COMPILER_ID:GNU>:-Wno-tsan>)
  target_link_options(sutra_warnings INTERFACE -fsanitize=thread)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  target_compile_options(sutra_warnings INTERFACE -O3 -fvisibility=hidden -ffunction-sections -fdata-sections)
endif()

file(GLOB_RECURSE SUTRA_CORE_SOURCES CONFIGURE_DEPENDS engine/src/*.cpp)
list(REMOVE_ITEM SUTRA_CORE_SOURCES ${CMAKE_SOURCE_DIR}/engine/src/main.cpp)

add_library(sutra_core STATIC ${SUTRA_CORE_SOURCES} ${SUTRA_EMBEDDED_ASSETS} ${SUTRA_EMBEDDED_MANIFESTS})
target_include_directories(sutra_core PUBLIC engine/include)
target_compile_definitions(sutra_core PUBLIC
  SUTRA_VERSION="${PROJECT_VERSION}" SUTRA_GIT_SHA="${SUTRA_GIT_SHA}")
target_link_libraries(sutra_core PUBLIC Boost::beast Boost::asio ZLIB::ZLIB unofficial::sqlite3::sqlite3
  nlohmann_json::nlohmann_json PRIVATE zstd::libzstd CURL::libcurl OpenSSL::SSL OpenSSL::Crypto qjs croncpp::croncpp
  lexbor::lexbor_static pugixml::pugixml PostgreSQL::PostgreSQL unofficial::libmariadb
  sutra_warnings)

add_executable(sutra engine/src/main.cpp)
target_link_libraries(sutra PRIVATE sutra_core sutra_warnings)
# vcpkg's x64-linux triplet already builds every dependency static; glibc stays dynamic because
# a static glibc breaks NSS (getaddrinfo in libcurl). `ldd sutra` lists only libc/libm/ld-linux.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  target_link_options(sutra PRIVATE -static-libstdc++ -static-libgcc -Wl,--gc-sections -s)
endif()

enable_testing()
file(GLOB_RECURSE SUTRA_TEST_SOURCES CONFIGURE_DEPENDS engine/tests/*.cpp)
add_executable(sutra_tests ${SUTRA_TEST_SOURCES})
target_link_libraries(sutra_tests PRIVATE sutra_core sutra_warnings Catch2::Catch2WithMain OpenSSL::Crypto)
target_compile_definitions(sutra_tests PRIVATE SUTRA_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/engine/tests/fixtures"
  SUTRA_EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/examples" SUTRA_BIN="$<TARGET_FILE:sutra>")
add_dependencies(sutra_tests sutra)  # the gate tests run the binary
include(Catch)
catch_discover_tests(sutra_tests ADD_TAGS_AS_LABELS)  # ctest -L gate-phase2

# Storage boundary: SQLite is only called from engine/src/storage/.
add_test(NAME no_raw_sqlite_outside_storage
  COMMAND sh -c "! grep -rnE 'sqlite3_[a-z0-9_]+ *\\(' engine --include=*.cpp --include=*.hpp | grep -v '^engine/src/storage/'"
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_test(NAME cli_validate
  COMMAND sh ${CMAKE_SOURCE_DIR}/engine/tests/cli_validate_test.sh $<TARGET_FILE:sutra> ${CMAKE_SOURCE_DIR}/engine/tests/fixtures)

add_test(NAME cli_run
  COMMAND sh ${CMAKE_SOURCE_DIR}/engine/tests/cli_run_test.sh $<TARGET_FILE:sutra> ${CMAKE_SOURCE_DIR}/engine/tests/fixtures ${CMAKE_SOURCE_DIR}/examples)
