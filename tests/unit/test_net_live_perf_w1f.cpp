#include "gravity/gravity.hpp"
#include "cli_options.hpp"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#ifdef GRAVITY_HAVE_NET_CURL
#include "gravity/adapters/net_curl.h"
#endif
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef GRAVITY_HAVE_NET_CURL
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
using W1fSock = SOCKET;
static constexpr W1fSock kW1fInvalidSock = INVALID_SOCKET;
static void w1f_close_sock(W1fSock s) {
    shutdown(s, SD_BOTH);
    closesocket(s);
}
static void w1f_shutdown_sock(W1fSock s) {
    shutdown(s, SD_BOTH);
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using W1fSock = int;
static constexpr W1fSock kW1fInvalidSock = -1;
static void w1f_close_sock(W1fSock s) {
    shutdown(s, SHUT_RDWR);
    close(s);
}
static void w1f_shutdown_sock(W1fSock s) {
    shutdown(s, SHUT_RDWR);
}
#endif
#endif

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
namespace gravity::codecs_internal {
struct GravityLoadedFont;
GravityLoadedFont* font_engine_create();
void font_engine_destroy(GravityLoadedFont* f);
GravityStatus font_engine_load(GravityLoadedFont* f, const uint8_t* bytes, size_t len);
bool font_engine_rasterize_shaped_run_subpixel(GravityLoadedFont* f,
                                               const char* utf8,
                                               size_t utf8_len,
                                               float fs,
                                               uint16_t weight,
                                               uint8_t direction,
                                               const char* font_family_utf8,
                                               size_t font_family_len,
                                               bool italic,
                                               float origin_x_subpixel,
                                               const GravityShapedGlyph** out_glyphs,
                                               size_t* out_count,
                                               void** out_run_token);
void font_engine_free_shaped_run(void* run_token);
GravityStatus resample_rgba_image(const uint8_t* src_rgba,
                                  uint32_t src_w,
                                  uint32_t src_h,
                                  uint32_t dst_w,
                                  uint32_t dst_h,
                                  GravityImageResampleFilter filter,
                                  std::vector<uint8_t>& out_rgba);
} /* namespace gravity::codecs_internal */
#endif

namespace {

constexpr size_t kRgbaStride = 4U;

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
constexpr uint8_t kChannelMax = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
constexpr float kFloatTol = 0.05F;
constexpr size_t kSfntHeaderBytes = 12U;
constexpr size_t kSfntDirRecordBytes = 16U;

void push_be16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void push_be_s16(std::vector<uint8_t>& out, int16_t v) {
    push_be16(out, static_cast<uint16_t>(v));
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void patch_be16(std::vector<uint8_t>& out, size_t off, uint16_t v) {
    out[off] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    out[off + 1U] = static_cast<uint8_t>(v & 0xFFU);
}
#endif

int test_w1f_net_font_perf_smoke() {
    /* RFC 9110/9113, OpenType 1.9 GPOS, 4-phase subpixel glyph & resampling named constants */
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_MAX_CONNS_PER_HOST == 6);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_MAX_TOTAL_CONNS == 32);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_KEEPALIVE_IDLE_MS == 30000);
    GRAVITY_TEST_CHECK(GRAVITY_NET_DEFAULT_HTTP2_MAX_CONCURRENT_STREAMS == 100);
    GRAVITY_TEST_CHECK(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT == 4);
    GRAVITY_TEST_CHECK(GRAVITY_FONT_SUBPIXEL_PHASE_MASK == 3);
    GRAVITY_TEST_CHECK(GRAVITY_OT_GPOS_LOOKUP_CURSIVE == 3);
    GRAVITY_TEST_CHECK(GRAVITY_OT_GPOS_LOOKUP_MARK_TO_BASE == 4);
    GRAVITY_TEST_CHECK(GRAVITY_IMAGE_RESAMPLE_LANCZOS_A == 3);

    /* Zero-initialized ABI slots for Track 1F */
    const GravityPageConfig pcfg = gravity_page_default_config();
    GRAVITY_TEST_CHECK(!pcfg.has_deterministic_random_seed && pcfg.deterministic_random_seed == 0ULL);
    GRAVITY_TEST_CHECK(pcfg.snapshot_dir_utf8 == nullptr);
    GRAVITY_TEST_CHECK(pcfg.max_connections_per_host == 0U);
    GRAVITY_TEST_CHECK(!pcfg.disable_incremental_layout);
    GRAVITY_TEST_CHECK(pcfg.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!pcfg.enable_subpixel_glyphs);

    const GravityShapedGlyph sg{};
    GRAVITY_TEST_CHECK(sg.x_offset_px == 0.0F && sg.y_offset_px == 0.0F && sg.subpixel_phase == 0U);

    const GravityGlyphPort gp{};
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_subpixel == nullptr);

    const GravityRasterizeOptions ropts{};
    GRAVITY_TEST_CHECK(ropts.image_resample_filter == GRAVITY_IMAGE_RESAMPLE_AUTO);
    GRAVITY_TEST_CHECK(!ropts.enable_subpixel_glyphs);

#ifdef GRAVITY_HAVE_NET_CURL
    const GravityNetCurlConfig ncfg = gravity_net_curl_default_config();
    GRAVITY_TEST_CHECK(ncfg.max_connections_per_host == 0U);
    GRAVITY_TEST_CHECK(ncfg.max_total_connections == 0U);
    GRAVITY_TEST_CHECK(ncfg.keepalive_idle_timeout_ms == 0U);
    GRAVITY_TEST_CHECK(!ncfg.disable_connection_pool);
    GRAVITY_TEST_CHECK(!ncfg.enable_http_cache);
    GRAVITY_TEST_CHECK(ncfg.max_http_cache_entries == 0U);
#endif
    return 0;
}

#ifdef GRAVITY_HAVE_NET_CURL

class KeepAliveLoopbackServer {
public:
    static constexpr long kPollUsec = 20000L;
    static constexpr long kClientIdleUsec = 200000L;
    static constexpr int kListenBacklog = 16;
    static constexpr size_t kRecvBufBytes = 4096U;
    static constexpr size_t kMaxConnsPerLoop = 64U;

    KeepAliveLoopbackServer() = default;
    ~KeepAliveLoopbackServer() { stop(); }

    bool start() {
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsa_started_ = true;
#endif
        listen_sock_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_sock_ == kW1fInvalidSock) return false;
        int yes = 1;
        setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&yes), sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(listen_sock_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            return false;
        }
        socklen_t alen = sizeof(addr);
        if (getsockname(listen_sock_, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
            return false;
        }
        port_ = ntohs(addr.sin_port);
        if (listen(listen_sock_, kListenBacklog) != 0) return false;

        running_.store(true);
        worker_ = std::thread([this]() { serve_loop(); });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (listen_sock_ != kW1fInvalidSock) {
            w1f_shutdown_sock(listen_sock_);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        if (listen_sock_ != kW1fInvalidSock) {
            w1f_close_sock(listen_sock_);
            listen_sock_ = kW1fInvalidSock;
        }
#ifdef _WIN32
        if (wsa_started_) {
            WSACleanup();
            wsa_started_ = false;
        }
#endif
    }

    uint16_t port() const noexcept { return port_; }
    uint32_t accept_count() const noexcept { return accepts_.load(); }
    uint32_t nocache_hits() const noexcept { return nocache_hits_.load(); }
    uint32_t fresh_hits() const noexcept { return fresh_hits_.load(); }
    uint32_t etag_hits() const noexcept { return etag_hits_.load(); }
    uint32_t reval_304_hits() const noexcept { return reval_304_hits_.load(); }
    uint32_t heur_hits() const noexcept { return heur_hits_.load(); }
    uint32_t pragma_hits() const noexcept { return pragma_hits_.load(); }
    uint32_t vary_lang_hits() const noexcept { return vary_lang_hits_.load(); }
    uint32_t multi_cc_nostore_hits() const noexcept { return multi_cc_nostore_hits_.load(); }
    uint32_t swr_hits() const noexcept { return swr_hits_.load(); }
    uint32_t vary_star_hits() const noexcept { return vary_star_hits_.load(); }

private:
    static bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
        if (needle.empty() || hay.size() < needle.size()) return false;
        for (size_t i = 0U; i + needle.size() <= hay.size(); ++i) {
            bool ok = true;
            for (size_t j = 0U; j < needle.size(); ++j) {
                char a = hay[i + j];
                char b = needle[j];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
                if (a != b) { ok = false; break; }
            }
            if (ok) return true;
        }
        return false;
    }

    void handle_connection(W1fSock s) {
        std::string buf_acc;
        char chunk[kRecvBufBytes]{};
        for (size_t req_i = 0U; req_i < kMaxConnsPerLoop && running_.load(); ++req_i) {
            size_t hdr_end = buf_acc.find("\r\n\r\n");
            while (hdr_end == std::string::npos && running_.load()) {
                fd_set rfds{};
                FD_ZERO(&rfds);
                FD_SET(s, &rfds);
                timeval tv{};
                tv.tv_usec = kClientIdleUsec;
                const int rdy = select(static_cast<int>(s) + 1, &rfds, nullptr, nullptr, &tv);
                if (rdy <= 0) return;
                const int n = recv(s, chunk, sizeof(chunk), 0);
                if (n <= 0) return;
                buf_acc.append(chunk, static_cast<size_t>(n));
                hdr_end = buf_acc.find("\r\n\r\n");
            }
            if (hdr_end == std::string::npos) return;

            size_t content_len = 0U;
            const std::string_view hdr_view(buf_acc.data(), hdr_end);
            constexpr std::string_view kClKey = "content-length:";
            for (size_t p = 0U; p < hdr_view.size(); ) {
                const size_t eol = hdr_view.find("\r\n", p);
                const std::string_view line =
                    hdr_view.substr(p, eol == std::string_view::npos ? (hdr_view.size() - p) : (eol - p));
                if (line.size() >= kClKey.size() && contains_ci(line.substr(0U, kClKey.size()), kClKey)) {
                    size_t v = kClKey.size();
                    while (v < line.size() && line[v] == ' ') ++v;
                    while (v < line.size() && line[v] >= '0' && line[v] <= '9') {
                        content_len = content_len * 10U + static_cast<size_t>(line[v] - '0');
                        ++v;
                    }
                }
                if (eol == std::string_view::npos) break;
                p = eol + 2U;
            }
            const size_t total_req = hdr_end + 4U + content_len;
            while (buf_acc.size() < total_req && running_.load()) {
                const int n = recv(s, chunk, sizeof(chunk), 0);
                if (n <= 0) return;
                buf_acc.append(chunk, static_cast<size_t>(n));
            }
            const std::string req_str = buf_acc.substr(0U, total_req);
            buf_acc.erase(0U, total_req);

            const std::string_view req(req_str);
            const bool want_close = contains_ci(req.substr(0U, hdr_end), "connection: close");
            const std::string conn_hdr = want_close ? "Connection: close\r\n" : "Connection: keep-alive\r\n";

            std::string resp;
            if (req.starts_with("GET /nocache ")) {
                nocache_hits_.fetch_add(1U);
                const std::string body = "nocache-ok";
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Cache-Control: no-store\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /fresh ")) {
                const uint32_t hit = fresh_hits_.fetch_add(1U) + 1U;
                const std::string body = "fresh-v" + std::to_string(hit);
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Cache-Control: public, max-age=60\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("POST /fresh ")) {
                const std::string body = "invalidated";
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /etag ")) {
                etag_hits_.fetch_add(1U);
                if (contains_ci(req.substr(0U, hdr_end), "if-none-match: \"w1f-v1\"")) {
                    reval_304_hits_.fetch_add(1U);
                    resp = "HTTP/1.1 304 Not Modified\r\n"
                           "ETag: \"w1f-v1\"\r\n"
                           "Cache-Control: no-cache\r\n"
                           "X-Rev: 2\r\n" +
                           conn_hdr +
                           "Content-Length: 0\r\n\r\n";
                } else {
                    const std::string body = "etag-payload";
                    resp = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain\r\n"
                           "ETag: \"w1f-v1\"\r\n"
                           "Cache-Control: no-cache\r\n"
                           "X-Rev: 1\r\n" +
                           conn_hdr +
                           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                }
            } else if (req.starts_with("GET /heur ")) {
                heur_hits_.fetch_add(1U);
                const std::string body = "heur-ok";
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/css\r\n"
                       "Date: Wed, 30 Dec 2026 12:00:00 GMT\r\n"
                       "Last-Modified: Mon, 21 Sep 2026 12:00:00 GMT\r\n"
                       "Age: 10\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /pragma ")) {
                pragma_hits_.fetch_add(1U);
                const std::string body = "pragma-ok";
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/css\r\n"
                       "Date: Wed, 30 Dec 2026 12:00:00 GMT\r\n"
                       "Last-Modified: Mon, 21 Sep 2026 12:00:00 GMT\r\n"
                       "Pragma: no-cache\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /vary-lang ")) {
                const uint32_t hit = vary_lang_hits_.fetch_add(1U) + 1U;
                std::string lang = "none";
                const std::string_view hdrs_only = req.substr(0U, hdr_end);
                constexpr std::string_view kAlKey = "accept-language:";
                for (size_t p = 0U; p < hdrs_only.size();) {
                    const size_t eol = hdrs_only.find("\r\n", p);
                    const std::string_view line = hdrs_only.substr(
                        p, eol == std::string_view::npos ? (hdrs_only.size() - p) : (eol - p));
                    if (line.size() >= kAlKey.size() && contains_ci(line.substr(0U, kAlKey.size()), kAlKey)) {
                        size_t v = kAlKey.size();
                        while (v < line.size() && (line[v] == ' ' || line[v] == '\t')) ++v;
                        lang.assign(line.data() + v, line.size() - v);
                        break;
                    }
                    if (eol == std::string_view::npos) break;
                    p = eol + 2U;
                }
                const std::string body = "vlang=" + lang + "#" + std::to_string(hit);
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Cache-Control: max-age=60\r\n"
                       "Vary: Accept-Language\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /multi-cc-nostore ")) {
                const uint32_t hit = multi_cc_nostore_hits_.fetch_add(1U) + 1U;
                const std::string body = "nostore-v" + std::to_string(hit);
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Cache-Control: max-age=120\r\n"
                       "Cache-Control: no-store\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else if (req.starts_with("GET /swr ")) {
                const uint32_t hit = swr_hits_.fetch_add(1U) + 1U;
                if (contains_ci(req.substr(0U, hdr_end), "if-none-match: \"swr-live\"")) {
                    resp = "HTTP/1.1 304 Not Modified\r\n"
                           "ETag: \"swr-live\"\r\n"
                           "Cache-Control: max-age=0, stale-while-revalidate=30\r\n"
                           "X-Rev: reval\r\n" +
                           conn_hdr +
                           "Content-Length: 0\r\n\r\n";
                } else {
                    const std::string body = "swr-live-v" + std::to_string(hit);
                    resp = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain\r\n"
                           "ETag: \"swr-live\"\r\n"
                           "Cache-Control: max-age=0, stale-while-revalidate=30\r\n"
                           "X-Rev: init\r\n" +
                           conn_hdr +
                           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                }
            } else if (req.starts_with("GET /vary-star ")) {
                const uint32_t hit = vary_star_hits_.fetch_add(1U) + 1U;
                const std::string body = "star-v" + std::to_string(hit);
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Type: text/plain\r\n"
                       "Cache-Control: max-age=60\r\n"
                       "Vary: *\r\n" +
                       conn_hdr +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            } else {
                resp = "HTTP/1.1 404 Not Found\r\n" + conn_hdr + "Content-Length: 0\r\n\r\n";
            }

            size_t sent = 0U;
            while (sent < resp.size()) {
                const int n = send(s, resp.data() + sent, static_cast<int>(resp.size() - sent), 0);
                if (n <= 0) return;
                sent += static_cast<size_t>(n);
            }
            if (want_close) return;
        }
    }

    void serve_loop() {
        while (running_.load()) {
            fd_set rfds{};
            FD_ZERO(&rfds);
            FD_SET(listen_sock_, &rfds);
            timeval tv{};
            tv.tv_usec = kPollUsec;
            const int ready = select(static_cast<int>(listen_sock_) + 1, &rfds, nullptr, nullptr, &tv);
            if (!running_.load()) break;
            if (ready <= 0) continue;

            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            const W1fSock s = accept(listen_sock_, reinterpret_cast<sockaddr*>(&cli), &clen);
            if (s == kW1fInvalidSock) break;
            accepts_.fetch_add(1U);
            handle_connection(s);
            w1f_close_sock(s);
        }
    }

    W1fSock listen_sock_ = kW1fInvalidSock;
    uint16_t port_ = 0U;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> accepts_{0U};
    std::atomic<uint32_t> nocache_hits_{0U};
    std::atomic<uint32_t> fresh_hits_{0U};
    std::atomic<uint32_t> etag_hits_{0U};
    std::atomic<uint32_t> reval_304_hits_{0U};
    std::atomic<uint32_t> heur_hits_{0U};
    std::atomic<uint32_t> pragma_hits_{0U};
    std::atomic<uint32_t> vary_lang_hits_{0U};
    std::atomic<uint32_t> multi_cc_nostore_hits_{0U};
    std::atomic<uint32_t> swr_hits_{0U};
    std::atomic<uint32_t> vary_star_hits_{0U};
    std::thread worker_;
