#include "gravity/adapters/reference_ports.h"
#include "gravity/adapters/script_quickjs.h"
#include "gravity/gravity.hpp"
#include "../unit/test_harness.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kViewportW = 800U;
constexpr uint32_t kViewportH = 600U;
constexpr uint32_t kSelfTestViewportW = 400U;
constexpr uint32_t kSelfTestViewportH = 300U;
constexpr uint64_t kTickAdvanceMs = 16ULL;
constexpr size_t kMaxTicksPerTest = 16U;
constexpr int kSelfTestTickCount = 6;
constexpr size_t kDefaultSamplePerSuite = 25U;
constexpr size_t kMaxWorkersCap = 64U;
constexpr size_t kQuickJsTestMemLimitBytes = 32U * 1024U * 1024U;
constexpr size_t kHeaderPeekBytes = 8192U;
constexpr std::string_view kWptResMarker = "__WPT_RES__:";

struct WptSuiteDef {
    const char* name;
    const char* rel_dir;
};

constexpr WptSuiteDef kSuites[] = {
    {"dom", "dom"},
    {"html", "html/syntax/parsing"},
    {"fetch", "fetch"},
    {"css", "css"},
};

bool read_file_bytes(const fs::path& p, std::string& out) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

struct VirtualWptTransportCtx {
    fs::path wpt_root;
    std::string shim_js;
    std::string current_dir_rel;
};

std::string path_to_utf8(const fs::path& p) {
    const std::u8string u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path utf8_to_path(std::string_view sv) {
    std::u8string u8;
    u8.resize(sv.size());
    if (!sv.empty()) std::memcpy(u8.data(), sv.data(), sv.size());
    return fs::path(u8);
}

struct StoredVfsResp {
    std::string body;
    std::string ct;
};

void vfs_release_resp(GravityTransportResponse* resp, void* ctx) {
    (void)ctx;
    delete static_cast<StoredVfsResp*>(resp != nullptr ? resp->release_ctx : nullptr);
    if (resp != nullptr) {
        resp->body = nullptr;
        resp->body_len = 0U;
        resp->headers = nullptr;
        resp->header_count = 0U;
    }
}

GravityStatus vfs_transport_execute(const GravityTransportRequest* req,
                                    GravityTransportResponse* out_resp,
                                    void* user_ctx) {
    const auto* ctx = static_cast<const VirtualWptTransportCtx*>(user_ctx);
    if (ctx == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_resp, 0, sizeof(*out_resp));

    const GravityStrSpan path_sp = gravity_url_pathname(req->url);
    std::string url_path(path_sp.data != nullptr ? path_sp.data : "/",
                         path_sp.length > 0U ? path_sp.length : 1U);

    auto* holder = new StoredVfsResp();
    if (url_path == "/resources/testharness.js") {
        holder->body = ctx->shim_js;
        holder->ct = "application/javascript";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else if (url_path == "/resources/testharnessreport.js") {
        holder->body = "/* report shim */";
        holder->ct = "application/javascript";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else {
        std::string rel = url_path;
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        const fs::path candidate = ctx->wpt_root / utf8_to_path(rel);
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec) && read_file_bytes(candidate, holder->body)) {
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
            if (rel.ends_with(".js")) holder->ct = "application/javascript";
            else if (rel.ends_with(".css")) holder->ct = "text/css";
            else if (rel.ends_with(".html")) holder->ct = "text/html";
            else holder->ct = "application/octet-stream";
        } else {
            out_resp->status_code = GRAVITY_REF_HTTP_NOT_FOUND;
        }
    }
    out_resp->body = reinterpret_cast<uint8_t*>(holder->body.data());
    out_resp->body_len = holder->body.size();
    out_resp->release = &vfs_release_resp;
    out_resp->release_ctx = holder;
    return GRAVITY_OK;
}

struct SingleWptOutcome {
    std::string rel_path;
    std::string suite;
    bool uses_testdriver = false;
    bool file_passed = false;
    int subtests_total = 0;
    int subtests_passed = 0;
    int subtests_failed = 0;
    std::string js_error;
};

struct DiscoveredWptTarget {
    std::string suite;
    std::string rel_path;
    bool uses_testdriver = false;
};

int extract_json_int_field(std::string_view json, std::string_view key, int fallback) noexcept {
    const std::string pat = "\"" + std::string(key) + "\":";
    const size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return fallback;
    size_t i = pos + pat.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    int val = 0;
    bool any = false;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        val = val * 10 + (json[i] - '0');
        any = true;
        ++i;
    }
    return any ? val : fallback;
}

