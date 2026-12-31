#include "cli_font_resolver.hpp"
#include "cli_options.hpp"
#include "cli_report.hpp"
#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string g_test_argv0;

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

int test_cli_interactive_flags_and_a11y_options() {
    using namespace gravity::cli;

    /* 1. Ordered --type (with attr selector & '=' in text), --click, --scroll-y, --dump-a11y <path> */
    {
        std::array<std::string, 13U> raw = {
            "gravity_cli", "--html", "form.html",
            "--type", "input[name=q]=a=b",
            "--click", "#submit",
            "--scroll-y", "240.5",
            "--scroll-y", "-40",
            "--dump-a11y", "a11y_out.json",
        };
        std::array<char*, 13U> argv{};
        for (size_t i = 0U; i < raw.size(); ++i) argv[i] = raw[i].data();
        CliOptions opts{};
        std::string err;
        GRAVITY_TEST_CHECK(parse_cli_options(static_cast<int>(argv.size()), argv.data(), opts, err));
        GRAVITY_TEST_CHECK(opts.dump_a11y && opts.dump_a11y_json_path == "a11y_out.json");
        GRAVITY_TEST_CHECK(opts.actions.size() == 4U);
        GRAVITY_TEST_CHECK(opts.actions[0].kind == CliActionKind::Type &&
                           opts.actions[0].selector == "input[name=q]" &&
                           opts.actions[0].text == "a=b");
        GRAVITY_TEST_CHECK(opts.actions[1].kind == CliActionKind::Click &&
                           opts.actions[1].selector == "#submit");
        GRAVITY_TEST_CHECK(opts.actions[2].kind == CliActionKind::ScrollY &&
                           std::fabs(opts.actions[2].scroll_y_px - 240.5F) < 0.01F);
        GRAVITY_TEST_CHECK(opts.actions[3].kind == CliActionKind::ScrollY &&
                           std::fabs(opts.actions[3].scroll_y_px - (-40.0F)) < 0.01F);
    }

    /* 2. Backwards-compatible bare --dump-a11y before another flag and at end of argv */
    {
        std::array<std::string, 6U> raw = {
            "gravity_cli", "--html", "p.html", "--dump-a11y", "--png", "out.png",
        };
        std::array<char*, 6U> argv{};
        for (size_t i = 0U; i < raw.size(); ++i) argv[i] = raw[i].data();
        CliOptions opts{};
        std::string err;
        GRAVITY_TEST_CHECK(parse_cli_options(static_cast<int>(argv.size()), argv.data(), opts, err));
        GRAVITY_TEST_CHECK(opts.dump_a11y && opts.dump_a11y_json_path.empty());
        GRAVITY_TEST_CHECK(opts.png_path == "out.png");
    }

    /* 3. --dump-a11y=<path.json> and --dump-a11y - (explicit stdout summary) */
    {
        std::array<std::string, 4U> raw = {
            "gravity_cli", "--html", "p.html", "--dump-a11y=tree.json",
        };
        std::array<char*, 4U> argv{};
        for (size_t i = 0U; i < raw.size(); ++i) argv[i] = raw[i].data();
        CliOptions opts{};
        std::string err;
        GRAVITY_TEST_CHECK(parse_cli_options(static_cast<int>(argv.size()), argv.data(), opts, err));
        GRAVITY_TEST_CHECK(opts.dump_a11y && opts.dump_a11y_json_path == "tree.json");

        std::array<std::string, 5U> raw_stdout = {
            "gravity_cli", "--html", "p.html", "--dump-a11y", "-",
        };
        std::array<char*, 5U> argv_stdout{};
        for (size_t i = 0U; i < raw_stdout.size(); ++i) argv_stdout[i] = raw_stdout[i].data();
        CliOptions opts_stdout{};
        GRAVITY_TEST_CHECK(parse_cli_options(
            static_cast<int>(argv_stdout.size()), argv_stdout.data(), opts_stdout, err));
        GRAVITY_TEST_CHECK(opts_stdout.dump_a11y && opts_stdout.dump_a11y_json_path.empty());
    }

    /* 4. Reject invalid --click / --type / --scroll-y / --dump-a11y= inputs */
    auto expect_fail = [](std::initializer_list<const char*> items) -> bool {
        std::vector<std::string> storage;
        std::vector<char*> argv;
        for (const char* s : items) storage.emplace_back(s);
        for (std::string& s : storage) argv.push_back(s.data());
        CliOptions opts{};
        std::string err;
        return !parse_cli_options(static_cast<int>(argv.size()), argv.data(), opts, err) &&
               !err.empty();
    };
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--click", "   "}));
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--type", "missing_equals"}));
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--type", "=empty_sel"}));
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--scroll-y", "NaN"}));
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--scroll-y", "99999999"}));
    GRAVITY_TEST_CHECK(expect_fail({"gravity_cli", "--html", "p.html", "--dump-a11y="}));
    return 0;
}