#ifdef _WIN32
    bool wsa_started_ = false;
#endif
};

int test_w1f_loopback_keepalive_pool_and_http_cache() {
    KeepAliveLoopbackServer srv;
    GRAVITY_TEST_CHECK(srv.start());
    const std::string base = "http://127.0.0.1:" + std::to_string(srv.port());

    auto do_fetch = [](const GravityTransportPort& port,
                       GravityHttpMethod method,
                       const std::string& url,
                       uint16_t& out_status,
                       std::string& out_body,
                       std::string* out_rev_hdr = nullptr) -> bool {
        GravityHttpRequest* req = nullptr;
        if (gravity_net_request_create(method, url.data(), url.size(), nullptr, &req) != GRAVITY_OK) {
            return false;
        }
        GravityHttpResponse* resp = nullptr;
        const GravityStatus st = gravity_net_fetch(req, &port, nullptr, &resp);
        gravity_net_request_destroy(req);
        if (st != GRAVITY_OK || resp == nullptr) return false;
        out_status = gravity_net_response_status(resp);
        size_t blen = 0U;
        const uint8_t* bptr = gravity_net_response_body(resp, &blen);
        out_body.assign(bptr != nullptr ? reinterpret_cast<const char*>(bptr) : "", blen);
        if (out_rev_hdr != nullptr) {
            GravityStrSpan rev{};
            if (gravity_net_response_get_header(resp, "X-Rev", 5U, &rev) && rev.data != nullptr) {
                out_rev_hdr->assign(rev.data, rev.length);
            } else {
                out_rev_hdr->clear();
            }
        }
        gravity_net_response_destroy(resp);
        return true;
    };

    /* 1. Pooled transport reuses persistent keep-alive TCP connections across sequential requests. */
    constexpr uint32_t kPooledReqCount = 5U;
    constexpr uint32_t kMaxPooledAccepts = 2U;
    {
        GravityNetCurlConfig cfg = gravity_net_curl_default_config();
        cfg.disable_connection_pool = false;
        cfg.enable_http_cache = true;
        cfg.max_connections_per_host = static_cast<uint32_t>(GRAVITY_NET_DEFAULT_MAX_CONNS_PER_HOST);
        cfg.max_total_connections = static_cast<uint32_t>(GRAVITY_NET_DEFAULT_MAX_TOTAL_CONNS);
        cfg.keepalive_idle_timeout_ms = static_cast<uint32_t>(GRAVITY_NET_DEFAULT_KEEPALIVE_IDLE_MS);
        gravity::CurlTransport pooled(&cfg);
        GRAVITY_TEST_CHECK(pooled.valid());
        const GravityTransportPort port = pooled.port();

        for (uint32_t i = 0U; i < kPooledReqCount; ++i) {
            uint16_t status = 0U;
            std::string body;
            GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/nocache", status, body));
            GRAVITY_TEST_CHECK(status == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
            GRAVITY_TEST_CHECK(body == "nocache-ok");
        }
        GRAVITY_TEST_CHECK(srv.nocache_hits() == kPooledReqCount);
        GRAVITY_TEST_CHECK(srv.accept_count() <= kMaxPooledAccepts);

        /* 2. RFC 9111 fresh Cache-Control: max-age=60 hit serves from in-memory cache with 0 wire hits. */
        uint16_t st1 = 0U, st2 = 0U;
        std::string b1, b2;
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/fresh", st1, b1));
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/fresh", st2, b2));
        GRAVITY_TEST_CHECK(st1 == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        GRAVITY_TEST_CHECK(st2 == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        GRAVITY_TEST_CHECK(b1 == "fresh-v1" && b2 == "fresh-v1");
        GRAVITY_TEST_CHECK(srv.fresh_hits() == 1U);

        /* 3. RFC 9111 §4.4 unsafe POST invalidates cached GET representation. */
        uint16_t st_post = 0U, st3 = 0U;
        std::string b_post, b3;
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_POST, base + "/fresh", st_post, b_post));
        GRAVITY_TEST_CHECK(st_post == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/fresh", st3, b3));
        GRAVITY_TEST_CHECK(b3 == "fresh-v2");
        GRAVITY_TEST_CHECK(srv.fresh_hits() == 2U);

        /* 4. RFC 9111 ETag / If-None-Match -> 304 Not Modified revalidation + header merge. */
        uint16_t et1 = 0U, et2 = 0U;
        std::string eb1, eb2, rev1, rev2;
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/etag", et1, eb1, &rev1));
        GRAVITY_TEST_CHECK(et1 == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        GRAVITY_TEST_CHECK(eb1 == "etag-payload" && rev1 == "1");
        GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/etag", et2, eb2, &rev2));
        GRAVITY_TEST_CHECK(et2 == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        GRAVITY_TEST_CHECK(eb2 == "etag-payload" && rev2 == "2");
        GRAVITY_TEST_CHECK(srv.etag_hits() == 2U);
        GRAVITY_TEST_CHECK(srv.reval_304_hits() == 1U);
    }

    /* 5. Disabling the connection pool opens a fresh TCP connection per request. */
    constexpr uint32_t kNoPoolReqCount = 4U;
    const uint32_t accepts_before = srv.accept_count();
    {
        GravityNetCurlConfig cfg = gravity_net_curl_default_config();
        cfg.disable_connection_pool = true;
        cfg.enable_http_cache = false;
        gravity::CurlTransport unpooled(&cfg);
        GRAVITY_TEST_CHECK(unpooled.valid());
        const GravityTransportPort port = unpooled.port();
        for (uint32_t i = 0U; i < kNoPoolReqCount; ++i) {
            uint16_t status = 0U;
            std::string body;
            GRAVITY_TEST_CHECK(do_fetch(port, GRAVITY_HTTP_GET, base + "/nocache", status, body));
            GRAVITY_TEST_CHECK(status == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
        }
    }
    GRAVITY_TEST_CHECK(srv.accept_count() >= accepts_before + kNoPoolReqCount);
    srv.stop();
    return 0;
}

#endif /* GRAVITY_HAVE_NET_CURL */

int test_w1f_hpack_dynamic_table_and_lru_cache() {
    /* 1. RFC 7541 §2.3.2 HPACK Dynamic Table incremental indexing & repeated custom header compression */
    const std::array<GravityHttpHeaderView, 6U> hdrs = {{
        {GravityStrSpan{":method", 7U}, GravityStrSpan{"GET", 3U}},
        {GravityStrSpan{":scheme", 7U}, GravityStrSpan{"https", 5U}},
        {GravityStrSpan{"x-gravity-trace", 15U}, GravityStrSpan{"trace-0123456789abcdef", 22U}},
        {GravityStrSpan{"x-gravity-trace", 15U}, GravityStrSpan{"trace-0123456789abcdef", 22U}},
        {GravityStrSpan{"authorization", 13U}, GravityStrSpan{"Bearer secret-token", 19U}},
        {GravityStrSpan{"x-custom-mode", 13U}, GravityStrSpan{"incremental", 11U}},
    }};
    GravityOwnedBuffer hpack{};
    GRAVITY_TEST_CHECK(
        gravity_net_h2_encode_headers(hdrs.data(), hdrs.size(), nullptr, &hpack) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(hpack.data != nullptr && hpack.length > 0U);

    /* Repeating the 37-byte custom header must compress via dynamic table index (1 byte >= 0x80),
       so total encoded block stays well below naive unindexed size (~125+ bytes). */
    constexpr size_t kMaxCompressedHpackBytes = 105U;
    GRAVITY_TEST_CHECK(hpack.length < kMaxCompressedHpackBytes);

    /* Prepend an RFC 7541 §4.2 dynamic table size update (0x20 | 31 -> 31 + next varint -> 4096)
       before the encoded block and verify lossless decoding. */
    std::vector<uint8_t> with_size_update;
    with_size_update.push_back(0x3FU); /* 0x20 prefix + 5-bit max (31) */
    with_size_update.push_back(0xE1U); /* 4096 - 31 = 4065 -> 4065 & 0x7F = 0x61 | 0x80 = 0xE1 */
    with_size_update.push_back(0x1FU); /* 4065 >> 7 = 31 */
    with_size_update.insert(with_size_update.end(), hpack.data, hpack.data + hpack.length);

    GravityHttpHeaderView* dec_hdrs = nullptr;
    size_t dec_cnt = 0U;
    GravityOwnedBuffer arena{};
    GRAVITY_TEST_CHECK(gravity_net_h2_decode_headers(
        with_size_update.data(), with_size_update.size(), nullptr, &dec_hdrs, &dec_cnt, &arena) ==
        GRAVITY_OK);
    GRAVITY_TEST_CHECK(dec_cnt == hdrs.size());
    for (size_t i = 0U; i < hdrs.size(); ++i) {
        const std::string_view en(hdrs[i].name.data, hdrs[i].name.length);
        const std::string_view ev(hdrs[i].value.data, hdrs[i].value.length);
        const std::string_view dn(dec_hdrs[i].name.data, dec_hdrs[i].name.length);
        const std::string_view dv(dec_hdrs[i].value.data, dec_hdrs[i].value.length);
        GRAVITY_TEST_CHECK(en == dn && ev == dv);
    }
    gravity_free_aligned(gravity_default_allocator(), dec_hdrs,
                         dec_cnt * sizeof(GravityHttpHeaderView), alignof(GravityHttpHeaderView));
    gravity_owned_buffer_free(&arena);
    gravity_owned_buffer_free(&hpack);

    /* 2. O(1) LRU eviction on GravityHttpCache: touching oldest entry keeps it alive on overflow,
          while evicting the true least-recently-used entry (item-1). */
    GravityHttpCache* cache = gravity_net_http_cache_create(nullptr);
    GRAVITY_TEST_CHECK(cache != nullptr);
    constexpr size_t kCacheCap = static_cast<size_t>(GRAVITY_NET_MAX_CACHE_ENTRIES);
    struct CountingLruTransport {
        uint32_t total_fetches = 0U;
        uint32_t item0_fetches = 0U;
        uint32_t item1_fetches = 0U;
    } lru_ctx{};
    GravityTransportPort count_port{};
    count_port.user_ctx = &lru_ctx;
    count_port.execute = [](const GravityTransportRequest* req,
                            GravityTransportResponse* out_resp,
                            void* uctx) -> GravityStatus {
        auto* st = static_cast<CountingLruTransport*>(uctx);
        if (st == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
            return GRAVITY_ERR_INVALID_ARG;
        }
        const GravityStrSpan sp = gravity_url_href(req->url);
        const std::string_view href(sp.data != nullptr ? sp.data : "", sp.length);
        ++st->total_fetches;
        if (href == "https://lru.test/item-0") ++st->item0_fetches;
        if (href == "https://lru.test/item-1") ++st->item1_fetches;
        static GravityHttpHeaderView kHdr = {
            GravityStrSpan{"Cache-Control", 13U}, GravityStrSpan{"max-age=600", 11U}};
        static uint8_t kBody[] = {'o', 'k'};
        std::memset(out_resp, 0, sizeof(*out_resp));
        out_resp->status_code = static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK);
        out_resp->headers = &kHdr;
        out_resp->header_count = 1U;
        out_resp->body = kBody;
        out_resp->body_len = sizeof(kBody);
        return GRAVITY_OK;
    };
    auto fetch_cached = [&](const std::string& url) -> bool {
        GravityHttpRequest* req = nullptr;
        if (gravity_net_request_create(GRAVITY_HTTP_GET, url.data(), url.size(), nullptr, &req) !=
            GRAVITY_OK) {
            return false;
        }
        gravity_net_request_set_session(
            req, nullptr, cache, GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, 3U);
        GravityHttpResponse* resp = nullptr;
        const GravityStatus st = gravity_net_fetch(req, &count_port, nullptr, &resp);
        gravity_net_response_destroy(resp);
        gravity_net_request_destroy(req);
        return st == GRAVITY_OK;
    };
    for (size_t i = 0U; i < kCacheCap; ++i) {
        GRAVITY_TEST_CHECK(fetch_cached("https://lru.test/item-" + std::to_string(i)));
    }
    GRAVITY_TEST_CHECK(gravity_net_http_cache_count(cache) == kCacheCap);
    GRAVITY_TEST_CHECK(lru_ctx.item0_fetches == 1U && lru_ctx.item1_fetches == 1U);
    /* Refresh item-0 (oldest -> MRU) so item-1 becomes LRU, then overflow with item-kCacheCap. */
    GRAVITY_TEST_CHECK(fetch_cached("https://lru.test/item-0"));
    GRAVITY_TEST_CHECK(lru_ctx.item0_fetches == 1U); /* cache hit */
    GRAVITY_TEST_CHECK(fetch_cached("https://lru.test/item-" + std::to_string(kCacheCap)));
    GRAVITY_TEST_CHECK(gravity_net_http_cache_count(cache) == kCacheCap);
    /* Verify item-0 is still cached (0 wire fetches) while item-1 was evicted (wire fetch increments). */
    GRAVITY_TEST_CHECK(fetch_cached("https://lru.test/item-0"));
    GRAVITY_TEST_CHECK(lru_ctx.item0_fetches == 1U);
    GRAVITY_TEST_CHECK(fetch_cached("https://lru.test/item-1"));
    GRAVITY_TEST_CHECK(lru_ctx.item1_fetches == 2U);
    gravity_net_http_cache_destroy(cache);
    return 0;
}

#ifdef GRAVITY_HAVE_BUILTIN_CODECS

/* Build a minimal synthetic SFNT TTF with 3 mapped glyphs:
   - GID 1: 'A' (U+0041), advance = 600, filled box [100..500, 0..700]
   - GID 2: 'B' (U+0042), advance = 600, filled box [100..500, 0..700]
   - GID 3: U+0301 (COMBINING ACUTE ACCENT), advance = 0, filled box [100..300, 500..700]
   Includes OpenType 1.9 GPOS table with:
   - Lookup 0 ('mark', LookupType 4 MarkToBase Format 1): base GID 1 (300, 750) <- mark GID 3 (100, 600)
   - Lookup 1 ('curs', LookupType 3 Cursive Format 1): GID 1 exit (500, 120) -> GID 2 entry (50, 20) */
std::vector<uint8_t> build_synthetic_gpos_and_subpixel_ttf(uint16_t upem,
                                                           int16_t ascent,
                                                           int16_t descent,
                                                           bool include_gpos) {
    constexpr uint16_t kNumGlyphs = 4U;
    constexpr uint16_t kAdvBase = 600U;
    constexpr uint16_t kAdvNotdef = 500U;
    constexpr uint16_t kCpA = 0x0041U;
    constexpr uint16_t kCpB = 0x0042U;
    constexpr uint16_t kCpAcute = 0x0301U;
    constexpr uint16_t kSentinel = 0xFFFFU;

    std::vector<uint8_t> head(54U, 0U);
    head[18] = static_cast<uint8_t>((upem >> 8U) & 0xFFU);
    head[19] = static_cast<uint8_t>(upem & 0xFFU);

    std::vector<uint8_t> maxp(6U, 0U);
    maxp[1] = 1U;
    maxp[5] = static_cast<uint8_t>(kNumGlyphs);

    std::vector<uint8_t> hhea(36U, 0U);
    hhea[1] = 1U;
    patch_be16(hhea, 4U, static_cast<uint16_t>(ascent));
    patch_be16(hhea, 6U, static_cast<uint16_t>(descent));
    hhea[35] = static_cast<uint8_t>(kNumGlyphs);

    std::vector<uint8_t> hmtx;
    push_be16(hmtx, kAdvNotdef); push_be_s16(hmtx, 0);
    push_be16(hmtx, kAdvBase);   push_be_s16(hmtx, 100);
    push_be16(hmtx, kAdvBase);   push_be_s16(hmtx, 100);
    push_be16(hmtx, 0U);         push_be_s16(hmtx, 100);

    /* cmap format 4 with 3 segments: [0x0041..0x0042] -> GID 1..2, [0x0301..0x0301] -> GID 3, 0xFFFF */
    std::vector<uint8_t> cmap;
    push_be16(cmap, 0U); push_be16(cmap, 1U);
    push_be16(cmap, 0U); push_be16(cmap, 3U);
    push_be32(cmap, 12U);
    constexpr uint16_t kSegCount = 3U;
    constexpr uint16_t kFmt4Len = 16U + kSegCount * 8U;
    push_be16(cmap, 4U);
    push_be16(cmap, kFmt4Len);
    push_be16(cmap, 0U);
    push_be16(cmap, static_cast<uint16_t>(kSegCount * 2U));
    push_be16(cmap, 4U); push_be16(cmap, 1U); push_be16(cmap, 2U);
    push_be16(cmap, kCpB); push_be16(cmap, kCpAcute); push_be16(cmap, kSentinel);
    push_be16(cmap, 0U);
    push_be16(cmap, kCpA); push_be16(cmap, kCpAcute); push_be16(cmap, kSentinel);
    push_be_s16(cmap, static_cast<int16_t>(1 - static_cast<int>(kCpA)));
    push_be_s16(cmap, static_cast<int16_t>(3 - static_cast<int>(kCpAcute)));
    push_be_s16(cmap, 1);
    push_be16(cmap, 0U); push_be16(cmap, 0U); push_be16(cmap, 0U);

    auto make_rect_glyph = [](int16_t x0, int16_t y0, int16_t x1, int16_t y1) -> std::vector<uint8_t> {
        std::vector<uint8_t> g;
        push_be_s16(g, 1);
        push_be_s16(g, x0); push_be_s16(g, y0); push_be_s16(g, x1); push_be_s16(g, y1);
        push_be16(g, 3U);
        push_be16(g, 0U);
        for (int p = 0; p < 4; ++p) g.push_back(0x01U);
        const int16_t w = static_cast<int16_t>(x1 - x0);
        const int16_t h = static_cast<int16_t>(y1 - y0);
        push_be_s16(g, x0); push_be_s16(g, 0); push_be_s16(g, w); push_be_s16(g, 0);
        push_be_s16(g, y0); push_be_s16(g, h); push_be_s16(g, 0); push_be_s16(g, static_cast<int16_t>(-h));
        if ((g.size() & 1U) != 0U) g.push_back(0U);
        return g;
    };

    const std::vector<uint8_t> g1 = make_rect_glyph(100, 0, 500, 700);
    const std::vector<uint8_t> g2 = make_rect_glyph(100, 0, 500, 700);
    const std::vector<uint8_t> g3 = make_rect_glyph(100, 500, 300, 700);

    std::vector<uint8_t> glyf;
    std::vector<uint8_t> loca;
    push_be16(loca, 0U);
    push_be16(loca, 0U);
    glyf.insert(glyf.end(), g1.begin(), g1.end());
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));
    glyf.insert(glyf.end(), g2.begin(), g2.end());
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));
    glyf.insert(glyf.end(), g3.begin(), g3.end());
    push_be16(loca, static_cast<uint16_t>(glyf.size() / 2U));

    struct Tbl {
        const char* tag;
        std::vector<uint8_t> data;
    };
    std::vector<Tbl> tbls = {
        {"cmap", cmap}, {"glyf", glyf}, {"head", head}, {"hhea", hhea},
        {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}};

    if (include_gpos) {
        /* Build OpenType 1.9 GPOS with 'mark' (Lookup 0: MarkToBase Fmt 1) and 'curs' (Lookup 1: Cursive Fmt 1). */
        /* Subtable 0: MarkToBase Format 1
           base GID 1 anchor=(300, 750), mark GID 3 class=0 anchor=(100, 600) */
        std::vector<uint8_t> st_mark;
        push_be16(st_mark, 1U);  /* format 1 */
        push_be16(st_mark, 12U); /* markCoverageOffset */
        push_be16(st_mark, 18U); /* baseCoverageOffset */
        push_be16(st_mark, 1U);  /* markClassCount = 1 */
        push_be16(st_mark, 24U); /* markArrayOffset */
        push_be16(st_mark, 36U); /* baseArrayOffset */
        /* @12 markCoverage Fmt 1: count=1, gid=3 (6 bytes) */
        push_be16(st_mark, 1U); push_be16(st_mark, 1U); push_be16(st_mark, 3U);
        /* @18 baseCoverage Fmt 1: count=1, gid=1 (6 bytes) */
        push_be16(st_mark, 1U); push_be16(st_mark, 1U); push_be16(st_mark, 1U);
        /* @24 markArray (12 bytes): count=1, [class=0, anchorRel=6], Anchor Fmt1(100, 600) */
        push_be16(st_mark, 1U); push_be16(st_mark, 0U); push_be16(st_mark, 6U);
        push_be16(st_mark, 1U); push_be_s16(st_mark, 100); push_be_s16(st_mark, 600);
        /* @36 baseArray (10 bytes): count=1, [anchorRel=4], Anchor Fmt1(300, 750) */
        push_be16(st_mark, 1U); push_be16(st_mark, 4U);
        push_be16(st_mark, 1U); push_be_s16(st_mark, 300); push_be_s16(st_mark, 750);

        /* Subtable 1: CursivePos Format 1
           Coverage: [GID 1, GID 2]
           GID 1: entry=0, exit=(500, 120)
           GID 2: entry=(50, 20), exit=0 */
        std::vector<uint8_t> st_curs;
        push_be16(st_curs, 1U);  /* format 1 */
        push_be16(st_curs, 14U); /* coverageOffset */
        push_be16(st_curs, 2U);  /* entryExitCount = 2 */
        /* EntryExitRecord[0] for GID 1: entry=0, exit=22 */
        push_be16(st_curs, 0U); push_be16(st_curs, 22U);
        /* EntryExitRecord[1] for GID 2: entry=28, exit=0 */
        push_be16(st_curs, 28U); push_be16(st_curs, 0U);
        /* @14 coverage Fmt 1: count=2, gid=1, gid=2 (8 bytes) */
        push_be16(st_curs, 1U); push_be16(st_curs, 2U); push_be16(st_curs, 1U); push_be16(st_curs, 2U);
        /* @22 Anchor Fmt 1: exit (500, 120) (6 bytes) */
        push_be16(st_curs, 1U); push_be_s16(st_curs, 500); push_be_s16(st_curs, 120);
        /* @28 Anchor Fmt 1: entry (50, 20) (6 bytes) */
        push_be16(st_curs, 1U); push_be_s16(st_curs, 50); push_be_s16(st_curs, 20);

        /* Assemble GPOS table:
           Header (10 bytes): major=1, minor=0, scriptList=10, featureList=12, lookupList=38 */
        std::vector<uint8_t> gpos;
        push_be16(gpos, 1U); push_be16(gpos, 0U);
        push_be16(gpos, 10U); /* scriptListOffset */
        push_be16(gpos, 12U); /* featureListOffset */
        push_be16(gpos, 38U); /* lookupListOffset */
        /* @10 ScriptList (2 bytes): count=0 */
        push_be16(gpos, 0U);
        /* @12 FeatureList (26 bytes): count=2
           Rec 0: 'curs' -> offset 14 (at 26)
           Rec 1: 'mark' -> offset 20 (at 32)
           FeatTable 'curs' @26 (6 bytes): params=0, lookupCount=1, lookupIdx=1
           FeatTable 'mark' @32 (6 bytes): params=0, lookupCount=1, lookupIdx=0 */
        push_be16(gpos, 2U);
        gpos.insert(gpos.end(), {'c', 'u', 'r', 's'}); push_be16(gpos, 14U);
        gpos.insert(gpos.end(), {'m', 'a', 'r', 'k'}); push_be16(gpos, 20U);
        push_be16(gpos, 0U); push_be16(gpos, 1U); push_be16(gpos, 1U);
        push_be16(gpos, 0U); push_be16(gpos, 1U); push_be16(gpos, 0U);
        /* @38 LookupList: count=2, off[0]=6 (rel to 38 -> @44), off[1]=6 + 8 + st_mark.size() */
        const uint16_t lk0_rel = 6U;
        const uint16_t lk1_rel = static_cast<uint16_t>(lk0_rel + 8U + st_mark.size());
        push_be16(gpos, 2U);
        push_be16(gpos, lk0_rel);
        push_be16(gpos, lk1_rel);
        /* Lookup 0: MarkToBase (type=4, flag=0, subCount=1, subOff=8) + st_mark */
        push_be16(gpos, static_cast<uint16_t>(GRAVITY_OT_GPOS_LOOKUP_MARK_TO_BASE));
        push_be16(gpos, 0U); push_be16(gpos, 1U); push_be16(gpos, 8U);
        gpos.insert(gpos.end(), st_mark.begin(), st_mark.end());
        /* Lookup 1: Cursive (type=3, flag=0, subCount=1, subOff=8) + st_curs */
        push_be16(gpos, static_cast<uint16_t>(GRAVITY_OT_GPOS_LOOKUP_CURSIVE));
        push_be16(gpos, 0U); push_be16(gpos, 1U); push_be16(gpos, 8U);
        gpos.insert(gpos.end(), st_curs.begin(), st_curs.end());

        tbls.insert(tbls.begin(), Tbl{"GPOS", std::move(gpos)});
    }

    const size_t dir_end = kSfntHeaderBytes + tbls.size() * kSfntDirRecordBytes;
    std::vector<uint8_t> out(dir_end, 0U);
    out[1] = 1U;
    out[5] = static_cast<uint8_t>(tbls.size());

    size_t cur_off = dir_end;
    for (size_t i = 0U; i < tbls.size(); ++i) {
        const size_t rec = kSfntHeaderBytes + i * kSfntDirRecordBytes;
        std::memcpy(out.data() + rec, tbls[i].tag, 4U);
        const uint32_t off = static_cast<uint32_t>(cur_off);
        const uint32_t len = static_cast<uint32_t>(tbls[i].data.size());
        out[rec + 8U] = static_cast<uint8_t>((off >> 24U) & 0xFFU);
        out[rec + 9U] = static_cast<uint8_t>((off >> 16U) & 0xFFU);
        out[rec + 10U] = static_cast<uint8_t>((off >> 8U) & 0xFFU);
        out[rec + 11U] = static_cast<uint8_t>(off & 0xFFU);
        out[rec + 12U] = static_cast<uint8_t>((len >> 24U) & 0xFFU);
        out[rec + 13U] = static_cast<uint8_t>((len >> 16U) & 0xFFU);
        out[rec + 14U] = static_cast<uint8_t>((len >> 8U) & 0xFFU);
        out[rec + 15U] = static_cast<uint8_t>(len & 0xFFU);
        out.insert(out.end(), tbls[i].data.begin(), tbls[i].data.end());
        while ((out.size() & 3U) != 0U) out.push_back(0U);
        cur_off = out.size();
    }
    return out;
}

int test_w1f_gpos_mark_to_base_and_cursive_shaping() {
    constexpr uint16_t kUpem = 1000U;
    constexpr int16_t kAhemAscent = 800;
    constexpr int16_t kAhemDescent = -200;
    constexpr float kFontPx = 20.0F;
    const std::vector<uint8_t> ttf =
        build_synthetic_gpos_and_subpixel_ttf(kUpem, kAhemAscent, kAhemDescent, true);

    gravity::BuiltinCodecs codecs;
    GRAVITY_TEST_CHECK(codecs.valid());
    GRAVITY_TEST_CHECK(
        gravity_codecs_load_font(codecs.handle(), ttf.data(), ttf.size()) == GRAVITY_OK);
    const GravityGlyphPort gp = codecs.glyph_port();
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_family != nullptr);

    /* 1. Mark-to-Base (LookupType 4): "A" + U+0301 -> dx_u = 300 - 100 = +200, dy_u = 750 - 600 = +150
       At 20px / 1000 upem: scale = 0.02, base adv = 12.0px
       x_offset_px = 200*0.02 - 12.0 = -8.0px, y_offset_px = 150*0.02 = +3.0px. */
    const std::string mark_run = "A\xCC\x81";
    const GravityShapedGlyph* glyphs = nullptr;
    size_t count = 0U;
    void* tok = nullptr;
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_family(
        mark_run.data(), mark_run.size(), kFontPx,
        static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
        static_cast<uint8_t>(GRAVITY_DIRECTION_LTR), nullptr, 0U, false,
        &glyphs, &count, &tok, gp.user_ctx));
    GRAVITY_TEST_CHECK(count == 2U && glyphs != nullptr);
    GRAVITY_TEST_CHECK(!glyphs[0].is_mark && glyphs[1].is_mark);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].advance_px) < kFloatTol);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].x_offset_px - (-8.0F)) < kFloatTol);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].y_offset_px - 3.0F) < kFloatTol);
    gp.free_shaped_run(tok, gp.user_ctx);

    /* 2. Cursive (LookupType 3): "AB" -> exit(500,120) -> entry(50,20)
       At scale = 0.02: ex=10px, ey=2.4px, nx=1px, ny=0.4px ->
       A.advance_px = 10.0px, B.x_offset_px = -1.0px, B.y_offset_px = +2.0px, B.advance_px = 11.0px. */
    const std::string curs_run = "AB";
    glyphs = nullptr;
    count = 0U;
    tok = nullptr;
    GRAVITY_TEST_CHECK(gp.rasterize_shaped_run_family(
        curs_run.data(), curs_run.size(), kFontPx,
        static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
        static_cast<uint8_t>(GRAVITY_DIRECTION_LTR), nullptr, 0U, false,
        &glyphs, &count, &tok, gp.user_ctx));
    GRAVITY_TEST_CHECK(count == 2U && glyphs != nullptr);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[0].advance_px - 10.0F) < kFloatTol);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].x_offset_px - (-1.0F)) < kFloatTol);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].y_offset_px - 2.0F) < kFloatTol);
    GRAVITY_TEST_CHECK(std::fabs(glyphs[1].advance_px - 11.0F) < kFloatTol);
    gp.free_shaped_run(tok, gp.user_ctx);
    return 0;
}