SingleWptOutcome run_single_wpt_js_file(const fs::path& wpt_root,
                                         const std::string& shim_js,
                                         const std::string& suite_name,
                                         const std::string& rel_path,
                                         bool uses_testdriver) {
    SingleWptOutcome out{};
    out.rel_path = rel_path;
    out.suite = suite_name;
    out.uses_testdriver = uses_testdriver;

    std::string html;
    if (!read_file_bytes(wpt_root / utf8_to_path(rel_path), html)) {
        out.js_error = "read failed";
        return out;
    }

    VirtualWptTransportCtx vfs{
        wpt_root, shim_js, path_to_utf8(utf8_to_path(rel_path).parent_path())};
    GravityTransportPort tr_port{};
    tr_port.execute = &vfs_transport_execute;
    tr_port.user_ctx = &vfs;

    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    qcfg.memory_limit_bytes = kQuickJsTestMemLimitBytes;
    gravity::QuickJsRuntime qjs(&qcfg);
    if (!qjs.valid()) {
        out.js_error = "QuickJS init failed";
        return out;
    }

    GravityManualClockState clk{};
    (void)gravity_ref_manual_clock_init(&clk, 1000ULL, 1700000000LL);

    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = kViewportW;
    pcfg.viewport_height = kViewportH;
    pcfg.script_port = qjs.port();
    pcfg.transport = tr_port;
    pcfg.clock_port = clk.port;

    auto page = gravity::Page::create(&pcfg);
    if (!page.valid()) {
        out.js_error = "Page init failed";
        return out;
    }

    /* Inject summary probe script before </head> / end of doc so GravityWptFinalize prints deterministically */
    std::string html_wrapped = html;
    html_wrapped.append(
        "<script>queueMicrotask(()=>{ if (globalThis.GravityWptFinalize) console.log('__WPT_RES__:' + globalThis.GravityWptFinalize()); });</script>");

    std::string url_rel = rel_path;
    std::replace(url_rel.begin(), url_rel.end(), '\\', '/');
    const std::string base_url = "https://wpt.test/" + url_rel;

    (void)page.load_html(html_wrapped, base_url);
    for (size_t ti = 0U; ti < kMaxTicksPerTest; ++ti) {
        if (qjs.console_log().find("__WPT_RES__:") != std::string_view::npos &&
            gravity_page_pending_task_count(page.handle()) == 0U) {
            break;
        }
        clk.monotonic_ms += kTickAdvanceMs;
        (void)page.tick(kTickAdvanceMs);
    }

    if (!qjs.last_error().empty()) out.js_error = std::string(qjs.last_error());
    const std::string_view clog = qjs.console_log();
    const size_t marker = clog.rfind(kWptResMarker);
    if (marker != std::string_view::npos) {
        const std::string_view json = clog.substr(marker + kWptResMarker.size());
        out.subtests_total = extract_json_int_field(json, "total", 0);
        out.subtests_passed = extract_json_int_field(json, "passed", 0);
        out.subtests_failed = extract_json_int_field(json, "failed", 0);
        out.file_passed = (out.subtests_total > 0 && out.subtests_failed == 0 && out.js_error.empty());
    }
    return out;
}

