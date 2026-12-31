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
option(GRAVITY_ENABLE_FULL_WPT_REFTEST "Enable optional full-pool WPT CSS Reftest conformance and benchmark test" OFF)
option(GRAVITY_ENABLE_CJK_ENCODINGS "Build multi-byte WHATWG CJK encoding tables and decoders" ON)
option(GRAVITY_ENABLE_FULL_IDNA_TABLE "Build full compact UTS #46 binary trie for WPT IDNA conformance" ON)
option(GRAVITY_ENABLE_BUILTIN_CODECS "Build decoupled pluggable codecs library" ON)
option(GRAVITY_ENABLE_CODEC_PNG "Enable PNG/APNG image codec port" ON)
option(GRAVITY_ENABLE_CODEC_GIF "Enable GIF image codec port" ON)
option(GRAVITY_ENABLE_CODEC_JPEG "Enable Baseline+Progressive JPEG image codec port" ON)
option(GRAVITY_ENABLE_CODEC_SVG "Enable SVG vector image codec port" ON)
option(GRAVITY_ENABLE_CODEC_WEBP "Enable WebP (VP8/VP8L) image codec port" ON)
option(GRAVITY_ENABLE_CODEC_FONT "Enable TTF/OTF/WOFF1/WOFF2 font & OpenType shaping port" ON)
option(GRAVITY_ENABLE_NET_CURL "Build decoupled HTTP/HTTPS transport adapter (libcurl/WinHTTP)" ON)
option(GRAVITY_ENABLE_QUICKJS "Build decoupled QuickJS-ng script runtime adapter" ON)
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
    src/core/clock.cpp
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
target_link_libraries(gravity_url PUBLIC gravity_core gravity_encoding)
if(GRAVITY_ENABLE_FULL_IDNA_TABLE)
    target_compile_definitions(gravity_url PUBLIC GRAVITY_HAVE_FULL_IDNA_TABLE=1)
endif()
gravity_apply_strict_flags(gravity_url)

add_library(gravity_css STATIC
    src/css/css_tokenizer.cpp
    src/css/css_parser.cpp
    src/css/css_selectors.cpp
    src/css/css_color.cpp
    src/css/css_values.cpp
    src/css/css_cascade_core.cpp
    src/css/css_cascade_box_layout.cpp
    src/css/css_cascade_text_writing.cpp
    src/css/css_cascade_visual_fx.cpp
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
    src/paint/codec_registry.cpp
    src/paint/display_list.cpp
    src/paint/rasterizer.cpp
    src/paint/rasterizer_simd.cpp
)
target_include_directories(gravity_paint PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gravity_paint PUBLIC gravity_core gravity_css gravity_layout)
gravity_apply_strict_flags(gravity_paint)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64)$")
    if(MSVC)
        set_source_files_properties(src/paint/rasterizer_simd.cpp PROPERTIES
            COMPILE_OPTIONS "/arch:AVX2")
    else()
        set_source_files_properties(src/paint/rasterizer_simd.cpp PROPERTIES
            COMPILE_OPTIONS "-mavx2")
    endif()
endif()