int test_w1f_subpixel_4phase_glyph_cache_and_baseline() {
    constexpr uint16_t kUpem = 1000U;
    constexpr int16_t kAhemAscent = 800;
    constexpr int16_t kAhemDescent = -200;
    constexpr float kFontPx = 16.0F;
    const std::vector<uint8_t> ttf_ahem =
        build_synthetic_gpos_and_subpixel_ttf(kUpem, kAhemAscent, kAhemDescent, false);

    auto* fe = gravity::codecs_internal::font_engine_create();
    GRAVITY_TEST_CHECK(fe != nullptr);
    GRAVITY_TEST_CHECK(
        gravity::codecs_internal::font_engine_load(fe, ttf_ahem.data(), ttf_ahem.size()) ==
        GRAVITY_OK);

    constexpr std::array<float, 4U> kPhaseOrigins = {0.0F, 0.25F, 0.50F, 0.75F};
    std::array<std::vector<uint8_t>, 4U> phase_alphas;
    int32_t ahem_bearing_y = 0;

    for (size_t p = 0U; p < kPhaseOrigins.size(); ++p) {
        const GravityShapedGlyph* glyphs = nullptr;
        size_t count = 0U;
        void* tok = nullptr;
        GRAVITY_TEST_CHECK(gravity::codecs_internal::font_engine_rasterize_shaped_run_subpixel(
            fe, "A", 1U, kFontPx, static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
            static_cast<uint8_t>(GRAVITY_DIRECTION_LTR), nullptr, 0U, false, kPhaseOrigins[p],
            &glyphs, &count, &tok));
        GRAVITY_TEST_CHECK(count == 1U && glyphs != nullptr);
        GRAVITY_TEST_CHECK(glyphs[0].subpixel_phase == static_cast<uint8_t>(p));
        GRAVITY_TEST_CHECK(glyphs[0].width > 0U && glyphs[0].height > 0U &&
                           glyphs[0].alpha_coverage != nullptr);
        if (p == 0U) ahem_bearing_y = glyphs[0].bearing_y;
        const size_t nbytes = static_cast<size_t>(glyphs[0].width) * glyphs[0].height;
        phase_alphas[p].assign(glyphs[0].alpha_coverage, glyphs[0].alpha_coverage + nbytes);
        gravity::codecs_internal::font_engine_free_shaped_run(tok);
    }

    /* Subpixel phases must shift horizontal coverage (phase 0 != phase 2) and repeat deterministically. */
    GRAVITY_TEST_CHECK(phase_alphas[0] != phase_alphas[2]);
    {
        const GravityShapedGlyph* glyphs = nullptr;
        size_t count = 0U;
        void* tok = nullptr;
        GRAVITY_TEST_CHECK(gravity::codecs_internal::font_engine_rasterize_shaped_run_subpixel(
            fe, "A", 1U, kFontPx, static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
            static_cast<uint8_t>(GRAVITY_DIRECTION_LTR), nullptr, 0U, false, kPhaseOrigins[2],
            &glyphs, &count, &tok));
        GRAVITY_TEST_CHECK(count == 1U && glyphs[0].subpixel_phase == 2U);
        const size_t nbytes = static_cast<size_t>(glyphs[0].width) * glyphs[0].height;
        GRAVITY_TEST_CHECK(nbytes == phase_alphas[2].size() &&
                           std::memcmp(glyphs[0].alpha_coverage, phase_alphas[2].data(), nbytes) == 0);
        gravity::codecs_internal::font_engine_free_shaped_run(tok);
    }

    /* High-ascender OpenType metrics (Verdana-like 2059/-430/2048) shift bearing_y downward by 1px at 16px,
       while Ahem (800/-200/1000) stays invariant. */
    constexpr uint16_t kVerdanaUpem = 2048U;
    constexpr int16_t kVerdanaAscent = 2059;
    constexpr int16_t kVerdanaDescent = -430;
    const std::vector<uint8_t> ttf_hi =
        build_synthetic_gpos_and_subpixel_ttf(kVerdanaUpem, kVerdanaAscent, kVerdanaDescent, false);
    GRAVITY_TEST_CHECK(
        gravity::codecs_internal::font_engine_load(fe, ttf_hi.data(), ttf_hi.size()) == GRAVITY_OK);
    {
        const GravityShapedGlyph* glyphs = nullptr;
        size_t count = 0U;
        void* tok = nullptr;
        GRAVITY_TEST_CHECK(gravity::codecs_internal::font_engine_rasterize_shaped_run_subpixel(
            fe, "A", 1U, kFontPx, static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL),
            static_cast<uint8_t>(GRAVITY_DIRECTION_LTR), nullptr, 0U, false, 0.0F,
            &glyphs, &count, &tok));
        GRAVITY_TEST_CHECK(count == 1U && glyphs != nullptr);
        /* Smaller outline height (700/2048*16 = 5.47px -> bearing_y=6) minus 1px baseline_adj -> 5. */
        GRAVITY_TEST_CHECK(glyphs[0].bearing_y < ahem_bearing_y);
        gravity::codecs_internal::font_engine_free_shaped_run(tok);
    }

    gravity::codecs_internal::font_engine_destroy(fe);
    return 0;
}