int test_cli_a11y_json_and_interactive_e2e() {
    using namespace gravity::cli;
    constexpr uint32_t kTestVpW = 320U;
    constexpr uint32_t kTestVpH = 200U;
    constexpr size_t kMaxReadBytes = 256U * 1024U;
    constexpr std::string_view kInteractiveHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;background:#ffffff;}"
        "#name{display:block;width:160px;height:24px;}"
        "#agree{display:block;width:24px;height:24px;}"
        "#go{display:block;width:80px;height:24px;}"
        "#spacer{display:block;width:100px;height:1200px;}"
        "</style></head><body>"
        "<h1>Interactive Form</h1>"
        "<input id='name' type='text' aria-label='User Name'>"
        "<input id='agree' type='checkbox' aria-label='Accept Terms'>"
        "<button id='go'>Submit</button>"
        "<div id='spacer'></div>"
        "</body></html>";

    const std::filesystem::path tmp_dir = std::filesystem::temp_directory_path();
    const std::filesystem::path a11y_direct = tmp_dir / "gravity_cli_a11y_direct.json";

    /* 1. Direct GravityPage + write_a11y_json verification */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kTestVpW;
        cfg.viewport_height = kTestVpH;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kInteractiveHtml, "https://cli-e2e.local/") == GRAVITY_OK);

        /* Focus #name, type "Hi", click #agree */
        const GravityNodeId name_n = page.query_selector("#name");
        const GravityNodeId agree_n = page.query_selector("#agree");
        GRAVITY_TEST_CHECK(name_n != GRAVITY_NODE_INVALID && agree_n != GRAVITY_NODE_INVALID);
        GravityLayoutBoxView name_bv{}, agree_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), name_n), &name_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), agree_n), &agree_bv));

        GravityPointerEvent down{};
        down.kind = GRAVITY_POINTER_DOWN;
        down.x_px = name_bv.border_box.x + name_bv.border_box.width * 0.5F;
        down.y_px = name_bv.border_box.y + name_bv.border_box.height * 0.5F;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(down) == GRAVITY_OK);

        for (char c : std::string_view("Hi")) {
            GravityKeyEvent kev{};
            kev.kind = GRAVITY_KEY_DOWN;
            kev.key[0] = c;
            kev.codepoint = static_cast<uint32_t>(static_cast<unsigned char>(c));
            GRAVITY_TEST_CHECK(page.dispatch_key_event(kev) == GRAVITY_OK);
        }

        GravityPointerEvent click_cb{};
        click_cb.kind = GRAVITY_POINTER_CLICK;
        click_cb.x_px = agree_bv.border_box.x + agree_bv.border_box.width * 0.5F;
        click_cb.y_px = agree_bv.border_box.y + agree_bv.border_box.height * 0.5F;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(click_cb) == GRAVITY_OK);

        GravityAccessibilityTree* ax = nullptr;
        GRAVITY_TEST_CHECK(
            gravity_page_build_accessibility_tree(page.handle(), nullptr, &ax) == GRAVITY_OK &&
            ax != nullptr);
        size_t node_cnt = 0U;
        GRAVITY_TEST_CHECK(write_a11y_json(a11y_direct.string(), ax, &node_cnt));
        gravity_accessibility_tree_destroy(ax);
        GRAVITY_TEST_CHECK(node_cnt >= 4U);

        std::vector<uint8_t> bytes;
        std::string err;
        GRAVITY_TEST_CHECK(read_file_bounded(a11y_direct.string(), kMaxReadBytes, bytes, err));
        const std::string json_txt(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        GRAVITY_TEST_CHECK(json_txt.find("\"role\": \"textbox\"") != std::string::npos);
        GRAVITY_TEST_CHECK(json_txt.find("\"value\": \"Hi\"") != std::string::npos);
        GRAVITY_TEST_CHECK(json_txt.find("\"role\": \"checkbox\"") != std::string::npos);
        GRAVITY_TEST_CHECK(json_txt.find("\"checked\": true") != std::string::npos);
        GRAVITY_TEST_CHECK(json_txt.find("\"role\": \"heading\"") != std::string::npos);
        std::error_code ec;
        std::filesystem::remove(a11y_direct, ec);
    }

    /* 2. Full black-box gravity_cli subprocess E2E when binary is colocated with test exe */
    if (!g_test_argv0.empty()) {
        std::error_code ec;
        const std::filesystem::path bin_dir = std::filesystem::path(g_test_argv0).parent_path();
#ifdef _WIN32
        const std::filesystem::path cli_exe = bin_dir / "gravity_cli.exe";
#else
        const std::filesystem::path cli_exe = bin_dir / "gravity_cli";
#endif
        if (std::filesystem::exists(cli_exe, ec)) {
            const std::filesystem::path html_file = tmp_dir / "gravity_cli_e2e_input.html";
            const std::filesystem::path a11y_file = tmp_dir / "gravity_cli_e2e_a11y.json";
            const std::filesystem::path rep_file = tmp_dir / "gravity_cli_e2e_report.json";
            const std::filesystem::path png_file = tmp_dir / "gravity_cli_e2e_out.png";

            {
                std::ofstream ofs(html_file, std::ios::binary);
                GRAVITY_TEST_CHECK(static_cast<bool>(ofs));
                ofs.write(kInteractiveHtml.data(), static_cast<std::streamsize>(kInteractiveHtml.size()));
            }

            const std::string inner_cmd =
                "\"" + cli_exe.string() + "\" --html \"" + html_file.string() +
                "\" --width 320 --height 200 --type \"#name=Gravity\" --click \"#agree\""
                " --scroll-y 120 --dump-a11y \"" + a11y_file.string() +
                "\" --json-report \"" + rep_file.string() +
                "\" --png \"" + png_file.string() + "\"";
#ifdef _WIN32
            const std::string cmd = "\"" + inner_cmd + "\"";
#else
            const std::string cmd = inner_cmd;
#endif
            const int rc = std::system(cmd.c_str());
            GRAVITY_TEST_CHECK(rc == 0);

            std::vector<uint8_t> a11y_bytes, rep_bytes, png_bytes;
            std::string err;
            GRAVITY_TEST_CHECK(read_file_bounded(a11y_file.string(), kMaxReadBytes, a11y_bytes, err));
            GRAVITY_TEST_CHECK(read_file_bounded(rep_file.string(), kMaxReadBytes, rep_bytes, err));
            GRAVITY_TEST_CHECK(read_file_bounded(png_file.string(), kMaxReadBytes, png_bytes, err));

            const std::string a11y_txt(reinterpret_cast<const char*>(a11y_bytes.data()), a11y_bytes.size());
            const std::string rep_txt(reinterpret_cast<const char*>(rep_bytes.data()), rep_bytes.size());
            GRAVITY_TEST_CHECK(a11y_txt.find("\"value\": \"Gravity\"") != std::string::npos);
            GRAVITY_TEST_CHECK(a11y_txt.find("\"checked\": true") != std::string::npos);
            GRAVITY_TEST_CHECK(rep_txt.find("\"ok\": true") != std::string::npos);
            GRAVITY_TEST_CHECK(rep_txt.find("\"viewport_width\": 320") != std::string::npos);
            GRAVITY_TEST_CHECK(png_bytes.size() > static_cast<size_t>(GRAVITY_PNG_SIGNATURE_LEN));
            constexpr uint8_t kPngSig0 = 0x89U;
            GRAVITY_TEST_CHECK(png_bytes[0] == kPngSig0 && png_bytes[1] == 'P' &&
                               png_bytes[2] == 'N' && png_bytes[3] == 'G');

            std::filesystem::remove(html_file, ec);
            std::filesystem::remove(a11y_file, ec);
            std::filesystem::remove(rep_file, ec);
            std::filesystem::remove(png_file, ec);
        }
    }
    return 0;
}

} /* namespace */

int main(int argc, char** argv) {
    if (argc > 0 && argv != nullptr && argv[0] != nullptr) {
        g_test_argv0 = argv[0];
    }
    GRAVITY_RUN_TEST(test_cli_options_parsing_and_validation);
    GRAVITY_RUN_TEST(test_cli_json_report_escaping_and_bounded_reader);
    GRAVITY_RUN_TEST(test_cli_interactive_flags_and_a11y_options);
    GRAVITY_RUN_TEST(test_cli_a11y_json_and_interactive_e2e);
    GRAVITY_TEST_SUMMARY();
}