int test_wpt_testharness_shim_self_test() {
    const fs::path src_dir(GRAVITY_SOURCE_DIR);
    std::string shim_js;
    GRAVITY_TEST_CHECK(read_file_bytes(src_dir / "tests" / "conformance" / "wpt_testharness_shim.js", shim_js));

    VirtualWptTransportCtx vfs{src_dir / "third_party" / "specs" / "wpt", shim_js, ""};
    GravityTransportPort tr_port{};
    tr_port.execute = &vfs_transport_execute;
    tr_port.user_ctx = &vfs;

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kSelfTestViewportW;
    cfg.viewport_height = kSelfTestViewportH;
    cfg.script_port = qjs.port();
    cfg.transport = tr_port;
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><meta charset='utf-8'>"
        "<script src='/resources/testharness.js'></script>"
        "<script src='/resources/testharnessreport.js'></script>"
        "<script>"
        "test(() => { assert_equals(1 + 1, 2); assert_array_equals([1, 2], [1, 2]); }, 'sync pass');"
        "async_test(t => { queueMicrotask(t.step_func_done(() => { assert_true(true); })); }, 'async pass');"
        "promise_test(async () => { assert_throws_dom('SyntaxError', () => { throw new DOMException('bad', 'SyntaxError'); }); }, 'promise pass');"
        "queueMicrotask(() => queueMicrotask(() => console.log('__WPT_RES__:' + globalThis.GravityWptFinalize())));"
        "</script>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://wpt.test/self.html") == GRAVITY_OK);
    for (int i = 0; i < kSelfTestTickCount; ++i) GRAVITY_TEST_CHECK(page.tick(kTickAdvanceMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());

    const std::string_view clog = qjs.console_log();
    const size_t marker = clog.rfind(kWptResMarker);
    GRAVITY_TEST_CHECK(marker != std::string_view::npos);
    const std::string_view json = clog.substr(marker + kWptResMarker.size());
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "total", 0) == 3);
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "passed", 0) == 3);
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "failed", -1) == 0);
    return 0;
}

std::vector<DiscoveredWptTarget> discover_wpt_js_tests(
    const fs::path& wpt_root,
    std::string_view suite_filter,
    bool full_pool,
    bool exclude_testdriver,
    bool trace,
    size_t* out_excluded_testdriver) {
    std::vector<DiscoveredWptTarget> items;
    if (out_excluded_testdriver != nullptr) *out_excluded_testdriver = 0U;
    for (const auto& s : kSuites) {
        if (!suite_filter.empty() && suite_filter != "all" && suite_filter != s.name) continue;
        const fs::path dir = wpt_root / fs::path(s.rel_dir);
        std::error_code ec;
        if (!fs::exists(dir, ec)) {
            if (trace) {
                std::printf("[wpt-testharness] missing suite dir %s (%s)\n",
                            path_to_utf8(dir).c_str(), ec.message().c_str());
            }
            continue;
        }

        std::vector<DiscoveredWptTarget> dir_files;
        std::error_code dir_ec;
        fs::recursive_directory_iterator it(
            dir, fs::directory_options::skip_permission_denied, dir_ec);
        const fs::recursive_directory_iterator end_it;
        if (dir_ec && trace) {
            std::printf("[wpt-testharness] iterator init error in %s: %s\n",
                        path_to_utf8(dir).c_str(), dir_ec.message().c_str());
        }
        size_t scanned_html = 0U;
        while (it != end_it) {
            const fs::directory_entry& ent = *it;
            std::error_code st_ec;
            if (ent.is_regular_file(st_ec)) {
                const std::string fname = path_to_utf8(ent.path().filename());
                if (fname.ends_with(".html") && !fname.ends_with("-ref.html")) {
                    ++scanned_html;
                    std::string body;
                    if (read_file_bytes(ent.path(), body)) {
                        const std::string_view head =
                            std::string_view(body).substr(0U, std::min(body.size(), kHeaderPeekBytes));
                        if (head.find("testharness.js") != std::string_view::npos) {
                            const bool uses_td =
                                (body.find("testdriver.js") != std::string::npos);
                            if (exclude_testdriver && uses_td) {
                                if (out_excluded_testdriver != nullptr) ++(*out_excluded_testdriver);
                            } else {
                                const fs::path relp = ent.path().lexically_relative(wpt_root);
                                const std::string rel_u8 = path_to_utf8(relp);
                                if (!rel_u8.empty() && !rel_u8.starts_with("..")) {
                                    dir_files.push_back(DiscoveredWptTarget{s.name, rel_u8, uses_td});
                                }
                            }
                        }
                    }
                }
            }
            it.increment(dir_ec);
            if (dir_ec) {
                if (trace) {
                    std::printf("[wpt-testharness] step error in %s: %s\n",
                                s.name, dir_ec.message().c_str());
                }
                dir_ec.clear();
            }
        }
        if (trace) {
            std::printf("[wpt-testharness] suite=%s scanned_html=%zu matched=%zu\n",
                        s.name, scanned_html, dir_files.size());
        }
        std::sort(dir_files.begin(), dir_files.end(),
                  [](const DiscoveredWptTarget& a, const DiscoveredWptTarget& b) {
                      return a.rel_path < b.rel_path;
                  });
        if (!full_pool && dir_files.size() > kDefaultSamplePerSuite) {
            dir_files.resize(kDefaultSamplePerSuite);
        }
        for (auto& rf : dir_files) items.push_back(std::move(rf));
    }
    return items;
}

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8U);
    for (char c : sv) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (static_cast<unsigned char>(c) < 0x20U) out += ' ';
        else out += c;
    }
    return out;
}