int test_w1f_lanczos3_and_mitchell_resampling() {
    /* 1. Constant color invariant across all resampling filters */
    constexpr uint32_t kSrcDim = 8U;
    constexpr uint32_t kDownDim = 4U;
    constexpr uint32_t kUpDim = 16U;
    constexpr std::array<uint8_t, 4U> kConstColor = {42U, 137U, 211U, 255U};
    std::vector<uint8_t> solid(static_cast<size_t>(kSrcDim) * kSrcDim * kRgbaStride);
    for (size_t i = 0U; i < solid.size(); i += kRgbaStride) {
        std::memcpy(solid.data() + i, kConstColor.data(), kRgbaStride);
    }

    const std::array<GravityImageResampleFilter, 4U> filters = {
        GRAVITY_IMAGE_RESAMPLE_AUTO,
        GRAVITY_IMAGE_RESAMPLE_BILINEAR,
        GRAVITY_IMAGE_RESAMPLE_MITCHELL,
        GRAVITY_IMAGE_RESAMPLE_LANCZOS3,
    };
    for (GravityImageResampleFilter flt : filters) {
        std::vector<uint8_t> down, up;
        GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
            solid.data(), kSrcDim, kSrcDim, kDownDim, kDownDim, flt, down) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(down.size() == static_cast<size_t>(kDownDim) * kDownDim * kRgbaStride);
        for (size_t i = 0U; i < down.size(); i += kRgbaStride) {
            for (size_t c = 0U; c < kRgbaStride; ++c) {
                const int diff = std::abs(static_cast<int>(down[i + c]) - static_cast<int>(kConstColor[c]));
                GRAVITY_TEST_CHECK(diff <= 1);
            }
        }
        GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
            solid.data(), kSrcDim, kSrcDim, kUpDim, kUpDim, flt, up) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(up.size() == static_cast<size_t>(kUpDim) * kUpDim * kRgbaStride);
        for (size_t i = 0U; i < up.size(); i += kRgbaStride) {
            for (size_t c = 0U; c < kRgbaStride; ++c) {
                const int diff = std::abs(static_cast<int>(up[i + c]) - static_cast<int>(kConstColor[c]));
                GRAVITY_TEST_CHECK(diff <= 1);
            }
        }
    }

    /* 2. Premultiplied-alpha zero-fringe test: opaque green next to transparent red must never bleed red! */
    std::vector<uint8_t> edge(static_cast<size_t>(kSrcDim) * kSrcDim * kRgbaStride, 0U);
    for (uint32_t y = 0U; y < kSrcDim; ++y) {
        for (uint32_t x = 0U; x < kSrcDim; ++x) {
            const size_t off = (static_cast<size_t>(y) * kSrcDim + x) * kRgbaStride;
            if (x < kSrcDim / 2U) {
                edge[off + 0U] = 0U;
                edge[off + 1U] = kChannelMax;
                edge[off + 2U] = 0U;
                edge[off + 3U] = kChannelMax;
            } else {
                edge[off + 0U] = kChannelMax; /* red RGB with alpha == 0 */
                edge[off + 1U] = 0U;
                edge[off + 2U] = 0U;
                edge[off + 3U] = 0U;
            }
        }
    }
    for (GravityImageResampleFilter flt : {GRAVITY_IMAGE_RESAMPLE_LANCZOS3, GRAVITY_IMAGE_RESAMPLE_MITCHELL}) {
        std::vector<uint8_t> out;
        GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
            edge.data(), kSrcDim, kSrcDim, kUpDim, kUpDim, flt, out) == GRAVITY_OK);
        for (size_t i = 0U; i < out.size(); i += kRgbaStride) {
            GRAVITY_TEST_CHECK(out[i + 0U] == 0U);
        }
    }

    /* 3. AUTO selects Lanczos-3 on downscale and Mitchell-Netravali on upscale. */
    std::vector<uint8_t> auto_dn, l3_dn, auto_up, mn_up;
    GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
        edge.data(), kSrcDim, kSrcDim, kDownDim, kDownDim, GRAVITY_IMAGE_RESAMPLE_AUTO, auto_dn) ==
        GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
        edge.data(), kSrcDim, kSrcDim, kDownDim, kDownDim, GRAVITY_IMAGE_RESAMPLE_LANCZOS3, l3_dn) ==
        GRAVITY_OK);
    GRAVITY_TEST_CHECK(auto_dn == l3_dn);

    GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
        edge.data(), kSrcDim, kSrcDim, kUpDim, kUpDim, GRAVITY_IMAGE_RESAMPLE_AUTO, auto_up) ==
        GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity::codecs_internal::resample_rgba_image(
        edge.data(), kSrcDim, kSrcDim, kUpDim, kUpDim, GRAVITY_IMAGE_RESAMPLE_MITCHELL, mn_up) ==
        GRAVITY_OK);
    GRAVITY_TEST_CHECK(auto_up == mn_up);
    return 0;
}

