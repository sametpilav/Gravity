#include "cli_font_resolver.hpp"
#include "cli_options.hpp"
#include "cli_report.hpp"
#include "test_harness.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int test_cli_options_parsing_and_validation() {
    using namespace gravity::cli;

    /* Valid --html with --enable-js, --png, --font, --profile */
    char a0[] = "gravity_cli";
    char a1[] = "--html";
    char a2[] = "page.html";
    char a3[] = "--width";
    char a4[] = "1280";
    char a5[] = "--height";
    char a6[] = "720";
    char a7[] = "--enable-js";
    char a8[] = "--png";
    char a9[] = "out.png";
    char a10[] = "--font";
    char a11[] = "a.ttf";
    char a12[] = "--system-font";
    char a13[] = "--profile";
    char* argv_ok[] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13};
    CliOptions opts{};
    std::string err;
    GRAVITY_TEST_CHECK(parse_cli_options(14, argv_ok, opts, err));
    GRAVITY_TEST_CHECK(opts.html_path == "page.html");
    GRAVITY_TEST_CHECK(opts.width == 1280U && opts.height == 720U);
    GRAVITY_TEST_CHECK(opts.enable_js && opts.system_font && opts.profile);
    GRAVITY_TEST_CHECK(opts.png_path == "out.png");
    GRAVITY_TEST_CHECK(opts.font_paths.size() == 1U && opts.font_paths[0] == "a.ttf");
    GRAVITY_TEST_CHECK(opts.wait_ms == kDefaultWaitMsActive);

    /* Reject mutually exclusive --html and --url */
    char b0[] = "gravity_cli";
    char b1[] = "--html";
    char b2[] = "a.html";
    char b3[] = "--url";
    char b4[] = "https://example.com";
    char* argv_both[] = {b0, b1, b2, b3, b4};
    CliOptions opts_both{};
    GRAVITY_TEST_CHECK(!parse_cli_options(5, argv_both, opts_both, err));
    GRAVITY_TEST_CHECK(!err.empty());

    /* Reject missing input */
    char* argv_none[] = {b0};
    CliOptions opts_none{};
    GRAVITY_TEST_CHECK(!parse_cli_options(1, argv_none, opts_none, err));

    /* Reject out-of-range viewport width */
    char c1[] = "--width";
    char c2[] = "999999";
    char* argv_badw[] = {b0, b1, b2, c1, c2};
    CliOptions opts_badw{};
    GRAVITY_TEST_CHECK(!parse_cli_options(5, argv_badw, opts_badw, err));

    /* Valid --url defaults fetch wait budget */
    char* argv_url[] = {b0, b3, b4};
    CliOptions opts_url{};
    GRAVITY_TEST_CHECK(parse_cli_options(3, argv_url, opts_url, err));
    GRAVITY_TEST_CHECK(opts_url.url == "https://example.com");
    GRAVITY_TEST_CHECK(opts_url.wait_ms == kDefaultWaitMsActive);
    GRAVITY_TEST_CHECK(!opts_url.allow_insecure_tls);
    return 0;
}

int test_cli_json_report_escaping_and_bounded_reader() {
    using namespace gravity::cli;

    GRAVITY_TEST_CHECK(json_escape("a\"b\\c\nd\te") == "a\\\"b\\\\c\\nd\\te");

    const auto tmp = std::filesystem::temp_directory_path() / "gravity_cli_report_test.json";
    CliRenderReport r{};
    r.input = "https://example.com/a\"b";
    r.net_backend = "winhttp";
    r.width = 800U;
    r.height = 600U;
    r.dom_nodes = 42U;
    r.display_commands = 128U;
    r.png_bytes = 4096U;
    r.js_enabled = true;
    r.fetch_enabled = true;
    r.fonts_loaded.push_back("C:\\Fonts\\segoeui.ttf");
    r.load_ms = 12.5;
    r.render_ms = 4.25;
    r.encode_ms = 1.75;
    r.total_ms = 18.5;

    GRAVITY_TEST_CHECK(write_json_report(tmp.string(), r));
    std::vector<uint8_t> bytes;
    std::string err;
    GRAVITY_TEST_CHECK(read_file_bounded(tmp.string(), 65536U, bytes, err));
    const std::string txt(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    GRAVITY_TEST_CHECK(txt.find("\"dom_nodes\": 42") != std::string::npos);
    GRAVITY_TEST_CHECK(txt.find("\"https://example.com/a\\\"b\"") != std::string::npos);
    GRAVITY_TEST_CHECK(txt.find("\"C:\\\\Fonts\\\\segoeui.ttf\"") != std::string::npos);
    GRAVITY_TEST_CHECK(txt.find("\"ok\": true") != std::string::npos);

    /* Size cap enforcement */
    GRAVITY_TEST_CHECK(!read_file_bounded(tmp.string(), 8U, bytes, err));
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_cli_options_parsing_and_validation);
    GRAVITY_RUN_TEST(test_cli_json_report_escaping_and_bounded_reader);
    GRAVITY_TEST_SUMMARY();
}
