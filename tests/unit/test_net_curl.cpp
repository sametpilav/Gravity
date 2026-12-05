#include "gravity/gravity.hpp"
#include "gravity/adapters/net_curl.h"
#include "test_harness.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
using SockHandle = SOCKET;
static constexpr SockHandle kInvalidSock = INVALID_SOCKET;
static void close_sock(SockHandle s) {
    shutdown(s, SD_BOTH);
    closesocket(s);
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using SockHandle = int;
static constexpr SockHandle kInvalidSock = -1;
static void close_sock(SockHandle s) {
    shutdown(s, SHUT_RDWR);
    close(s);
}
#endif

namespace {

#ifdef _WIN32
static void shutdown_sock(SockHandle s) { shutdown(s, SD_BOTH); }
#else
static void shutdown_sock(SockHandle s) { shutdown(s, SHUT_RDWR); }
#endif

static constexpr long kAcceptPollUsec = 20000L;

class LoopbackHttpServer {
public:
    LoopbackHttpServer() = default;
    ~LoopbackHttpServer() { stop(); }

    bool start() {
#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsa_started_ = true;
#endif
        listen_sock_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_sock_ == kInvalidSock) return false;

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
        if (listen(listen_sock_, 8) != 0) return false;

        running_.store(true);
        worker_ = std::thread([this]() { serve_loop(); });
        return true;
    }

    uint16_t port() const noexcept { return port_; }

    void stop() {
        if (!running_.exchange(false)) return;
        if (listen_sock_ != kInvalidSock) {
            shutdown_sock(listen_sock_);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        if (listen_sock_ != kInvalidSock) {
            close_sock(listen_sock_);
            listen_sock_ = kInvalidSock;
        }
#ifdef _WIN32
        if (wsa_started_) {
            WSACleanup();
            wsa_started_ = false;
        }
#endif
    }

private:
    void serve_loop() {
        while (running_.load()) {
            fd_set rfds{};
            FD_ZERO(&rfds);
            FD_SET(listen_sock_, &rfds);
            timeval tv{};
            tv.tv_usec = kAcceptPollUsec;
            const int ready = select(static_cast<int>(listen_sock_) + 1, &rfds, nullptr, nullptr, &tv);
            if (!running_.load()) break;
            if (ready <= 0) continue;

            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            const SockHandle s = accept(listen_sock_, reinterpret_cast<sockaddr*>(&cli), &clen);
            if (s == kInvalidSock) {
                break;
            }
            std::string raw_req;
            char buf[4096]{};
            for (;;) {
                const int n = recv(s, buf, sizeof(buf), 0);
                if (n <= 0) break;
                raw_req.append(buf, static_cast<size_t>(n));
                const size_t hdr_end = raw_req.find("\r\n\r\n");
                if (hdr_end != std::string::npos) {
                    size_t content_len = 0U;
                    const std::string_view hdrs(raw_req.data(), hdr_end);
                    const size_t cl = hdrs.find("Content-Length:");
                    if (cl != std::string_view::npos) {
                        size_t p = cl + 15U;
                        while (p < hdrs.size() && hdrs[p] == ' ') ++p;
                        while (p < hdrs.size() && hdrs[p] >= '0' && hdrs[p] <= '9') {
                            content_len = content_len * 10U + static_cast<size_t>(hdrs[p] - '0');
                            ++p;
                        }
                    }
                    if (raw_req.size() >= hdr_end + 4U + content_len) {
                        break;
                    }
                }
            }
            if (!raw_req.empty()) {
                const std::string_view req(raw_req);
                std::string resp;
                if (req.starts_with("GET /hello ")) {
                    resp = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain\r\n"
                           "Set-Cookie: sid=curl123; Path=/\r\n"
                           "X-Gravity-Echo: yes\r\n"
                           "Connection: close\r\n"
                           "Content-Length: 19\r\n\r\n"
                           "Hello over real TCP";
                } else if (req.starts_with("GET /redirect ")) {
                    resp = "HTTP/1.1 302 Found\r\n"
                           "Location: /final\r\n"
                           "Connection: close\r\n"
                           "Content-Length: 0\r\n\r\n";
                } else if (req.starts_with("GET /final ")) {
                    resp = "HTTP/1.1 200 OK\r\n"
                           "Content-Type: text/plain\r\n"
                           "Connection: close\r\n"
                           "Content-Length: 16\r\n\r\n"
                           "Followed cleanly";
                } else if (req.starts_with("POST /echo ")) {
                    const size_t body_off = req.find("\r\n\r\n");
                    const std::string body =
                        body_off != std::string_view::npos
                            ? std::string(req.substr(body_off + 4U))
                            : std::string{};
                    resp = "HTTP/1.1 201 Created\r\n"
                           "Content-Type: text/plain\r\n"
                           "Connection: close\r\n"
                           "Content-Length: " +
                           std::to_string(body.size()) + "\r\n\r\n" + body;
                } else if (req.starts_with("GET /large ")) {
                    const std::string payload(2048U, 'Z');
                    resp = "HTTP/1.1 200 OK\r\nContent-Length: " +
                           std::to_string(payload.size()) + "\r\nConnection: close\r\n\r\n" +
                           payload;
                } else if (req.starts_with("GET /page.html ")) {
                    const std::string html =
                        "<!DOCTYPE html><html><head><link rel='stylesheet' href='/app.css'></head>"
                        "<body style='margin:0'><div class='box'>HTTP</div></body></html>";
                    resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                           std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
                } else if (req.starts_with("GET /app.css ")) {
                    const std::string css = ".box { width: 80px; height: 40px; background: #12ab34; }";
                    resp = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                           std::to_string(css.size()) + "\r\nConnection: close\r\n\r\n" + css;
                } else {
                    resp = "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
                }
                send(s, resp.data(), static_cast<int>(resp.size()), 0);
            }
            close_sock(s);
        }
    }

    SockHandle listen_sock_ = kInvalidSock;
    uint16_t port_ = 0U;
    std::atomic<bool> running_{false};
    std::thread worker_;
#ifdef _WIN32
    bool wsa_started_ = false;
#endif
};

int test_net_curl_loopback_http_redirects_post_and_limit() {
    LoopbackHttpServer srv;
    GRAVITY_TEST_CHECK(srv.start());
    const std::string base = "http://127.0.0.1:" + std::to_string(srv.port());

    GravityNetCurlConfig cfg = gravity_net_curl_default_config();
    cfg.max_response_bytes = 1024U;
    GravityNetCurlTransport* curl_tr = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_curl_transport_create(&cfg, &curl_tr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(curl_tr != nullptr);
    const GravityTransportPort port = gravity_net_curl_transport_port(curl_tr);

    /* 1. GET + Cookies + Response headers */
    GravityCookieJar* jar = gravity_net_cookie_jar_create(nullptr);
    GravityHttpRequest* req = nullptr;
    const std::string u_hello = base + "/hello";
    GRAVITY_TEST_CHECK(gravity_net_request_create(
                           GRAVITY_HTTP_GET, u_hello.data(), u_hello.size(), nullptr, &req) ==
                       GRAVITY_OK);
    gravity_net_request_set_session(req, jar, nullptr,
                                    GRAVITY_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN, 5U);
    GravityHttpResponse* resp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == 200U);
    size_t blen = 0U;
    const uint8_t* bptr = gravity_net_response_body(resp, &blen);
    GRAVITY_TEST_CHECK(bptr != nullptr && std::string_view(reinterpret_cast<const char*>(bptr), blen) ==
                                            "Hello over real TCP");
    GravityStrSpan echo_hdr{};
    GRAVITY_TEST_CHECK(gravity_net_response_get_header(resp, "X-Gravity-Echo", 14U, &echo_hdr) &&
                       std::string_view(echo_hdr.data, echo_hdr.length) == "yes");
    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);

    GravityUrl* u_hello_parsed = nullptr;
    GRAVITY_TEST_CHECK(gravity_url_parse(u_hello.data(), u_hello.size(), nullptr, nullptr,
                                         &u_hello_parsed) == GRAVITY_OK);
    GravityOwnedBuffer cookie_hdr{};
    GRAVITY_TEST_CHECK(gravity_net_cookie_jar_format_header(jar, u_hello_parsed, nullptr,
                                                            &cookie_hdr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(cookie_hdr.data),
                                        cookie_hdr.length) == "sid=curl123");
    gravity_owned_buffer_free(&cookie_hdr);
    gravity_url_destroy(u_hello_parsed);
    gravity_net_cookie_jar_destroy(jar);

    /* 1b. POST body echo */
    const std::string u_post = base + "/echo";
    const std::string post_payload = "ping=pong&n=42";
    GRAVITY_TEST_CHECK(gravity_net_request_create(
                           GRAVITY_HTTP_POST, u_post.data(), u_post.size(), nullptr, &req) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) != GRAVITY_ERR_INVALID_ARG);
    if (resp != nullptr) gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);

    GravityUrl* u_post_parsed = nullptr;
    GRAVITY_TEST_CHECK(gravity_url_parse(u_post.data(), u_post.size(), nullptr, nullptr, &u_post_parsed) ==
                       GRAVITY_OK);
    GravityTransportRequest direct_post{};
    direct_post.method = GRAVITY_HTTP_POST;
    direct_post.url = u_post_parsed;
    direct_post.body = reinterpret_cast<const uint8_t*>(post_payload.data());
    direct_post.body_len = post_payload.size();
    GravityTransportResponse direct_resp{};
    GRAVITY_TEST_CHECK(port.execute(&direct_post, &direct_resp, port.user_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(direct_resp.status_code == 201U &&
                       std::string_view(reinterpret_cast<const char*>(direct_resp.body),
                                        direct_resp.body_len) == post_payload);
    if (direct_resp.release != nullptr) direct_resp.release(&direct_resp, direct_resp.release_ctx);
    gravity_url_destroy(u_post_parsed);

    /* 2. Redirect handled cleanly through Gravity's redirect engine */
    const std::string u_redir = base + "/redirect";
    GRAVITY_TEST_CHECK(gravity_net_request_create(
                           GRAVITY_HTTP_GET, u_redir.data(), u_redir.size(), nullptr, &req) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_net_response_status(resp) == 200U);
    bptr = gravity_net_response_body(resp, &blen);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(bptr), blen) ==
                       "Followed cleanly");
    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);

    /* 3. Response size budget protection */
    const std::string u_large = base + "/large";
    GRAVITY_TEST_CHECK(gravity_net_request_create(
                           GRAVITY_HTTP_GET, u_large.data(), u_large.size(), nullptr, &req) ==
                       GRAVITY_OK);
    resp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch(req, &port, nullptr, &resp) == GRAVITY_ERR_BUDGET_EXCEEDED);
    gravity_net_request_destroy(req);

    /* 4. Live GravityPage loading HTML + external CSS over loopback socket! */
    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = 120U;
    pcfg.viewport_height = 80U;
    pcfg.transport = port;
    auto page = gravity::Page::create(&pcfg);
    GRAVITY_TEST_CHECK(page.valid());
    const std::string u_page = base + "/page.html";
    GRAVITY_TEST_CHECK(gravity_page_navigate(page.handle(), u_page.data(), u_page.size()) == GRAVITY_OK);
    size_t fb_len = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
    GRAVITY_TEST_CHECK(px != nullptr);
    const size_t off = (20U * 120U + 40U) * 4U;
    GRAVITY_TEST_CHECK(px[off + 0U] == 0x12U && px[off + 1U] == 0xABU && px[off + 2U] == 0x34U);

    /* 5. Streaming HTTP fetch over real loopback socket */
    GRAVITY_TEST_CHECK(port.execute_stream != nullptr);
    struct StreamAcc { uint16_t status = 0U; std::string data; } sa{};
    GravityHttpStreamCallbacks scbs{};
    scbs.user_ctx = &sa;
    scbs.on_headers = [](uint16_t st_code, const GravityHttpHeaderView*, size_t, void* c) {
        static_cast<StreamAcc*>(c)->status = st_code;
    };
    scbs.on_chunk = [](const uint8_t* b, size_t n, void* c) -> GravityStatus {
        static_cast<StreamAcc*>(c)->data.append(reinterpret_cast<const char*>(b), n);
        return GRAVITY_OK;
    };
    GRAVITY_TEST_CHECK(gravity_net_request_create(
        GRAVITY_HTTP_GET, u_redir.data(), u_redir.size(), nullptr, &req) == GRAVITY_OK);
    resp = nullptr;
    GRAVITY_TEST_CHECK(gravity_net_fetch_stream(req, &port, &scbs, nullptr, &resp) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sa.status == 200U && sa.data == "Followed cleanly");
    gravity_net_response_destroy(resp);
    gravity_net_request_destroy(req);

    gravity_net_curl_transport_destroy(curl_tr);
    return 0;
}

} /* namespace */

int main() {
    std::printf("[test_net_curl] active backend: %s\n", gravity_net_curl_backend_name());
    GRAVITY_RUN_TEST(test_net_curl_loopback_http_redirects_post_and_limit);
    GRAVITY_TEST_SUMMARY();
}