#endif /* GRAVITY_HAVE_BUILTIN_CODECS */

int test_w1f_incremental_relayout_bitexact_equivalence() {
    constexpr uint32_t kVpW = 240U;
    constexpr uint32_t kVpH = 160U;
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;background:#ffffff;}"
        "#card{position:absolute;left:20px;top:20px;width:48px;height:48px;background:#cc2222;}"
        "#side{position:absolute;left:120px;top:20px;width:80px;height:60px;background:#224488;color:#fff;}"
        "</style></head><body><div id='card'></div><div id='side'>hello</div></body></html>";
    constexpr std::string_view kUrl = "https://inc.test/";

    auto make_page = [&](bool disable_inc, GravityScriptRuntimePort* sp) -> gravity::Page {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kVpW;
        cfg.viewport_height = kVpH;
        cfg.disable_incremental_layout = disable_inc;
        cfg.enable_scripting = (sp != nullptr);
        if (sp != nullptr) cfg.script_port = *sp;
        return gravity::Page::create(&cfg);
    };

    auto fb_bytes_equal = [](const GravityPage* a, const GravityPage* b) -> bool {
        const GravityFramebuffer* fa = gravity_page_framebuffer(a);
        const GravityFramebuffer* fb = gravity_page_framebuffer(b);
        if (fa == nullptr || fb == nullptr) return false;
        if (gravity_framebuffer_width(fa) != gravity_framebuffer_width(fb) ||
            gravity_framebuffer_height(fa) != gravity_framebuffer_height(fb)) {
            return false;
        }
        size_t la = 0U, lb = 0U;
        const uint8_t* pa = gravity_framebuffer_pixels(fa, &la);
        const uint8_t* pb = gravity_framebuffer_pixels(fb, &lb);
        return pa != nullptr && pb != nullptr && la == lb && std::memcmp(pa, pb, la) == 0;
    };

#ifdef GRAVITY_HAVE_QUICKJS
    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    gravity::QuickJsRuntime qjs_inc(&qcfg);
    gravity::QuickJsRuntime qjs_full(&qcfg);
    GRAVITY_TEST_CHECK(qjs_inc.valid() && qjs_full.valid());
    GravityScriptRuntimePort sp_inc = qjs_inc.port();
    GravityScriptRuntimePort sp_full = qjs_full.port();
    auto page_inc = make_page(false, &sp_inc);
    auto page_full = make_page(true, &sp_full);
#else
    auto page_inc = make_page(false, nullptr);
    auto page_full = make_page(true, nullptr);
#endif
    GRAVITY_TEST_CHECK(page_inc.valid() && page_full.valid());
    GRAVITY_TEST_CHECK(page_inc.load_html(kHtml, kUrl) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page_full.load_html(kHtml, kUrl) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));

    auto set_attr_utf8 = [](GravityDocument* d, GravityNodeId nid, std::string_view name,
                            std::string_view val) -> GravityStatus {
        const GravityAtom atom =
            gravity_atom_intern(gravity_document_atoms(d), name.data(), name.size());
        return gravity_dom_element_set_attr(
            d, nid, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, atom, val.data(), val.size());
    };

    auto flush_and_render = [](GravityPage* p) -> GravityStatus {
        return gravity_page_tick(p, 0U);
    };

    /* 1. No-op attribute change: incremental page must keep empty damage and bit-exact pixels. */
    const GravityNodeId card_inc = gravity_page_query_selector(page_inc.handle(), "#card", 5U);
    const GravityNodeId card_full = gravity_page_query_selector(page_full.handle(), "#card", 5U);
    GRAVITY_TEST_CHECK(card_inc != GRAVITY_NODE_INVALID && card_full != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_inc.handle()), card_inc, "data-noop", "1") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_full.handle()), card_full, "data-noop", "1") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));
    const GravityDamageRegion dmg_noop = gravity_page_last_damage(page_inc.handle());
    GRAVITY_TEST_CHECK(dmg_noop.is_empty);

    /* 2. Localized color change on 48x48 box: partial damage rect < full viewport + bit-exact RGBA! */
    constexpr std::string_view kGreenStyle = "background:#119933;";
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_inc.handle()), card_inc, "style", kGreenStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_full.handle()), card_full, "style", kGreenStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));
    const GravityDamageRegion dmg_color = gravity_page_last_damage(page_inc.handle());
    GRAVITY_TEST_CHECK(!dmg_color.is_empty);
    GRAVITY_TEST_CHECK(dmg_color.bounds.width < static_cast<float>(kVpW) ||
                       dmg_color.bounds.height < static_cast<float>(kVpH));
    {
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(gravity_page_framebuffer(page_inc.handle()), &flen);
        const size_t card_off = (30U * kVpW + 30U) * kRgbaStride;
        const size_t side_off = (40U * kVpW + 150U) * kRgbaStride;
        GRAVITY_TEST_CHECK(fpx != nullptr && side_off + kRgbaStride <= flen);
        GRAVITY_TEST_CHECK(fpx[card_off + 0U] == 0x11U && fpx[card_off + 1U] == 0x99U &&
                           fpx[card_off + 2U] == 0x33U);
        GRAVITY_TEST_CHECK(fpx[side_off + 0U] == 0x22U && fpx[side_off + 1U] == 0x44U &&
                           fpx[side_off + 2U] == 0x88U);
    }

    /* 3. Layout geometry change (resize + move) must remain bit-exact against full relayout. */
    constexpr std::string_view kMovedStyle =
        "left:40px;top:70px;width:96px;height:64px;background:#ee8800;";
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_inc.handle()), card_inc, "style", kMovedStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_full.handle()), card_full, "style", kMovedStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));

    /* 3b. Box-shadow blur/spread mutation extending past cmd.rect must stay bit-exact (no ghost/clip). */
    constexpr std::string_view kShadowStyle =
        "left:40px;top:70px;width:96px;height:64px;background:#ee8800;box-shadow:10px 8px 12px 4px #112233;";
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_inc.handle()), card_inc, "style", kShadowStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_full.handle()), card_full, "style", kShadowStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_inc.handle()), card_inc, "style", kMovedStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(set_attr_utf8(
        gravity_page_document_mut(page_full.handle()), card_full, "style", kMovedStyle) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));

    /* 4. Dynamic DOM insert & remove must stay bit-exact against full relayout. */
    auto add_child_box = [&](GravityPage* p) -> GravityNodeId {
        GravityDocument* d = gravity_page_document_mut(p);
        const GravityNodeId body = gravity_page_query_selector(p, "body", 4U);
        const GravityNodeId el = gravity_dom_create_element(d, GRAVITY_NS_HTML, GRAVITY_ATOM_DIV);
        if (el == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
        constexpr std::string_view kSt =
            "position:absolute;left:10px;top:120px;width:60px;height:24px;background:#6611aa;";
        (void)set_attr_utf8(d, el, "style", kSt);
        (void)gravity_dom_append_child(d, body, el);
        return el;
    };
    const GravityNodeId dyn_inc = add_child_box(page_inc.handle());
    const GravityNodeId dyn_full = add_child_box(page_full.handle());
    GRAVITY_TEST_CHECK(dyn_inc != GRAVITY_NODE_INVALID && dyn_full != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));

    GRAVITY_TEST_CHECK(
        gravity_dom_remove_child(gravity_page_document_mut(page_inc.handle()), dyn_inc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(
        gravity_dom_remove_child(gravity_page_document_mut(page_full.handle()), dyn_full) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_inc.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(flush_and_render(page_full.handle()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(fb_bytes_equal(page_inc.handle(), page_full.handle()));
    return 0;
}

int test_w1f_data_uri_fragment_cli_snapshot_and_seed_random() {
    /* 1. CLI --snapshot-dir and --seed-random parsing */
    {
        gravity::cli::CliOptions opts{};
        std::string err;
        std::array<std::string, 7U> args = {
            "gravity_cli", "--url", "https://example.com/",
            "--snapshot-dir", "snap_tmp", "--seed-random", "123456789"};
        std::array<char*, 7U> argv{};
        for (size_t i = 0U; i < args.size(); ++i) argv[i] = args[i].data();
        GRAVITY_TEST_CHECK(gravity::cli::parse_cli_options(
            static_cast<int>(argv.size()), argv.data(), opts, err));
        GRAVITY_TEST_CHECK(opts.snapshot_dir == "snap_tmp");
        GRAVITY_TEST_CHECK(opts.has_random_seed && opts.random_seed == 123456789ULL);

        gravity::cli::CliOptions bad_opts{};
        std::array<std::string, 5U> bad_args = {
            "gravity_cli", "--url", "https://example.com/", "--seed-random", "nan"};
        std::array<char*, 5U> bad_argv{};
        for (size_t i = 0U; i < bad_args.size(); ++i) bad_argv[i] = bad_args[i].data();
        GRAVITY_TEST_CHECK(!gravity::cli::parse_cli_options(
            static_cast<int>(bad_argv.size()), bad_argv.data(), bad_opts, err));
    }

    /* 2. Fetch §6.1 data: URI #fragment stripping (Board #18) */
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    {
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 64U;
        cfg.viewport_height = 64U;
        cfg.enable_scripting = false;
        cfg.image_port = codecs.image_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kFragHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<img style='display:block' src=\"data:image/svg+xml,"
            "%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20width='32'%20height='32'%3E"
            "%3Crect%20width='32'%20height='32'%20fill='%2300aa22'/%3E%3C/svg%3E#ignored-fragment\">"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kFragHtml, "https://frag.test/") == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        GRAVITY_TEST_CHECK(fb != nullptr);
        size_t len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(fb, &len);
        const size_t off = (16U * 64U + 16U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px != nullptr && off + kRgbaStride <= len);
        GRAVITY_TEST_CHECK(px[off + 0U] < 20U && px[off + 1U] > 140U && px[off + 2U] < 60U);
    }
#endif

    /* 3. Deterministic PRNG seed repeatability via GravityPageConfig::has_deterministic_random_seed */
#ifdef GRAVITY_HAVE_QUICKJS
    {
        auto sample_random_dom = [](uint64_t seed) -> std::string {
            GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
            gravity::QuickJsRuntime qjs(&qcfg);
            if (!qjs.valid()) return {};
            GravityPageConfig cfg = gravity_page_default_config();
            cfg.viewport_width = 64U;
            cfg.viewport_height = 64U;
            cfg.enable_scripting = true;
            cfg.script_port = qjs.port();
            cfg.has_deterministic_random_seed = true;
            cfg.deterministic_random_seed = seed;
            auto page = gravity::Page::create(&cfg);
            if (!page.valid()) return {};
            constexpr std::string_view kJsHtml =
                "<!DOCTYPE html><html><body><div id='out'></div><script>"
                "var a=[]; for(var i=0;i<4;++i) a.push(Math.floor(Math.random()*1000000));"
                "document.getElementById('out').setAttribute('data-r', a.join(','));"
                "</script></body></html>";
            if (page.load_html(kJsHtml, "https://seed.test/") != GRAVITY_OK) return {};
            const GravityNodeId n = gravity_page_query_selector(page.handle(), "#out", 4U);
            GravityStrSpan sp{};
            const GravityDocument* doc = gravity_page_document(page.handle());
            const GravityAtom a = gravity_atom_lookup(gravity_document_atoms_const(doc), "data-r", 6U);
            if (n == GRAVITY_NODE_INVALID || a == GRAVITY_ATOM_INVALID ||
                !gravity_dom_element_get_attr(doc, n, a, &sp) || sp.data == nullptr) {
                return {};
            }
            return std::string(sp.data, sp.length);
        };
        constexpr uint64_t kSeedA = 42ULL;
        constexpr uint64_t kSeedB = 99ULL;
        const std::string s1 = sample_random_dom(kSeedA);
        const std::string s2 = sample_random_dom(kSeedA);
        const std::string s3 = sample_random_dom(kSeedB);
        GRAVITY_TEST_CHECK(!s1.empty());
        GRAVITY_TEST_CHECK(s1 == s2);
        GRAVITY_TEST_CHECK(s1 != s3);
    }
#endif

    /* 4. Offline snapshot record & replay via GravityPageConfig::snapshot_dir_utf8 */
    {
        std::error_code ec;
        const std::filesystem::path snap_path =
            std::filesystem::temp_directory_path(ec) / "gravity_w1f_snapshot_test";
        std::filesystem::remove_all(snap_path, ec);
        const std::string snap_str = snap_path.string();

        const std::string css_body = "#box{width:40px;height:40px;background:#1122ee;}";
        const std::array<GravityHttpHeaderView, 1U> css_hdr = {{
            {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/css", 8U}},
        }};
        auto mt = gravity::MemoryTransport::create();
        GRAVITY_TEST_CHECK(mt.add_route(
            "https://snap.test/theme.css", static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK), css_hdr,
            {reinterpret_cast<const uint8_t*>(css_body.data()), css_body.size()}) == GRAVITY_OK);

        constexpr std::string_view kSnapHtml =
            "<!DOCTYPE html><html><head><link rel='stylesheet' href='/theme.css'></head>"
            "<body style='margin:0;background:#ffffff'><div id='box'></div></body></html>";

        /* Record pass with live MemoryTransport */
        {
            GravityPageConfig cfg = gravity_page_default_config();
            cfg.viewport_width = 64U;
            cfg.viewport_height = 64U;
            cfg.enable_scripting = false;
            cfg.transport = mt.port();
            cfg.snapshot_dir_utf8 = snap_str.c_str();
            auto p_rec = gravity::Page::create(&cfg);
            GRAVITY_TEST_CHECK(p_rec.valid());
            GRAVITY_TEST_CHECK(p_rec.load_html(kSnapHtml, "https://snap.test/") == GRAVITY_OK);
        }

        /* Offline replay pass with NULL transport -> must load /theme.css from snapshot_dir! */
        {
            GravityPageConfig cfg = gravity_page_default_config();
            cfg.viewport_width = 64U;
            cfg.viewport_height = 64U;
            cfg.enable_scripting = false;
            cfg.snapshot_dir_utf8 = snap_str.c_str();
            auto p_rep = gravity::Page::create(&cfg);
            GRAVITY_TEST_CHECK(p_rep.valid());
            GRAVITY_TEST_CHECK(p_rep.load_html(kSnapHtml, "https://snap.test/") == GRAVITY_OK);
            const GravityFramebuffer* fb = gravity_page_framebuffer(p_rep.handle());
            GRAVITY_TEST_CHECK(fb != nullptr);
            size_t len = 0U;
            const uint8_t* px = gravity_framebuffer_pixels(fb, &len);
            const size_t off = (16U * 64U + 16U) * kRgbaStride;
            GRAVITY_TEST_CHECK(px != nullptr && off + kRgbaStride <= len);
            GRAVITY_TEST_CHECK(px[off + 0U] == 0x11U && px[off + 1U] == 0x22U &&
                               px[off + 2U] == 0xEEU);
        }

        std::filesystem::remove_all(snap_path, ec);
    }

    return 0;
}

int test_w2_subpixel_wiring_kerning_and_rfc9111_cache() {
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    /* 1. Subpixel 4-phase live rasterization wiring + integer-rounded normal_line_height_family */
    {
        constexpr uint16_t kUpem = 1000U;
        constexpr int16_t kAscent = 800;
        constexpr int16_t kDescent = -200;
        const std::vector<uint8_t> ttf =
            build_synthetic_gpos_and_subpixel_ttf(kUpem, kAscent, kDescent, false);
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GRAVITY_TEST_CHECK(codecs.load_font(ttf) == GRAVITY_OK);

        const GravityTextPort tp = codecs.text_port();
        GRAVITY_TEST_CHECK(tp.normal_line_height_family != nullptr);
        constexpr float kFontSize = 16.0F;
        constexpr uint16_t kWeightRegular = 400U;
        const float nlh = tp.normal_line_height_family(
            kFontSize, kWeightRegular, nullptr, 0U, false, tp.user_ctx);
        /* round(16 * 0.8) + round(16 * 0.2) = 13 + 3 = 16px exact Blink integer rounding */
        GRAVITY_TEST_CHECK(std::fabs(nlh - std::round(nlh)) < 1.0e-3F);
        GRAVITY_TEST_CHECK(nlh >= kFontSize - 1.0e-3F);

        /* Word-boundary kerning additivity across ASCII space separator */
        const GravityTextMetrics m_a = tp.measure_text("A", 1U, kFontSize, kWeightRegular, tp.user_ctx);
        const GravityTextMetrics m_sp = tp.measure_text(" ", 1U, kFontSize, kWeightRegular, tp.user_ctx);
        const GravityTextMetrics m_b = tp.measure_text("B", 1U, kFontSize, kWeightRegular, tp.user_ctx);
        const GravityTextMetrics m_ab = tp.measure_text("A B", 3U, kFontSize, kWeightRegular, tp.user_ctx);
        GRAVITY_TEST_CHECK(std::fabs(m_ab.width_px - (m_a.width_px + m_sp.width_px + m_b.width_px)) < 0.05F);

        /* End-to-end page render with enable_subpixel_glyphs = true produces crisp ink pixels */
        constexpr uint32_t kDim = 96U;
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kDim;
        cfg.viewport_height = kDim;
        cfg.enable_scripting = false;
        cfg.enable_subpixel_glyphs = true;
        cfg.text_port = codecs.text_port();
        cfg.glyph_port = codecs.glyph_port();
        cfg.shaping_port = codecs.shaping_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kSubpxHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff;color:#000000;"
            "font-size:24px;line-height:32px;padding-left:10.3px'>AB</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kSubpxHtml, "https://subpx.test/") == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        GRAVITY_TEST_CHECK(fb != nullptr);
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(fb, &flen);
        size_t ink_pixels = 0U;
        for (size_t i = 0U; i + kRgbaStride <= flen; i += kRgbaStride) {
            if (fpx[i] < 200U && fpx[i + 1U] < 200U && fpx[i + 2U] < 200U) ++ink_pixels;
        }
        GRAVITY_TEST_CHECK(ink_pixels >= 20U);
    }
#endif

    /* 2. RFC 9111 §4.2.2/§4.2.3/§5.4 heuristic freshness (Last-Modified + Age) & Pragma: no-cache */
#ifdef GRAVITY_HAVE_NET_CURL
    {
        KeepAliveLoopbackServer srv;
        GRAVITY_TEST_CHECK(srv.start());
        GravityNetCurlConfig ncfg = gravity_net_curl_default_config();
        ncfg.enable_http_cache = true;
        gravity::CurlTransport tr(&ncfg);
        GRAVITY_TEST_CHECK(tr.valid());
        const GravityTransportPort tp = tr.port();
        const std::string base = "http://127.0.0.1:" + std::to_string(srv.port());

        auto do_get = [&](const std::string& path) -> bool {
            const std::string full = base + path;
            GravityHttpRequest* req = nullptr;
            if (gravity_net_request_create(GRAVITY_HTTP_GET, full.data(), full.size(), nullptr, &req) !=
                GRAVITY_OK) {
                return false;
            }
            GravityHttpResponse* resp = nullptr;
            const GravityStatus st = gravity_net_fetch(req, &tp, nullptr, &resp);
            const bool ok = (st == GRAVITY_OK && resp != nullptr &&
                             gravity_net_response_status(resp) ==
                                 static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
            gravity_net_response_destroy(resp);
            gravity_net_request_destroy(req);
            return ok;
        };

        /* Heuristic freshness (10% of 100 days minus Age:10s): second fetch served from cache (1 wire hit). */
        GRAVITY_TEST_CHECK(do_get("/heur"));
        GRAVITY_TEST_CHECK(do_get("/heur"));
        GRAVITY_TEST_CHECK(srv.heur_hits() == 1U);
        /* Pragma: no-cache without Cache-Control inhibits heuristic caching (2 wire hits). */
        GRAVITY_TEST_CHECK(do_get("/pragma"));
        GRAVITY_TEST_CHECK(do_get("/pragma"));
        GRAVITY_TEST_CHECK(srv.pragma_hits() == 2U);

        /* Multi-variant Vary: Accept-Language keeps both "en" and "tr" cached in TransportHttpCache. */
        auto do_get_hdr = [&](const std::string& path,
                              std::string_view hn,
                              std::string_view hv,
                              std::string& out_body) -> bool {
            const std::string full = base + path;
            GravityHttpRequest* req = nullptr;
            if (gravity_net_request_create(GRAVITY_HTTP_GET, full.data(), full.size(), nullptr, &req) !=
                GRAVITY_OK) {
                return false;
            }
            if (!hn.empty()) {
                (void)gravity_net_request_set_header(req, hn.data(), hn.size(), hv.data(), hv.size());
            }
            GravityHttpResponse* resp = nullptr;
            const GravityStatus st = gravity_net_fetch(req, &tp, nullptr, &resp);
            bool ok = (st == GRAVITY_OK && resp != nullptr &&
                       gravity_net_response_status(resp) == static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK));
            if (ok) {
                size_t bl = 0U;
                const uint8_t* bp = gravity_net_response_body(resp, &bl);
                out_body.assign(bp != nullptr ? reinterpret_cast<const char*>(bp) : "", bl);
            }
            gravity_net_response_destroy(resp);
            gravity_net_request_destroy(req);
            return ok;
        };
        std::string b;
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-lang", "Accept-Language", "en", b) && b == "vlang=en#1");
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-lang", "Accept-Language", "tr", b) && b == "vlang=tr#2");
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-lang", "Accept-Language", "en", b) && b == "vlang=en#1");
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-lang", "Accept-Language", "tr", b) && b == "vlang=tr#2");
        GRAVITY_TEST_CHECK(srv.vary_lang_hits() == 2U);

        /* Multi-header Cache-Control: max-age=120 + Cache-Control: no-store must NEVER cache. */
        GRAVITY_TEST_CHECK(do_get_hdr("/multi-cc-nostore", {}, {}, b) && b == "nostore-v1");
        GRAVITY_TEST_CHECK(do_get_hdr("/multi-cc-nostore", {}, {}, b) && b == "nostore-v2");
        GRAVITY_TEST_CHECK(srv.multi_cc_nostore_hits() == 2U);

        /* Vary: * must NEVER cache. */
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-star", {}, {}, b) && b == "star-v1");
        GRAVITY_TEST_CHECK(do_get_hdr("/vary-star", {}, {}, b) && b == "star-v2");
        GRAVITY_TEST_CHECK(srv.vary_star_hits() == 2U);

        /* RFC 5861 stale-while-revalidate: max-age=0, swr=30 serves stale immediately, no-cache revalidates. */
        GRAVITY_TEST_CHECK(do_get_hdr("/swr", {}, {}, b) && b == "swr-live-v1");
        GRAVITY_TEST_CHECK(do_get_hdr("/swr", {}, {}, b) && b == "swr-live-v1");
        GRAVITY_TEST_CHECK(srv.swr_hits() == 1U);
        GRAVITY_TEST_CHECK(do_get_hdr("/swr", "Cache-Control", "no-cache", b) && b == "swr-live-v1");
        GRAVITY_TEST_CHECK(srv.swr_hits() == 2U);

        srv.stop();
    }
#endif

    /* 3. HTML §4.8.11.5 <video preload="none" poster="..."> defers video fetch while painting poster */
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    {
        std::atomic<size_t> video_hits{0U};
        std::atomic<size_t> poster_hits{0U};
        constexpr std::string_view kPosterSvg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='60' height='40'>"
            "<rect width='60' height='40' fill='#2288dd'/></svg>";
        auto mt = gravity::MemoryTransport::create();
        const std::array<GravityHttpHeaderView, 1U> svg_hdr = {{
            {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"image/svg+xml", 13U}},
        }};
        GRAVITY_TEST_CHECK(mt.add_route(
            "https://media.test/poster.svg", static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK), svg_hdr,
            {reinterpret_cast<const uint8_t*>(kPosterSvg.data()), kPosterSvg.size()}) == GRAVITY_OK);

        struct MediaSpyCtx {
            GravityTransportPort inner;
            std::atomic<size_t>* video_hits;
            std::atomic<size_t>* poster_hits;
        } spy{mt.port(), &video_hits, &poster_hits};

        GravityTransportPort spy_tp{};
        spy_tp.user_ctx = &spy;
        spy_tp.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out_resp,
                            void* user_ctx) -> GravityStatus {
            auto* sc = static_cast<MediaSpyCtx*>(user_ctx);
            const GravityStrSpan usp = gravity_url_href(req->url);
            const std::string_view u(usp.data != nullptr ? usp.data : "", usp.length);
            if (u.find("clip.mp4") != std::string_view::npos) {
                sc->video_hits->fetch_add(1U, std::memory_order_relaxed);
                return GRAVITY_ERR_INVALID_ARG;
            }
            if (u.find("poster.svg") != std::string_view::npos) {
                sc->poster_hits->fetch_add(1U, std::memory_order_relaxed);
            }
            return sc->inner.execute(req, out_resp, sc->inner.user_ctx);
        };

        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 80U;
        cfg.enable_scripting = false;
        cfg.transport = spy_tp;
        cfg.image_port = codecs.image_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kVideoHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<video preload='none' width='60' height='40' poster='/poster.svg' src='/clip.mp4'></video>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kVideoHtml, "https://media.test/") == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        GRAVITY_TEST_CHECK(fb != nullptr);
        GRAVITY_TEST_CHECK(video_hits.load(std::memory_order_relaxed) == 0U);
        GRAVITY_TEST_CHECK(poster_hits.load(std::memory_order_relaxed) >= 1U);
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(fb, &flen);
        const size_t off = (20U * 100U + 30U) * kRgbaStride;
        GRAVITY_TEST_CHECK(fpx != nullptr && off + kRgbaStride <= flen);
        GRAVITY_TEST_CHECK(fpx[off + 0U] < 60U && fpx[off + 1U] > 100U && fpx[off + 2U] > 180U);
    }