add_library(gravity_net STATIC
    src/net/fetch.cpp
    src/net/h2_codec.cpp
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
target_link_libraries(gravity_adapters PUBLIC gravity_core gravity_layout gravity_net gravity_paint gravity_url)
gravity_apply_strict_flags(gravity_adapters)

if(GRAVITY_ENABLE_BUILTIN_CODECS)
    set(GRAVITY_CODEC_SOURCES src/codecs/codec_registry.cpp)
    set(GRAVITY_CODEC_DEFS GRAVITY_HAVE_BUILTIN_CODECS=1)
    if(GRAVITY_ENABLE_CODEC_PNG OR GRAVITY_ENABLE_CODEC_GIF OR GRAVITY_ENABLE_CODEC_JPEG)
        list(APPEND GRAVITY_CODEC_SOURCES src/codecs/image_png_gif_jpeg.cpp)
    endif()
    if(GRAVITY_ENABLE_CODEC_PNG)
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_PNG=1)
    endif()
    if(GRAVITY_ENABLE_CODEC_GIF)
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_GIF=1)
    endif()
    if(GRAVITY_ENABLE_CODEC_JPEG)
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_JPEG=1)
    endif()
    if(GRAVITY_ENABLE_CODEC_SVG)
        list(APPEND GRAVITY_CODEC_SOURCES src/codecs/image_svg_vector.cpp)
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_SVG=1)
    endif()
    if(GRAVITY_ENABLE_CODEC_WEBP)
        list(APPEND GRAVITY_CODEC_SOURCES src/codecs/image_webp.cpp)
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_WEBP=1)
    endif()
    if(GRAVITY_ENABLE_CODEC_FONT)
        list(APPEND GRAVITY_CODEC_SOURCES
            src/codecs/brotli_static_dict.cpp
            src/codecs/font_ttf_raster.cpp
            src/codecs/font_woff_shaping.cpp
        )
        list(APPEND GRAVITY_CODEC_DEFS GRAVITY_HAVE_CODEC_FONT=1)
    endif()
    add_library(gravity_codecs STATIC ${GRAVITY_CODEC_SOURCES})
    target_include_directories(gravity_codecs PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(gravity_codecs PUBLIC gravity_core gravity_css gravity_layout gravity_paint)
    target_compile_definitions(gravity_codecs PUBLIC ${GRAVITY_CODEC_DEFS})
    gravity_apply_strict_flags(gravity_codecs)
endif()

if(GRAVITY_ENABLE_NET_CURL)
    add_library(gravity_net_curl STATIC
        src/adapters/net_curl.cpp
    )
    target_include_directories(gravity_net_curl PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(gravity_net_curl PUBLIC gravity_core gravity_url gravity_net)
    target_compile_definitions(gravity_net_curl PUBLIC GRAVITY_HAVE_NET_CURL=1)
    find_package(CURL QUIET)
    if(CURL_FOUND)
        target_link_libraries(gravity_net_curl PRIVATE CURL::libcurl)
        target_compile_definitions(gravity_net_curl PRIVATE GRAVITY_NET_CURL_USE_LIBCURL=1)
    elseif(WIN32)
        target_link_libraries(gravity_net_curl PRIVATE winhttp)
    endif()
    gravity_apply_strict_flags(gravity_net_curl)
endif()

if(GRAVITY_ENABLE_QUICKJS)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/quickjs/quickjs.c")
        message(FATAL_ERROR "Missing third_party/quickjs/quickjs.c. Run scripts/fetch_specs.py or pass -DGRAVITY_ENABLE_QUICKJS=OFF")
    endif()
    add_library(gravity_quickjs_vendor STATIC
        third_party/quickjs/dtoa.c
        third_party/quickjs/libregexp.c
        third_party/quickjs/libunicode.c
        third_party/quickjs/quickjs.c
    )
    target_include_directories(gravity_quickjs_vendor PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/quickjs>
    )
    target_compile_definitions(gravity_quickjs_vendor PRIVATE
        QUICKJS_NG_BUILD
        _GNU_SOURCE
        $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN>
        $<$<BOOL:${WIN32}>:_WIN32_WINNT=0x0601>
    )
    if(MSVC)
        target_compile_options(gravity_quickjs_vendor PRIVATE /W0 /utf-8)
    else()
        target_compile_options(gravity_quickjs_vendor PRIVATE -w)
        if(GRAVITY_ENABLE_SANITIZERS)
            # Clang -O0 + ASan disables switch stack-slot sharing in quickjs.c::JS_CallInternal (~64 KiB/frame).
            # -O1 keeps full ASan/UBSan instrumentation and frame pointers while restoring bounded VM stack frames.
            target_compile_options(gravity_quickjs_vendor PRIVATE -O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(gravity_quickjs_vendor PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(gravity_quickjs_vendor PUBLIC m ${CMAKE_DL_LIBS} Threads::Threads)
    endif()

    add_library(gravity_script_quickjs STATIC
        src/adapters/quickjs/quickjs_core.cpp
        src/adapters/quickjs/quickjs_dom.cpp
        src/adapters/quickjs/quickjs_cssom.cpp
        src/adapters/quickjs/quickjs_svg_url.cpp
        src/adapters/quickjs/quickjs_html_forms.cpp
        src/adapters/quickjs/quickjs_html_media_canvas.cpp
    )
    target_include_directories(gravity_script_quickjs PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(gravity_script_quickjs PUBLIC gravity_core gravity_encoding gravity_dom gravity_html gravity_css gravity_url gravity_net gravity_script)
    target_link_libraries(gravity_script_quickjs PRIVATE gravity_quickjs_vendor)
    target_compile_definitions(gravity_script_quickjs PUBLIC GRAVITY_HAVE_QUICKJS=1)
    gravity_apply_strict_flags(gravity_script_quickjs)
endif()

add_executable(gravity_cli src/cli/gravity_cli.cpp)
target_link_libraries(gravity_cli PRIVATE gravity_engine)
if(GRAVITY_ENABLE_BUILTIN_CODECS)
    target_link_libraries(gravity_cli PRIVATE gravity_codecs)
endif()
if(GRAVITY_ENABLE_QUICKJS)
    target_link_libraries(gravity_cli PRIVATE gravity_script_quickjs)
endif()
if(GRAVITY_ENABLE_NET_CURL)
    target_link_libraries(gravity_cli PRIVATE gravity_net_curl)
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

    add_executable(gravity_test_rasterizer_simd_tiles tests/unit/test_rasterizer_simd_tiles.cpp)
    target_link_libraries(gravity_test_rasterizer_simd_tiles PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_rasterizer_simd_tiles PRIVATE gravity_codecs)
    endif()
    gravity_apply_strict_flags(gravity_test_rasterizer_simd_tiles)
    add_test(NAME unit_rasterizer_simd_tiles COMMAND gravity_test_rasterizer_simd_tiles)

    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        add_executable(gravity_test_codecs_and_paint tests/unit/test_codecs_and_paint.cpp)
        target_link_libraries(gravity_test_codecs_and_paint PRIVATE gravity_engine gravity_codecs)
        gravity_apply_strict_flags(gravity_test_codecs_and_paint)
        add_test(NAME unit_codecs_and_paint COMMAND gravity_test_codecs_and_paint)
    endif()

    add_executable(gravity_test_cli_options tests/unit/test_cli_e2e.cpp)
    target_include_directories(gravity_test_cli_options PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/cli)
    target_link_libraries(gravity_test_cli_options PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_cli_options)
    add_test(NAME unit_cli_options COMMAND gravity_test_cli_options)

    add_executable(gravity_test_net tests/unit/test_net.cpp)
    target_link_libraries(gravity_test_net PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_net)
    add_test(NAME unit_net COMMAND gravity_test_net)

    if(GRAVITY_ENABLE_NET_CURL)
        add_executable(gravity_test_net_curl tests/unit/test_net_curl.cpp)
        target_link_libraries(gravity_test_net_curl PRIVATE gravity_engine gravity_net_curl)
        if(WIN32)
            target_link_libraries(gravity_test_net_curl PRIVATE ws2_32)
        endif()
        gravity_apply_strict_flags(gravity_test_net_curl)
        add_test(NAME unit_net_curl COMMAND gravity_test_net_curl)
    endif()

    add_executable(gravity_test_script_engine tests/unit/test_script_and_engine.cpp)
    target_link_libraries(gravity_test_script_engine PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_script_engine)
    add_test(NAME unit_script_engine COMMAND gravity_test_script_engine)

    if(GRAVITY_ENABLE_QUICKJS)
        add_executable(gravity_test_quickjs_runtime tests/unit/test_quickjs_runtime.cpp)
        target_link_libraries(gravity_test_quickjs_runtime PRIVATE gravity_engine gravity_script_quickjs)
        gravity_apply_strict_flags(gravity_test_quickjs_runtime)
        add_test(NAME unit_quickjs_runtime COMMAND gravity_test_quickjs_runtime)
    endif()

    add_executable(gravity_test_dom_events_script tests/unit/test_dom_events_script.cpp)
    target_link_libraries(gravity_test_dom_events_script PRIVATE gravity_engine)
    gravity_apply_strict_flags(gravity_test_dom_events_script)
    add_test(NAME unit_dom_events_script COMMAND gravity_test_dom_events_script)

    add_executable(gravity_test_phase19 tests/unit/test_phase19_event_loop_and_webapis.cpp)
    target_link_libraries(gravity_test_phase19 PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_QUICKJS)
        target_link_libraries(gravity_test_phase19 PRIVATE gravity_script_quickjs)
    endif()
    gravity_apply_strict_flags(gravity_test_phase19)
    add_test(NAME unit_phase19 COMMAND gravity_test_phase19)

    add_executable(gravity_test_paint_fx_w1a tests/unit/test_paint_fx_w1a.cpp)
    target_link_libraries(gravity_test_paint_fx_w1a PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_paint_fx_w1a PRIVATE gravity_codecs)
    endif()
    gravity_apply_strict_flags(gravity_test_paint_fx_w1a)
    add_test(NAME unit_paint_fx_w1a COMMAND gravity_test_paint_fx_w1a)

    add_executable(gravity_test_layout_text_wm_w1b tests/unit/test_layout_text_wm_w1b.cpp)
    target_link_libraries(gravity_test_layout_text_wm_w1b PRIVATE gravity_engine gravity_adapters)
    gravity_apply_strict_flags(gravity_test_layout_text_wm_w1b)
    add_test(NAME unit_layout_text_wm_w1b COMMAND gravity_test_layout_text_wm_w1b)

    add_executable(gravity_test_layout_anchor_sizing_w1c tests/unit/test_layout_anchor_sizing_w1c.cpp)
    target_link_libraries(gravity_test_layout_anchor_sizing_w1c PRIVATE gravity_engine gravity_adapters)
    gravity_apply_strict_flags(gravity_test_layout_anchor_sizing_w1c)
    add_test(NAME unit_layout_anchor_sizing_w1c COMMAND gravity_test_layout_anchor_sizing_w1c)

    add_executable(gravity_test_url_svg_cssom_w1d tests/unit/test_url_svg_cssom_w1d.cpp)
    target_link_libraries(gravity_test_url_svg_cssom_w1d PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_url_svg_cssom_w1d PRIVATE gravity_codecs)
    endif()
    if(GRAVITY_ENABLE_QUICKJS)
        target_link_libraries(gravity_test_url_svg_cssom_w1d PRIVATE gravity_script_quickjs)
    endif()
    gravity_apply_strict_flags(gravity_test_url_svg_cssom_w1d)
    add_test(NAME unit_url_svg_cssom_w1d COMMAND gravity_test_url_svg_cssom_w1d)

    add_executable(gravity_test_forms_canvas_media_w1e tests/unit/test_forms_canvas_media_w1e.cpp)
    target_link_libraries(gravity_test_forms_canvas_media_w1e PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_forms_canvas_media_w1e PRIVATE gravity_codecs)
    endif()
    if(GRAVITY_ENABLE_QUICKJS)
        target_link_libraries(gravity_test_forms_canvas_media_w1e PRIVATE gravity_script_quickjs)
    endif()
    gravity_apply_strict_flags(gravity_test_forms_canvas_media_w1e)
    add_test(NAME unit_forms_canvas_media_w1e COMMAND gravity_test_forms_canvas_media_w1e)

    add_executable(gravity_test_net_live_perf_w1f tests/unit/test_net_live_perf_w1f.cpp)
    target_include_directories(gravity_test_net_live_perf_w1f PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/cli)
    target_link_libraries(gravity_test_net_live_perf_w1f PRIVATE gravity_engine gravity_adapters)
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_net_live_perf_w1f PRIVATE gravity_codecs)
    endif()
    if(GRAVITY_ENABLE_NET_CURL)
        target_link_libraries(gravity_test_net_live_perf_w1f PRIVATE gravity_net_curl)
        if(WIN32)
            target_link_libraries(gravity_test_net_live_perf_w1f PRIVATE ws2_32)
        endif()
    endif()
    if(GRAVITY_ENABLE_QUICKJS)
        target_link_libraries(gravity_test_net_live_perf_w1f PRIVATE gravity_script_quickjs)
    endif()
    gravity_apply_strict_flags(gravity_test_net_live_perf_w1f)
    add_test(NAME unit_net_live_perf_w1f COMMAND gravity_test_net_live_perf_w1f)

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
    target_link_libraries(gravity_test_css_layout_conformance PRIVATE gravity_engine gravity_adapters)
    target_compile_definitions(gravity_test_css_layout_conformance PRIVATE
        GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        target_link_libraries(gravity_test_css_layout_conformance PRIVATE gravity_codecs)
    endif()
    gravity_apply_strict_flags(gravity_test_css_layout_conformance)
    add_test(NAME conformance_css_layout COMMAND gravity_test_css_layout_conformance)
    if(GRAVITY_ENABLE_FULL_WPT_REFTEST)
        add_test(NAME conformance_css_layout_full_pool
                 COMMAND gravity_test_css_layout_conformance --full-pool --strict
                         --report-json "${CMAKE_CURRENT_BINARY_DIR}/wpt_css_full_pool_report.json")
    endif()
    add_custom_target(gravity_wpt_full_pool_bench
        COMMAND gravity_test_css_layout_conformance --full-pool
                --report-json "${CMAKE_CURRENT_BINARY_DIR}/wpt_css_full_pool_report.json"
        DEPENDS gravity_test_css_layout_conformance
        COMMENT "Running full eligible WPT CSS Reftest pool with JSON/HTML/Markdown reports")
    if(GRAVITY_ENABLE_BUILTIN_CODECS)
        add_executable(gravity_test_svg_conformance tests/conformance/test_svg_conformance.cpp)
        target_link_libraries(gravity_test_svg_conformance PRIVATE gravity_engine gravity_codecs)
        if(GRAVITY_ENABLE_QUICKJS)
            target_link_libraries(gravity_test_svg_conformance PRIVATE gravity_script_quickjs)
            target_compile_definitions(gravity_test_svg_conformance PRIVATE GRAVITY_HAVE_QUICKJS=1)
        endif()
        target_compile_definitions(gravity_test_svg_conformance PRIVATE
            GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
        gravity_apply_strict_flags(gravity_test_svg_conformance)
        add_test(NAME conformance_svg COMMAND gravity_test_svg_conformance --jobs 28 --min-pct 97.8 --min-non-blank-pct 94.7)
    endif()
    if(GRAVITY_ENABLE_QUICKJS)
        add_executable(gravity_test_wpt_webplatform_conformance
            tests/conformance/test_wpt_webplatform_conformance.cpp)
        target_link_libraries(gravity_test_wpt_webplatform_conformance PRIVATE
            gravity_engine gravity_adapters gravity_script_quickjs)
        if(GRAVITY_ENABLE_BUILTIN_CODECS)
            target_link_libraries(gravity_test_wpt_webplatform_conformance PRIVATE gravity_codecs)
        endif()
        target_compile_definitions(gravity_test_wpt_webplatform_conformance PRIVATE
            GRAVITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
        gravity_apply_strict_flags(gravity_test_wpt_webplatform_conformance)
        add_test(NAME conformance_wpt_webplatform COMMAND gravity_test_wpt_webplatform_conformance)
    endif()
endif()

if(GRAVITY_BUILD_BENCHMARKS)
    add_executable(gravity_bench benchmarks/bench_pipeline.cpp)
    target_link_libraries(gravity_bench PRIVATE gravity_engine gravity_adapters)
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
if(GRAVITY_ENABLE_NET_CURL)
    list(APPEND GRAVITY_EXPORT_TARGETS gravity_net_curl)
endif()
if(GRAVITY_ENABLE_QUICKJS)
    list(APPEND GRAVITY_EXPORT_TARGETS gravity_quickjs_vendor gravity_script_quickjs)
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
