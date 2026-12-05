cmake_minimum_required(VERSION 3.25)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
endif()
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
project(Gravity VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GRAVITY_ENABLE_SANITIZERS "Enable ASan and UBSan on Clang/GCC" OFF)
option(GRAVITY_ENABLE_FUZZ "Enable libFuzzer targets on Clang" OFF)
option(GRAVITY_BUILD_TESTS "Build Gravity unit and conformance tests" ON)
option(GRAVITY_ENABLE_CJK_ENCODINGS "Build multi-byte WHATWG CJK encoding tables and decoders" ON)
option(GRAVITY_ENABLE_BUILTIN_CODECS "Build decoupled PNG/GIF/JPEG/SVG/TTF codecs library" ON)
option(GRAVITY_BUILD_BENCHMARKS "Build Gravity pipeline throughput benchmarks" ON)

function(gravity_apply_strict_flags target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Werror -Wpedantic)
        if(GRAVITY_ENABLE_SANITIZERS)
            target_compile_options(${target_name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

add_library(gravity_core STATIC
    src/core/status.cpp
    src/core/allocator.cpp
    src/core/arena.cpp
    src/core/span.cpp
    src/core/atom.cpp
    src/core/simd.cpp
    src/core/version.cpp
)
target_include_directories(gravity_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
gravity_apply_strict_flags(gravity_core)

add_library(gravity_encoding STATIC
    src/encoding/encoding.cpp
)
target_include_directories(gravity_encoding PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_encoding PUBLIC gravity_core)
if(GRAVITY_ENABLE_CJK_ENCODINGS)
    target_compile_definitions(gravity_encoding PUBLIC GRAVITY_HAVE_CJK_ENCODINGS=1)
endif()
gravity_apply_strict_flags(gravity_encoding)

add_library(gravity_dom STATIC
    src/dom/dom.cpp
    src/dom/dom_events.cpp
)
target_include_directories(gravity_dom PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_dom PUBLIC gravity_core)
gravity_apply_strict_flags(gravity_dom)

add_library(gravity_html STATIC
    src/html/tokenizer.cpp
    src/html/serializer.cpp
    src/html/speculative_scanner.cpp
    src/html/tree_categories.cpp
    src/html/tree_quirks.cpp
    src/html/tree_foreign.cpp
    src/html/tree_common.cpp
    src/html/tree_modes_doc.cpp
    src/html/tree_modes_body.cpp
    src/html/tree_modes_table.cpp
    src/html/tree_modes_select.cpp
    src/html/tree_parser.cpp
)
target_include_directories(gravity_html PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_html PUBLIC gravity_core gravity_encoding gravity_dom)
gravity_apply_strict_flags(gravity_html)

add_library(gravity_url STATIC
    src/url/url.cpp
    src/url/url_params_idna.cpp
)
target_include_directories(gravity_url PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_url PUBLIC gravity_core)
gravity_apply_strict_flags(gravity_url)

add_library(gravity_css STATIC
    src/css/css_tokenizer.cpp
    src/css/css_parser.cpp
    src/css/css_selectors.cpp
    src/css/css_values.cpp
    src/css/css_cascade.cpp
)
target_include_directories(gravity_css PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_css PUBLIC gravity_core gravity_dom)
gravity_apply_strict_flags(gravity_css)

add_library(gravity_layout STATIC
    src/layout/layout_box.cpp
    src/layout/layout_flow.cpp
    src/layout/layout_flex_grid.cpp
    src/layout/layout_table.cpp
)
target_include_directories(gravity_layout PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_layout PUBLIC gravity_core gravity_dom gravity_css)
gravity_apply_strict_flags(gravity_layout)

add_library(gravity_paint STATIC
    src/paint/display_list.cpp
    src/paint/rasterizer.cpp
)
target_include_directories(gravity_paint PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_paint PUBLIC gravity_core gravity_css gravity_layout)
gravity_apply_strict_flags(gravity_paint)

add_library(gravity_net STATIC
    src/net/fetch.cpp
    src/net/security_policy.cpp
    src/net/cookie_cache.cpp
)
target_include_directories(gravity_net PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_net PUBLIC gravity_core gravity_url)
gravity_apply_strict_flags(gravity_net)

add_library(gravity_script STATIC
    src/script/script_bridge.cpp
)
target_include_directories(gravity_script PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_script PUBLIC gravity_core gravity_dom gravity_html)
gravity_apply_strict_flags(gravity_script)

add_library(gravity_page STATIC
    src/engine/page.cpp
)
target_include_directories(gravity_page PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_page PUBLIC
    gravity_core
    gravity_encoding
    gravity_dom
    gravity_html
    gravity_url
    gravity_css
    gravity_layout
    gravity_paint
    gravity_net
    gravity_script
)
gravity_apply_strict_flags(gravity_page)

add_library(gravity_engine INTERFACE)
target_link_libraries(gravity_engine INTERFACE
    gravity_core
    gravity_encoding
    gravity_dom
    gravity_html
    gravity_url
    gravity_css
    gravity_layout
    gravity_paint
    gravity_net
    gravity_script
    gravity_page
)
target_include_directories(gravity_engine INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

add_library(gravity_adapters STATIC
    src/adapters/reference_ports.cpp
)
target_include_directories(gravity_adapters PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_adapters PUBLIC gravity_core gravity_layout gravity_net gravity_url)
gravity_apply_strict_flags(gravity_adapters)

if(GRAVITY_ENABLE_BUILTIN_CODECS)
    add_library(gravity_codecs STATIC
        src/codecs/image_png_gif_jpeg.cpp
        src/codecs/image_svg_vector.cpp
        src/codecs/font_ttf_raster.cpp
    )
    target_include_directories(gravity_codecs PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(gravity_codecs PUBLIC gravity_core gravity_css gravity_layout gravity_paint)
    target_compile_definitions(gravity_codecs PUBLIC GRAVITY_HAVE_BUILTIN_CODECS=1)
    gravity_apply_strict_flags(gravity_codecs)
endif()

add_executable(gravity_cli src/cli/gravity_cli.cpp)
if(GRAVITY_ENABLE_BUILTIN_CODECS)
    target_link_libraries(gravity_cli PRIVATE gravity_engine gravity_codecs)
else()
    target_link_libraries(gravity_cli PRIVATE gravity_engine)
endif()
gravity_apply_strict_flags(gravity_cli)

if(GRAVITY_BUILD_TESTS)
    enable_testing()

    add_executable(gravity_test_core tests/unit/test_core.cpp)
    target_link_libraries(gravity_test_core PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_core)
    add_test(NAME unit_core COMMAND gravity_test_core)

    add_executable(gravity_test_c11_abi tests/unit/test_c11_abi.c)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_c11_abi PRIVATE gravity_engine gravity_adapters gravity_codecs)
    else()
        target_link_libraries(gravity_test_c11_abi PRIVATE gravity_engine gravity_adapters)
    endif()
    gravity_apply_strict_flags(gravity_test_c11_abi)
    add_test(NAME unit_c11_abi COMMAND gravity_test_c11_abi)

    add_executable(gravity_test_encoding_dom tests/unit/test_encoding_dom.cpp)
    target_link_libraries(gravity_test_encoding_dom PRIVATE gravity_engine)
    target_compile_definitions(gravity_test_encoding_dom PRIVATE
        GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    gravity_apply_strict_flags(gravity_test_encoding_dom)
    add_test(NAME unit_encoding_dom COMMAND gravity_test_encoding_dom)

    add_executable(gravity_test_html_api tests/unit/test_html_api.cpp)
    target_link_libraries(gravity_test_html_api PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_html_api)
    add_test(NAME unit_html_api COMMAND gravity_test_html_api)

    add_executable(gravity_test_url tests/unit/test_url.cpp)
    target_link_libraries(gravity_test_url PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_url)
    add_test(NAME unit_url COMMAND gravity_test_url)

    add_executable(gravity_test_css tests/unit/test_css.cpp)
    target_link_libraries(gravity_test_css PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_css)
    add_test(NAME unit_css COMMAND gravity_test_css)

    add_executable(gravity_test_css_layout_phase9 tests/unit/test_css_layout_phase9.cpp)
    target_link_libraries(gravity_test_css_layout_phase9 PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_css_layout_phase9)
    add_test(NAME unit_css_layout_phase9 COMMAND gravity_test_css_layout_phase9)

    add_executable(gravity_test_layout_paint tests/unit/test_layout_paint.cpp)
    target_link_libraries(gravity_test_layout_paint PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_layout_paint)
    add_test(NAME unit_layout_paint COMMAND gravity_test_layout_paint)

    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        add_executable(gravity_test_codecs_and_paint tests/unit/test_codecs_and_paint.cpp)
        target_link_libraries(gravity_test_codecs_and_paint PRIVATE gravity_engine gravity_codecs)
        gravity_apply_strict_flags(gravity_test_codecs_and_paint)
        add_test(NAME unit_codecs_and_paint COMMAND gravity_test_codecs_and_paint)
    endif()

    add_executable(gravity_test_net tests/unit/test_net.cpp)
    target_link_libraries(gravity_test_net PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_net)
    add_test(NAME unit_net COMMAND gravity_test_net)

    add_executable(gravity_test_script_engine tests/unit/test_script_and_engine.cpp)
    target_link_libraries(gravity_test_script_engine PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_script_engine)
    add_test(NAME unit_script_engine COMMAND gravity_test_script_engine)

    add_executable(gravity_test_dom_events_script tests/unit/test_dom_events_script.cpp)
    target_link_libraries(gravity_test_dom_events_script PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_dom_events_script)
    add_test(NAME unit_dom_events_script COMMAND gravity_test_dom_events_script)

    add_executable(gravity_test_tokenizer_conformance tests/conformance/test_tokenizer_conformance.cpp)
    target_link_libraries(gravity_test_tokenizer_conformance PRIVATE gravity_engine)
    target_compile_definitions(gravity_test_tokenizer_conformance PRIVATE
        GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    gravity_apply_strict_flags(gravity_test_tokenizer_conformance)
    add_test(NAME conformance_html_tokenizer COMMAND gravity_test_tokenizer_conformance)

    add_executable(gravity_test_tree_conformance tests/conformance/test_tree_conformance.cpp)
    target_link_libraries(gravity_test_tree_conformance PRIVATE gravity_engine)
    target_compile_definitions(gravity_test_tree_conformance PRIVATE
        GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    gravity_apply_strict_flags(gravity_test_tree_conformance)
    add_test(NAME conformance_html_tree COMMAND gravity_test_tree_conformance)

    add_executable(gravity_test_url_conformance tests/conformance/test_url_conformance.cpp)
    target_link_libraries(gravity_test_url_conformance PRIVATE gravity_engine)
    target_compile_definitions(gravity_test_url_conformance PRIVATE
        GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    gravity_apply_strict_flags(gravity_test_url_conformance)
    add_test(NAME conformance_url COMMAND gravity_test_url_conformance)

    add_executable(gravity_test_css_layout_conformance tests/conformance/test_css_layout_conformance.cpp)
    target_link_libraries(gravity_test_css_layout_conformance PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_css_layout_conformance)
    add_test(NAME conformance_css_layout COMMAND gravity_test_css_layout_conformance)
endif()

if(GRAVITY_BUILD_BENCHMARKS)
    add_executable(gravity_bench benchmarks/bench_pipeline.cpp)
    target_link_libraries(gravity_bench PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_bench)
endif()

if(GRAVITY_ENABLE_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "GRAVITY_ENABLE_FUZZ requires Clang libFuzzer")
    endif()
    foreach(fuzz_name IN ITEMS
            html_tokenizer
            html_tree
            url
            css
            net_csp_mime)
        set(fuzz_target "gravity_fuzz_${fuzz_name}")
        add_executable(${fuzz_target} "tests/fuzz/fuzz_${fuzz_name}.cpp")
        target_link_libraries(${fuzz_target} PRIVATE gravity_engine)
        gravity_apply_strict_flags(${fuzz_target})
        target_compile_options(${fuzz_target} PRIVATE -fsanitize=fuzzer,address,undefined)
        target_link_options(${fuzz_target} PRIVATE -fsanitize=fuzzer,address,undefined)
    endforeach()
endif()

include(CMakePackageConfigHelpers)

set(GRAVITY_EXPORT_TARGETS
    gravity_core
    gravity_encoding
    gravity_dom
    gravity_html
    gravity_url
    gravity_css
    gravity_layout
    gravity_paint
    gravity_net
    gravity_script
    gravity_page
    gravity_engine
    gravity_adapters
)
if(GRAVITY_ENABLE_BUILTIN_CODECS)
    list(APPEND GRAVITY_EXPORT_TARGETS gravity_codecs)
endif()

install(TARGETS ${GRAVITY_EXPORT_TARGETS}
    EXPORT GravityTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(TARGETS gravity_cli RUNTIME DESTINATION bin)
install(DIRECTORY include/gravity DESTINATION include)
install(EXPORT GravityTargets
    FILE GravityTargets.cmake
    NAMESPACE Gravity::
    DESTINATION lib/cmake/Gravity
)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GravityConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/GravityConfig.cmake
    INSTALL_DESTINATION lib/cmake/Gravity
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/GravityConfigVersion.cmake
    VERSION 0.1.0
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/GravityConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/GravityConfigVersion.cmake
    DESTINATION lib/cmake/Gravity
)