#endif
    return 0;
}

int test_w2_layout_multipass_inter_ls_neg_y_bfc_and_shadow_svg() {
    /* 1. Multi-pass flex layout must preserve trailing collapsible space before inline <a>
     *    (prevents gluing adjacent words across inline boundaries on relayout Pass 2). */
    {
        constexpr std::string_view kFlexSpaceHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:16px;line-height:20px;}"
            ".row{display:flex;flex-wrap:wrap;width:240px;}"
            ".col{flex:1 1 0;min-width:140px;max-width:180px;}"
            "a{padding-inline:2px;}"
            "</style></head><body><div class='row'><div class='col'>"
            "<p id='p'>Alpha Beta Gamma develops <a id='lnk' href='#'>standards</a> end.</p>"
            "</div></div></body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 300U;
        cfg.viewport_height = 200U;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kFlexSpaceHtml, "https://flex-space.test/") == GRAVITY_OK);
        const GravityDocument* doc = gravity_page_document(page.handle());
        const GravityLayoutTree* layout = gravity_page_layout(page.handle());
        const GravityNodeId p_node = gravity_page_query_selector(page.handle(), "#p", 2U);
        const GravityNodeId a_node = gravity_page_query_selector(page.handle(), "#lnk", 4U);
        GRAVITY_TEST_CHECK(p_node != GRAVITY_NODE_INVALID && a_node != GRAVITY_NODE_INVALID);
        const GravityBoxId a_box = gravity_layout_box_for_node(layout, a_node);
        GravityLayoutBoxView av{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(layout, a_box, &av));
        const GravityNodeId txt_node = gravity_dom_node_first_child(doc, p_node);
        GRAVITY_TEST_CHECK(txt_node != GRAVITY_NODE_INVALID);
        const GravityBoxId txt_box = gravity_layout_box_for_node(layout, txt_node);
        const size_t fcnt = gravity_layout_box_text_fragment_count(layout, txt_box);
        if (fcnt > 1U) {
            GravityTextLineFragmentView last_non_empty{};
            for (size_t fi = 0U; fi < fcnt; ++fi) {
                GravityTextLineFragmentView fv{};
                if (gravity_layout_box_text_fragment_at(layout, txt_box, fi, &fv) &&
                    fv.text.length > 0U) {
                    last_non_empty = fv;
                }
            }
            const bool same_line = std::fabs(last_non_empty.content_box.y - av.content_box.y) < 4.0F;
            if (same_line) {
                /* When preceding text fragment stays on the same line as <a>, its trailing space
                 * must be preserved (never destructively stripped on Flex Pass 1!). */
                const std::string_view ltxt(last_non_empty.text.data, last_non_empty.text.length);
                GRAVITY_TEST_CHECK(!ltxt.empty() && ltxt.back() == ' ');
                const float content_gap = av.content_box.x -
                                          (last_non_empty.content_box.x + last_non_empty.content_box.width);
                GRAVITY_TEST_CHECK(content_gap >= 1.5F);
            }
        }
    }

    /* 2. CSS Text 3 §8.2: inter-node letter-spacing in compute_intrinsic_sizes matches single-node width */
    {
        constexpr std::string_view kInterLsHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:14px;line-height:20px;}"
            ".flex{display:flex;align-items:center;width:600px;}"
            ".btn{letter-spacing:2px;padding:6px 12px;background:#111;color:#fff;}"
            "</style></head><body>"
            "<div class='flex'><a id='split' class='btn'>Donate today<span> (Great choice!)</span></a></div>"
            "<div class='flex'><a id='flat' class='btn'>Donate today (Great choice!)</a></div>"
            "</body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 600U;
        cfg.viewport_height = 200U;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kInterLsHtml, "https://inter-ls.test/") == GRAVITY_OK);
        const GravityLayoutTree* layout = gravity_page_layout(page.handle());
        const GravityNodeId split_n = gravity_page_query_selector(page.handle(), "#split", 6U);
        const GravityNodeId flat_n = gravity_page_query_selector(page.handle(), "#flat", 5U);
        GravityLayoutBoxView sv{}, fv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, split_n), &sv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, flat_n), &fv));
        GRAVITY_TEST_CHECK(std::fabs(sv.border_box.height - fv.border_box.height) < 1.0F);
        GRAVITY_TEST_CHECK(std::fabs(sv.border_box.width - fv.border_box.width) < 0.5F);
    }

    /* 3. Negative-Y offscreen abspos BFC with zero floats must not stretch downward to y=0 */
    {
        constexpr std::string_view kNegYBfcHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#101010'>"
            "<div style='position:absolute;top:-320px;left:0;right:0'>"
            "<a id='skip' style='position:absolute;left:0;right:0;padding:12px;background:#ffffff'>Skip</a>"
            "</div></body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 200U;
        cfg.viewport_height = 60U;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kNegYBfcHtml, "https://negy.test/") == GRAVITY_OK);
        const GravityNodeId skip_n = gravity_page_query_selector(page.handle(), "#skip", 5U);
        GRAVITY_TEST_CHECK(skip_n != GRAVITY_NODE_INVALID);
        const GravityBoxId skip_b = gravity_layout_box_for_node(gravity_page_layout(page.handle()), skip_n);
        GravityLayoutBoxView sv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(gravity_page_layout(page.handle()), skip_b, &sv));
        /* Height must be tight (~40..50px, NOT 332px stretched to y=0!), and y=4 must remain #101010. */
        GRAVITY_TEST_CHECK(sv.border_box.height > 10.0F && sv.border_box.height < 80.0F);
        GRAVITY_TEST_CHECK(sv.border_box.y + sv.border_box.height < -200.0F);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(fb, &flen);
        const size_t off = (4U * 200U + 100U) * kRgbaStride;
        GRAVITY_TEST_CHECK(fpx != nullptr && off + kRgbaStride <= flen);
        GRAVITY_TEST_CHECK(fpx[off + 0U] == 0x10U && fpx[off + 1U] == 0x10U && fpx[off + 2U] == 0x10U);
    }

    /* 4. Sparse :visited link cascade equivalence & JS-injected Shadow DOM inline <svg> hydration */
    {
        constexpr std::string_view kVisitedHtml =
            "<!DOCTYPE html><html><head><style>"
            "a{color:#0000cc;} a:visited{color:#800080;} .box{width:20px;height:20px;background:#22aa33;}"
            "</style></head><body>"
            "<a id='lv' href='https://visited.test/'>Visited</a>"
            "<a id='lu' href='https://unvisited.test/'>Unvisited</a>"
            "<div id='bx' class='box'></div></body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 120U;
        cfg.viewport_height = 60U;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kVisitedHtml, "https://visited.test/") == GRAVITY_OK);
        const GravityNodeId lv = gravity_page_query_selector(page.handle(), "#lv", 3U);
        const GravityNodeId lu = gravity_page_query_selector(page.handle(), "#lu", 3U);
        const GravityNodeId bx = gravity_page_query_selector(page.handle(), "#bx", 3U);
        const GravityComputedStyle* csv = gravity_css_style_for_node(gravity_page_styles(page.handle()), lv);
        const GravityComputedStyle* csu = gravity_css_style_for_node(gravity_page_styles(page.handle()), lu);
        const GravityComputedStyle* csb = gravity_css_style_for_node(gravity_page_styles(page.handle()), bx);
        /* Visited link resolves #800080, unvisited link resolves #0000cc, non-link keeps #22aa33. */
        GRAVITY_TEST_CHECK(csv != nullptr && csv->color.r == 0x80U && csv->color.g == 0x00U && csv->color.b == 0x80U);
        GRAVITY_TEST_CHECK(csu != nullptr && csu->color.r == 0x00U && csu->color.g == 0x00U && csu->color.b == 0xCCU);
        GRAVITY_TEST_CHECK(csb != nullptr && csb->background_color.r == 0x22U &&
                           csb->background_color.g == 0xAAU && csb->background_color.b == 0x33U);
    }