void write_wpt_webplatform_reports(const fs::path& json_path,
                                   const std::vector<SingleWptOutcome>& outcomes) {
    std::error_code ec;
    if (json_path.has_parent_path()) fs::create_directories(json_path.parent_path(), ec);

    std::ofstream jout(json_path, std::ios::binary | std::ios::trunc);
    if (jout.is_open()) {
        jout << "{\n  \"suites\": {\n";
        for (size_t si = 0U; si < std::size(kSuites); ++si) {
            int f_tot = 0, f_pass = 0, s_tot = 0, s_pass = 0;
            int cf_tot = 0, cf_pass = 0, cs_tot = 0, cs_pass = 0, td_tot = 0;
            for (const auto& o : outcomes) {
                if (o.suite == kSuites[si].name) {
                    ++f_tot;
                    if (o.file_passed) ++f_pass;
                    s_tot += o.subtests_total;
                    s_pass += o.subtests_passed;
                    if (o.uses_testdriver) {
                        ++td_tot;
                    } else {
                        ++cf_tot;
                        if (o.file_passed) ++cf_pass;
                        cs_tot += o.subtests_total;
                        cs_pass += o.subtests_passed;
                    }
                }
            }
            jout << "    \"" << kSuites[si].name << "\": {\"files_passed\": " << f_pass
                 << ", \"files_total\": " << f_tot << ", \"subtests_passed\": " << s_pass
                 << ", \"subtests_total\": " << s_tot
                 << ", \"core_files_passed\": " << cf_pass
                 << ", \"core_files_total\": " << cf_tot
                 << ", \"core_subtests_passed\": " << cs_pass
                 << ", \"core_subtests_total\": " << cs_tot
                 << ", \"testdriver_files_total\": " << td_tot << "}";
            jout << (si + 1U < std::size(kSuites) ? ",\n" : "\n");
        }
        jout << "  },\n  \"failures\": [\n";
        bool first_fail = true;
        for (const auto& o : outcomes) {
            if (o.file_passed) continue;
            if (!first_fail) jout << ",\n";
            first_fail = false;
            jout << "    {\"suite\": \"" << json_escape(o.suite)
                 << "\", \"file\": \"" << json_escape(o.rel_path)
                 << "\", \"uses_testdriver\": " << (o.uses_testdriver ? "true" : "false")
                 << ", \"subtests_passed\": " << o.subtests_passed
                 << ", \"subtests_total\": " << o.subtests_total
                 << ", \"error\": \"" << json_escape(o.js_error) << "\"}";
        }
        jout << "\n  ]\n}\n";
    }
}

} /* namespace */