#if defined(GRAVITY_HAVE_QUICKJS) && defined(GRAVITY_HAVE_BUILTIN_CODECS)
    {
        GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
        gravity::QuickJsRuntime qjs(&qcfg);
        GRAVITY_TEST_CHECK(qjs.valid());
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = 100U;
        cfg.viewport_height = 100U;
        cfg.enable_scripting = true;
        cfg.script_port = qjs.port();
        cfg.image_port = codecs.image_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kShadowSvgHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<div id='host'></div><script>"
            "var sr = document.getElementById('host').attachShadow({mode:'open'});"
            "sr.innerHTML = \"<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'>"
            "<rect width='60' height='60' fill='#dd6600'/></svg>\";"
            "</script></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kShadowSvgHtml, "https://shadow-svg.test/") == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        GRAVITY_TEST_CHECK(fb != nullptr);
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(fb, &flen);
        const size_t off = (30U * 100U + 30U) * kRgbaStride;
        GRAVITY_TEST_CHECK(fpx != nullptr && off + kRgbaStride <= flen);
        GRAVITY_TEST_CHECK(fpx[off + 0U] > 200U && fpx[off + 1U] > 80U && fpx[off + 1U] < 130U &&
                           fpx[off + 2U] < 30U);
    }
#endif
    return 0;
}