int main(int argc, char** argv) {
    bool full_pool = false;
    bool strict = false;
    bool trace = false;
    bool exclude_testdriver = false;
    size_t jobs_override = 0U;
    std::string suite_filter = "all";
    fs::path report_json;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--full-pool") full_pool = true;
        else if (arg == "--strict") strict = true;
        else if (arg == "--trace") trace = true;
        else if (arg == "--exclude-testdriver") exclude_testdriver = true;
        else if (arg == "--jobs" && i + 1 < argc) jobs_override = static_cast<size_t>(std::atoi(argv[++i]));
        else if (arg == "--suite" && i + 1 < argc) suite_filter = argv[++i];
        else if (arg == "--report-json" && i + 1 < argc) report_json = argv[++i];
    }

    GRAVITY_RUN_TEST(test_wpt_testharness_shim_self_test);

    const fs::path src_dir(GRAVITY_SOURCE_DIR);
    const fs::path wpt_root = src_dir / "third_party" / "specs" / "wpt";
    std::string shim_js;
    if (!read_file_bytes(src_dir / "tests" / "conformance" / "wpt_testharness_shim.js", shim_js)) {
        return 1;
    }

    size_t excluded_td = 0U;
    const auto targets = discover_wpt_js_tests(
        wpt_root, suite_filter, full_pool, exclude_testdriver, trace, &excluded_td);
    std::printf("[wpt-testharness] discovered %zu targets (suite=%s, full_pool=%d, excluded_testdriver=%zu)\n",
                targets.size(), suite_filter.c_str(), full_pool ? 1 : 0, excluded_td);
    std::fflush(stdout);
    if (!targets.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<SingleWptOutcome> outcomes(targets.size());
        std::atomic<size_t> next_idx{0U};
        const size_t hw =
            jobs_override > 0U
                ? std::min(jobs_override, targets.size())
                : std::clamp<size_t>(std::thread::hardware_concurrency(), 1U,
                                       std::min(kMaxWorkersCap, targets.size()));
        std::vector<std::thread> workers;
        workers.reserve(hw);
        for (size_t wi = 0U; wi < hw; ++wi) {
            workers.emplace_back([&]() {
                for (;;) {
                    const size_t idx = next_idx.fetch_add(1U, std::memory_order_relaxed);
                    if (idx >= targets.size()) break;
                    if (trace) {
                        std::printf("RUN [%zu]: %s\n", idx, targets[idx].rel_path.c_str());
                        std::fflush(stdout);
                    }
                    outcomes[idx] = run_single_wpt_js_file(
                        wpt_root, shim_js, targets[idx].suite, targets[idx].rel_path,
                        targets[idx].uses_testdriver);
                }
            });
        }
        for (auto& w : workers) w.join();
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        int grand_files = 0, grand_pass = 0, grand_sub_t = 0, grand_sub_p = 0;
        int core_files = 0, core_pass = 0, core_sub_t = 0, core_sub_p = 0;
        for (const auto& s : kSuites) {
            int f_tot = 0, f_pass = 0, s_tot = 0, s_pass = 0;
            int cf_tot = 0, cf_pass = 0, cs_tot = 0, cs_pass = 0;
            for (const auto& o : outcomes) {
                if (o.suite == s.name) {
                    ++f_tot;
                    if (o.file_passed) ++f_pass;
                    s_tot += o.subtests_total;
                    s_pass += o.subtests_passed;
                    if (!o.uses_testdriver) {
                        ++cf_tot;
                        if (o.file_passed) ++cf_pass;
                        cs_tot += o.subtests_total;
                        cs_pass += o.subtests_passed;
                    }
                }
            }
            if (f_tot > 0) {
                grand_files += f_tot;
                grand_pass += f_pass;
                grand_sub_t += s_tot;
                grand_sub_p += s_pass;
                core_files += cf_tot;
                core_pass += cf_pass;
                core_sub_t += cs_tot;
                core_sub_p += cs_pass;
                const double cf_pct = cf_tot > 0 ? (100.0 * cf_pass / cf_tot) : 0.0;
                const double cs_pct = cs_tot > 0 ? (100.0 * cs_pass / cs_tot) : 0.0;
                std::printf("[wpt-testharness] %-8s %4d / %4d files  (%5d / %5d subtests) | core: %4d/%4d (%.2f%%) files, %5d/%5d (%.2f%%) subtests\n",
                            s.name, f_pass, f_tot, s_pass, s_tot,
                            cf_pass, cf_tot, cf_pct, cs_pass, cs_tot, cs_pct);
            }
        }
        std::printf("[wpt-testharness] TOTAL    %4d / %4d files  (%5d / %5d subtests) | core: %4d/%4d files, %5d/%5d subtests in %.1f ms (%zu workers)\n",
                    grand_pass, grand_files, grand_sub_p, grand_sub_t,
                    core_pass, core_files, core_sub_p, core_sub_t, elapsed_ms, hw);

        if (!report_json.empty()) write_wpt_webplatform_reports(report_json, outcomes);
        if (strict && grand_pass != grand_files) return 1;
        if (grand_sub_p == 0 && grand_files > 0) return 1;
    }

    GRAVITY_TEST_SUMMARY();
}