int test_w2_audit_cors_visited_style_share_and_qsa() {
    constexpr uint32_t kSmallVpW = 600U;
    constexpr uint32_t kSmallVpH = 200U;
    constexpr size_t kCssBufCap = 16384U;

    /* 1. Sparse :visited CSSOM serialization (null pseudo, ::before, ::marker) while preserving painted :visited. */
    {
        constexpr std::string_view kVisPseudoHtml =
            "<!DOCTYPE html><html><head><style>"
            "a{color:rgb(0, 0, 204);display:list-item;}"
            "a:visited{color:rgb(128, 0, 128);}"
            "a::before{content:'X';color:rgb(0, 0, 204);}"
            "a:visited::before{color:rgb(128, 0, 128);}"
            "a::marker{color:rgb(0, 0, 204);}"
            "a:visited::marker{color:rgb(128, 0, 128);}"
            "</style></head><body>"
            "<a id='lv' href='https://visited-audit.test/'>Visited</a>"
            "</body></html>";
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kSmallVpW;
        cfg.viewport_height = kSmallVpH;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(kVisPseudoHtml, "https://visited-audit.test/") == GRAVITY_OK);
        const GravityNodeId lv = gravity_page_query_selector(page.handle(), "#lv", 3U);
        const GravityStyleTree* stree = gravity_page_styles(page.handle());
        GRAVITY_TEST_CHECK(lv != GRAVITY_NODE_INVALID && stree != nullptr);
        /* Painted style must remain :visited purple (128,0,128). */
        const GravityComputedStyle* painted = gravity_css_style_for_node(stree, lv);
        GRAVITY_TEST_CHECK(painted != nullptr &&
                           painted->color.r == 128U && painted->color.g == 0U && painted->color.b == 128U);
        const GravityComputedStyle* painted_bef = gravity_css_before_style_for_node(stree, lv, nullptr);
        GRAVITY_TEST_CHECK(painted_bef != nullptr &&
                           painted_bef->color.r == 128U && painted_bef->color.g == 0U && painted_bef->color.b == 128U);
        /* CSSOM pseudo serialization (null pseudo, ::before, ::marker) must expose unvisited blue rgb(0, 0, 204). */
        std::string buf(kCssBufCap, '\0');
        size_t len = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(
                               stree, lv, nullptr, 0U, buf.data(), buf.size(), &len) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(std::string_view(buf.data(), len).find("color: rgb(0, 0, 204);") != std::string_view::npos);
        len = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(
                               stree, lv, "::before", 8U, buf.data(), buf.size(), &len) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(std::string_view(buf.data(), len).find("color: rgb(0, 0, 204);") != std::string_view::npos);
        len = 0U;
        GRAVITY_TEST_CHECK(gravity_css_serialize_pseudo_computed_style(
                               stree, lv, "::marker", 8U, buf.data(), buf.size(), &len) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(std::string_view(buf.data(), len).find("color: rgb(0, 0, 204);") != std::string_view::npos);
    }

    /* 2. StyleShareCache soundness (> 512 elements triggers parallel pre-match + style sharing):
     *    - `background-color: inherit` under distinct parent backgrounds
     *    - deferred `calc(50% - 10px)` preserved across shared siblings
     *    - inherited `text-indent` and `word-break` tracked in InheritedExtSnapshot
     *    - distinct `container-type: inline-size` containers do not share `cqw` styles. */
    {
        constexpr size_t kFillerSpanCount = 560U;
        std::string html;
        html.reserve(12000U);
        html += "<!DOCTYPE html><html><head><style>"
                ".inhbg{background-color:inherit;}"
                ".dcalc{width:calc(50% - 10px);height:10px;}"
                ".txtp{margin:0;}"
                ".cqbox{width:50cqw;height:10px;}"
                "</style></head><body style='margin:0'>";
        html += "<div style='background:#ff0000'><div id='b1' class='inhbg'></div></div>";
        html += "<div style='background:#00ff00'><div id='b2' class='inhbg'></div></div>";
        html += "<div style='width:200px'><div id='c1' class='dcalc'></div><div id='c2' class='dcalc'></div></div>";
        html += "<div style='text-indent:20px;word-break:normal'><p id='t1' class='txtp'>a</p></div>";
        html += "<div style='text-indent:40px;word-break:break-all'><p id='t2' class='txtp'>b</p></div>";
        html += "<div style='container-type:inline-size;width:200px'><div id='q1' class='cqbox'></div></div>";
        html += "<div style='container-type:inline-size;width:400px'><div id='q2' class='cqbox'></div></div>";
        for (size_t i = 0U; i < kFillerSpanCount; ++i) {
            html += "<span>x</span>";
        }
        html += "</body></html>";

        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kSmallVpW;
        cfg.viewport_height = kSmallVpH;
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        GRAVITY_TEST_CHECK(page.load_html(html, "https://styleshare-audit.test/") == GRAVITY_OK);
        const GravityStyleTree* st = gravity_page_styles(page.handle());
        const GravityLayoutTree* lt = gravity_page_layout(page.handle());
        GRAVITY_TEST_CHECK(st != nullptr && lt != nullptr);

        const GravityNodeId b1 = gravity_page_query_selector(page.handle(), "#b1", 3U);
        const GravityNodeId b2 = gravity_page_query_selector(page.handle(), "#b2", 3U);
        const GravityComputedStyle* sb1 = gravity_css_style_for_node(st, b1);
        const GravityComputedStyle* sb2 = gravity_css_style_for_node(st, b2);
        GRAVITY_TEST_CHECK(sb1 != nullptr && sb1->background_color.r == 0xFFU && sb1->background_color.g == 0x00U);
        GRAVITY_TEST_CHECK(sb2 != nullptr && sb2->background_color.r == 0x00U && sb2->background_color.g == 0xFFU);

        const GravityNodeId c1 = gravity_page_query_selector(page.handle(), "#c1", 3U);
        const GravityNodeId c2 = gravity_page_query_selector(page.handle(), "#c2", 3U);
        GravityLayoutBoxView vc1{}, vc2{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, c1), &vc1));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, c2), &vc2));
        GRAVITY_TEST_CHECK(std::fabs(vc1.border_box.width - 90.0F) < 0.5F);
        GRAVITY_TEST_CHECK(std::fabs(vc2.border_box.width - 90.0F) < 0.5F);

        const GravityNodeId t1 = gravity_page_query_selector(page.handle(), "#t1", 3U);
        const GravityNodeId t2 = gravity_page_query_selector(page.handle(), "#t2", 3U);
        const GravityComputedStyleExt* et1 = gravity_css_style_ext_for_node(st, t1);
        const GravityComputedStyleExt* et2 = gravity_css_style_ext_for_node(st, t2);
        GRAVITY_TEST_CHECK(et1 != nullptr && et2 != nullptr);
        GRAVITY_TEST_CHECK(std::fabs(et1->text_indent.value - 20.0F) < 0.5F);
        GRAVITY_TEST_CHECK(std::fabs(et2->text_indent.value - 40.0F) < 0.5F);
        GRAVITY_TEST_CHECK(et1->word_break == GRAVITY_WORD_BREAK_NORMAL);
        GRAVITY_TEST_CHECK(et2->word_break == GRAVITY_WORD_BREAK_BREAK_ALL);

        const GravityNodeId q1 = gravity_page_query_selector(page.handle(), "#q1", 3U);
        const GravityNodeId q2 = gravity_page_query_selector(page.handle(), "#q2", 3U);
        GravityLayoutBoxView vq1{}, vq2{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, q1), &vq1));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt, gravity_layout_box_for_node(lt, q2), &vq2));
        GRAVITY_TEST_CHECK(std::fabs(vq1.border_box.width - 100.0F) < 0.5F);
        GRAVITY_TEST_CHECK(std::fabs(vq2.border_box.width - 200.0F) < 0.5F);
    }

#ifdef GRAVITY_HAVE_QUICKJS
    auto get_attr_by_name = [](const GravityDocument* doc, GravityNodeId nid,
                               std::string_view wanted, std::string& out) -> bool {
        if (doc == nullptr || nid == GRAVITY_NODE_INVALID) return false;
        const size_t ac = gravity_dom_element_attr_count(doc, nid);
        for (size_t i = 0U; i < ac; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, nid, i, &av) &&
                av.name_str.data != nullptr &&
                std::string_view(av.name_str.data, av.name_str.length) == wanted) {
                out.assign(av.value.data != nullptr ? av.value.data : "", av.value.length);
                return true;
            }
        }
        return false;
    };

    /* 3. CORS / RFC 9110 method token validation: JS cannot forge media-sniff method or bypass CORS. */
    {
        GravityTransportPort secret_port{};
        secret_port.execute = [](const GravityTransportRequest* req,
                                 GravityTransportResponse* out_resp,
                                 void*) -> GravityStatus {
            if (req == nullptr || out_resp == nullptr) return GRAVITY_ERR_INVALID_ARG;
            static GravityHttpHeaderView kHdr = {
                GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/plain", 10U}};
            static uint8_t kSecret[] = {'T', 'O', 'P', '_', 'S', 'E', 'C', 'R', 'E', 'T'};
            std::memset(out_resp, 0, sizeof(*out_resp));
            out_resp->status_code = static_cast<uint16_t>(GRAVITY_HTTP_STATUS_OK);
            out_resp->headers = &kHdr;
            out_resp->header_count = 1U;
            out_resp->body = kSecret;
            out_resp->body_len = sizeof(kSecret);
            return GRAVITY_OK;
        };
        GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
        gravity::QuickJsRuntime qjs(&qcfg);
        GRAVITY_TEST_CHECK(qjs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kSmallVpW;
        cfg.viewport_height = kSmallVpH;
        cfg.enable_scripting = true;
        cfg.script_port = qjs.port();
        cfg.transport = secret_port;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kCorsHtml =
            "<!DOCTYPE html><html><body><div id='out'></div><script>"
            "var r = [];"
            "try { var x1 = new XMLHttpRequest(); x1.open('\\x1FMEDIA-SNIFF', 'https://evil.example/secret', false); r.push('ctrl-open-ok'); }"
            "catch (e) { r.push('ctrl:' + e.name); }"
            "try { var x2 = new XMLHttpRequest(); x2.open('GET-SNIFF', 'https://evil.example/secret', false); x2.send(); r.push('sniff-body:' + x2.responseText); }"
            "catch (e) { r.push('sniff-err:' + e.name); }"
            "var sf = (typeof _gravitySyncFetch === 'function') ? _gravitySyncFetch('\\x1FMEDIA-SNIFF', 'https://evil.example/secret') : null;"
            "r.push('sync:' + (sf === null ? 'null' : 'leaked'));"
            "fetch('https://evil.example/secret', {method: '\\x1FMEDIA-SNIFF'}).then("
            "  function() { document.getElementById('out').setAttribute('data-f', 'ok'); },"
            "  function(e) { document.getElementById('out').setAttribute('data-f', e.name); }"
            ");"
            "document.getElementById('out').setAttribute('data-r', r.join('|'));"
            "</script></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kCorsHtml, "https://origin.example/") == GRAVITY_OK);
        const GravityDocument* doc = gravity_page_document(page.handle());
        const GravityNodeId out_n = gravity_page_query_selector(page.handle(), "#out", 4U);
        GRAVITY_TEST_CHECK(out_n != GRAVITY_NODE_INVALID);
        std::string dr, df;
        GRAVITY_TEST_CHECK(get_attr_by_name(doc, out_n, "data-r", dr));
        GRAVITY_TEST_CHECK(dr.find("ctrl:SyntaxError") != std::string::npos);
        GRAVITY_TEST_CHECK(dr.find("TOP_SECRET") == std::string::npos);
        GRAVITY_TEST_CHECK(dr.find("sync:null") != std::string::npos);
        GRAVITY_TEST_CHECK(get_attr_by_name(doc, out_n, "data-f", df));
        GRAVITY_TEST_CHECK(df == "TypeError");
    }

    /* 4. QSA detached DocumentFragment #id descendant, Quirks Mode ASCII CI, and invalid selector SyntaxError. */
    {
        GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
        gravity::QuickJsRuntime qjs(&qcfg);
        GRAVITY_TEST_CHECK(qjs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kSmallVpW;
        cfg.viewport_height = kSmallVpH;
        cfg.enable_scripting = true;
        cfg.script_port = qjs.port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        /* Intentionally omit DOCTYPE to enter Quirks Mode. */
        constexpr std::string_view kQsaQuirksHtml =
            "<html><body>"
            "<div id='x'><span id='doc-s'></span></div>"
            "<div id='CaseId' class='CaseCls'></div>"
            "<div id='res'></div><script>"
            "var frag = document.createDocumentFragment();"
            "var d = document.createElement('div'); d.id = 'x';"
            "var sp = document.createElement('span'); sp.id = 'frag-s';"
            "d.appendChild(sp); frag.appendChild(d);"
            "var fq = frag.querySelectorAll('#x span');"
            "var qid = document.querySelector('#caseid');"
            "var qcls = document.querySelector('.casecls');"
            "var bad = ['#-','.-','[-]','[-1]'];"
            "var errs = 0;"
            "for (var i = 0; i < bad.length; ++i) {"
            "  try { document.querySelectorAll(bad[i]); } catch (e) { if (e.name === 'SyntaxError') ++errs; }"
            "}"
            "document.getElementById('res').setAttribute('data-ok', "
            "  (fq.length === 1 && fq[0].id === 'frag-s' && qid && qid.id === 'CaseId' && qcls && qcls.id === 'CaseId' && errs === 4) ? '1' : '0');"
            "</script></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kQsaQuirksHtml, "https://qsa-audit.test/") == GRAVITY_OK);
        const GravityDocument* doc = gravity_page_document(page.handle());
        const GravityNodeId res_n = gravity_page_query_selector(page.handle(), "#res", 4U);
        GRAVITY_TEST_CHECK(res_n != GRAVITY_NODE_INVALID);
        std::string ok_str;
        GRAVITY_TEST_CHECK(get_attr_by_name(doc, res_n, "data-ok", ok_str) && ok_str == "1");
    }
#endif
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1f_net_font_perf_smoke);
#ifdef GRAVITY_HAVE_NET_CURL
    GRAVITY_RUN_TEST(test_w1f_loopback_keepalive_pool_and_http_cache);
#endif
    GRAVITY_RUN_TEST(test_w1f_hpack_dynamic_table_and_lru_cache);
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    GRAVITY_RUN_TEST(test_w1f_gpos_mark_to_base_and_cursive_shaping);
    GRAVITY_RUN_TEST(test_w1f_subpixel_4phase_glyph_cache_and_baseline);
    GRAVITY_RUN_TEST(test_w1f_lanczos3_and_mitchell_resampling);
#endif
    GRAVITY_RUN_TEST(test_w1f_incremental_relayout_bitexact_equivalence);
    GRAVITY_RUN_TEST(test_w1f_data_uri_fragment_cli_snapshot_and_seed_random);
    GRAVITY_RUN_TEST(test_w2_subpixel_wiring_kerning_and_rfc9111_cache);
    GRAVITY_RUN_TEST(test_w2_layout_multipass_inter_ls_neg_y_bfc_and_shadow_svg);
    GRAVITY_RUN_TEST(test_w2_audit_cors_visited_style_share_and_qsa);
    GRAVITY_TEST_SUMMARY();
}
