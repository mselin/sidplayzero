// SPDX-License-Identifier: GPL-3.0-or-later
// The real HttpClient, by libcurl (SPEC-150). The rules it keeps are in the header.
//
// libcurl is told the rules, and keeps most of them. What it does not decide, whether the bytes that arrive are the
// bytes that were asked for, is decided here, as they come in. That matters most when a download is taken up again:
// a server that sends the wrong part of a file would otherwise spoil what is there already.
//
// A file that is written here is not finished until the caller says so. This leaves what it wrote, whatever the
// outcome: the caller has given it a temporary name, and knows whether the rest is worth fetching later.
#include "platform/curl_http.h"

#include <curl/curl.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "platform/guarded.h"
#include "spz/text.h"
#include "spz/version.h"

#ifndef SPZ_TEST_HOOKS
#define SPZ_TEST_HOOKS 0
#endif

namespace spz::platform {

namespace {

const long kConnectSeconds = 15;
const long kSlowBytesPerSecond = 1024;
const long kSlowSeconds = 30;
const long kMostRedirects = 5;

void global_init() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

}  // namespace

CurlHttpClient::CurlHttpClient(HttpRules rules) : rules_(std::move(rules)) {
    global_init();
    if (!test_rules_allowed()) rules_ = HttpRules();
}

CurlHttpClient::~CurlHttpClient() = default;

void CurlHttpClient::stop_all() { stopping_.store(true); }

std::string CurlHttpClient::user_agent() { return std::string("SidPlayZero/") + app_version(); }

bool CurlHttpClient::test_rules_allowed() { return SPZ_TEST_HOOKS != 0; }

// ---- Reading what the server says --------------------------------------------------------------------------------

namespace {

// http://127.0.0.1, then a port of digits or nothing, then a path or nothing: the address's host is
// 127.0.0.1 and nothing else. "http://127.0.0.1:x@other.host/" is refused: whatever comes before an `@`
// is a user name, and the host is what follows it.
bool is_loopback_http(const std::string& url) {
    const char prefix[] = "http://127.0.0.1";
    if (!text::starts_with(url, prefix)) return false;
    std::size_t at = sizeof prefix - 1;
    if (at < url.size() && url[at] == ':') {
        ++at;
        while (at < url.size() && url[at] >= '0' && url[at] <= '9') ++at;
    }
    return at == url.size() || url[at] == '/';
}

// A header's name or value: spaces and tabs at the start, and those and the line's end at the end, dropped.
std::string trim(const std::string& text) { return text::trim_start(text::trim_end(text, " \t\r\n")); }

std::uint64_t number(const std::string& text) {
    std::uint64_t value = 0;
    bool any = false;
    for (char c : text) {
        if (c < '0' || c > '9') break;
        value = value * 10 + static_cast<std::uint64_t>(c - '0');
        any = true;
    }
    return any ? value : 0;
}

// A Content-Range of a 206: "bytes FIRST-LAST/TOTAL", TOTAL a number or "*". False for anything else.
bool read_content_range(const std::string& value, std::uint64_t* first, std::uint64_t* last, std::uint64_t* total) {
    const std::string unit = "bytes ";
    if (text::ascii_lower(value.substr(0, unit.size())) != unit) return false;
    const std::string range = trim(value.substr(unit.size()));
    const std::size_t dash = range.find('-');
    const std::size_t slash = range.find('/');
    if (dash == std::string::npos || slash == std::string::npos || dash == 0 || slash < dash + 2) return false;
    const auto digits = [](const std::string& text) {
        return !text.empty() && text.size() <= 19 && text.find_first_not_of("0123456789") == std::string::npos;
    };
    const std::string a = range.substr(0, dash), b = range.substr(dash + 1, slash - dash - 1), c = range.substr(slash + 1);
    if (!digits(a) || !digits(b) || !(c == "*" || digits(c))) return false;
    *first = number(a);
    *last = number(b);
    *total = c == "*" ? 0 : number(c);
    return *first <= *last && (*total == 0 || *last < *total);
}

// ---- Receiving an answer -----------------------------------------------------------------------------------------

// What a failed open() or write() means, by errno.
HttpFailure write_failure_now() {
    return errno == ENOSPC || errno == EDQUOT ? HttpFailure::CardFull : HttpFailure::CannotWrite;
}

// One request while it runs: what libcurl's callbacks are given, and gather.
struct Transfer {
    const HttpRequest* request = nullptr;
    const HttpClient::Progress* progress = nullptr;
    const std::atomic<bool>* stopping = nullptr;
    CURL* curl = nullptr;
    int fd = -1;
    bool opened = false;           // the first byte of a file has come, and its file was opened, or could not be
    bool resumed = false;          // the answer is the rest of a file
    std::uint64_t written = 0;
    HttpFailure write_failure = HttpFailure::None;
    std::string etag, last_modified;
    std::uint64_t content_length = 0, range_total = 0;
    std::uint64_t range_first = 0, range_last = 0;
    bool range_given = false;      // a Content-Range this answer gave, read as SPEC-150's check needs
    bool bad_answer = false;       // a 206 that is not the rest of the file asked for: nothing of it is kept
    bool cancelled = false;

    std::uint64_t offset() const { return resumed ? request->resume_from : 0; }

    static std::size_t header(char* data, std::size_t size, std::size_t count, void* user) {
        auto* self = static_cast<Transfer*>(user);
        const std::string line(data, size * count);
        if (text::starts_with(line, "HTTP/")) {   // a new answer, after a redirect: forget the last one's
            self->etag.clear();
            self->last_modified.clear();
            self->content_length = 0;
            self->range_total = 0;
            self->range_given = false;
            return size * count;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) return size * count;
        const std::string name = text::ascii_lower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));
        if (name == "etag") {
            self->etag = value;
        } else if (name == "last-modified") {
            self->last_modified = value;
        } else if (name == "content-length") {
            self->content_length = number(value);
        } else if (name == "content-range") {
            self->range_given = read_content_range(value, &self->range_first, &self->range_last, &self->range_total);
        }
        return size * count;
    }

    // Opens the file for the first bytes of an answer. A 206 is kept only as the rest of the file from the byte
    // asked for: to a request that asked for no range, or starting anywhere else, it would put the wrong bytes in
    // the file.
    bool open_file(long status) {
        const bool from_there = range_given && request->resume_from > 0 && range_first == request->resume_from;
        bad_answer = status == 206 && !from_there;
        if (bad_answer) return false;
        resumed = status == 206;
        const int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (resumed ? O_APPEND : O_TRUNC);
        fd = ::open(request->to_path.c_str(), flags, 0644);
        opened = true;
        if (fd < 0) write_failure = write_failure_now();
        return fd >= 0;
    }

    bool write_all(const char* data, std::size_t size) {
        std::size_t done = 0;
        while (done < size) {
            const ssize_t put = ::write(fd, data + done, size - done);
            if (put < 0 && errno == EINTR) continue;
            if (put < 0) {
                write_failure = write_failure_now();
                return false;
            }
            done += static_cast<std::size_t>(put);
        }
        written += size;
        return true;
    }

    // Any return but the number of bytes given stops the transfer.
    static std::size_t body(char* data, std::size_t size, std::size_t count, void* user) {
        auto* self = static_cast<Transfer*>(user);
        const std::size_t bytes = size * count;
        long status = 0;
        curl_easy_getinfo(self->curl, CURLINFO_RESPONSE_CODE, &status);
        if (status != 200 && status != 206) return bytes;   // a page about an error is not the file
        if (!self->opened && !self->open_file(status)) return 0;
        if (self->fd < 0) return 0;
        // The limit is on the whole file, with what was there before; what fits is still written.
        const std::uint64_t limit = self->request->limit_bytes, before = self->offset() + self->written;
        const bool over = limit > 0 && before + bytes > limit;
        const std::size_t take = over ? static_cast<std::size_t>(limit - std::min(limit, before)) : bytes;
        if (!self->write_all(data, take)) return 0;
        if (over) self->write_failure = HttpFailure::TooLarge;
        return over ? 0 : bytes;
    }

    static int info(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        auto* self = static_cast<Transfer*>(user);
        if (self->stopping->load()) {
            self->cancelled = true;
            return 1;
        }
        if (*self->progress && self->opened) {
            // The whole file's size: from Content-Range for the rest of a file, else from Content-Length.
            const std::uint64_t total = self->resumed ? self->range_total : self->content_length;
            if (!(*self->progress)(self->offset() + self->written, total)) {
                self->cancelled = true;
                return 1;
            }
        }
        return 0;
    }

    // What libcurl calls: C frames, which nothing may be thrown through (A8). A callback that throws stops
    // the transfer, which then fails.
    static std::size_t guarded_header(char* data, std::size_t size, std::size_t count, void* user) noexcept {
        return run_guarded_or<std::size_t>("a header of a download", 0, [&] { return header(data, size, count, user); });
    }
    static std::size_t guarded_body(char* data, std::size_t size, std::size_t count, void* user) noexcept {
        return run_guarded_or<std::size_t>("a download's data", 0, [&] { return body(data, size, count, user); });
    }
    static int guarded_info(void* user, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) noexcept {
        return run_guarded_or<int>("a download's progress", 1, [&] { return info(user, a, b, c, d); });
    }
};

// ---- Asking ------------------------------------------------------------------------------------------------------

// The rules of SPEC-150 that libcurl keeps.
void set_rules(CURL* curl, const HttpRequest& request, const HttpRules& rules, bool loopback) {
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, loopback ? "http" : "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, kMostRedirects);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    if (!rules.extra_authority.empty()) {
        // The test's authority, beside the system's own.
        curl_easy_setopt(curl, CURLOPT_CAINFO, rules.extra_authority.c_str());
        curl_easy_setopt(curl, CURLOPT_CAPATH, "/etc/ssl/certs");
    }
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kConnectSeconds);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, kSlowBytesPerSecond);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, kSlowSeconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, CurlHttpClient::user_agent().c_str());   // libcurl keeps a copy
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED));
    if (request.limit_bytes > 0) {
        curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(request.limit_bytes));
    }
}

void set_callbacks(CURL* curl, Transfer* transfer) {
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &Transfer::guarded_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &Transfer::guarded_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &Transfer::guarded_info);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, transfer);
}

// Asks for the rest of a file, and only of the same file: the server answers with all of it if the file has changed.
// The list is the caller's to free, after the request; nullptr if there is none.
curl_slist* set_range(CURL* curl, const HttpRequest& request) {
    if (request.resume_from == 0) return nullptr;
    curl_easy_setopt(curl, CURLOPT_RANGE, (std::to_string(request.resume_from) + "-").c_str());
    const std::string& condition = !request.if_etag.empty() ? request.if_etag : request.if_last_modified;
    if (condition.empty()) return nullptr;
    curl_slist* headers = curl_slist_append(nullptr, ("If-Range: " + condition).c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    return headers;
}

// ---- What came of it ---------------------------------------------------------------------------------------------

HttpFailure failure_of(CURLcode code) {
    switch (code) {
        case CURLE_OK: return HttpFailure::None;
        case CURLE_UNSUPPORTED_PROTOCOL:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_SSL_INVALIDCERTSTATUS:
        case CURLE_USE_SSL_FAILED:
            return HttpFailure::Tls;
        case CURLE_FILESIZE_EXCEEDED: return HttpFailure::TooLarge;
        case CURLE_ABORTED_BY_CALLBACK: return HttpFailure::Cancelled;
        default: return HttpFailure::Network;
    }
}

// Whether a 206 brought the file to its end: it ends where its Content-Range said, and the file is then whole.
bool rest_is_whole(const Transfer& transfer) {
    return transfer.opened && transfer.offset() + transfer.written == transfer.range_last + 1 &&
           (transfer.range_total == 0 || transfer.range_last + 1 == transfer.range_total);
}

// What this side found comes before what libcurl says: a callback that stops the transfer is an error to libcurl,
// and the reason is known here.
HttpFailure judge(const Transfer& transfer, CURLcode code, long status) {
    if (transfer.write_failure != HttpFailure::None) return transfer.write_failure;
    if (transfer.bad_answer) return HttpFailure::Network;   // the server did not answer what was asked
    if (transfer.cancelled) return HttpFailure::Cancelled;
    // The server has said the file is not there. How its page about that ended does not change it: a server may
    // close the connection without TLS's closing message, which newer libcurl reports as a receive error after the
    // status has been read.
    if (status == 404 || status == 410) return HttpFailure::NotFound;
    if (code != CURLE_OK) return failure_of(code);
    if (status != 200 && status != 206) return HttpFailure::Network;
    if (status == 206 && !rest_is_whole(transfer)) return HttpFailure::Network;   // a later request may fetch the rest
    return HttpFailure::None;
}

// A success with an empty body: the file is there, and empty.
HttpFailure make_empty(const std::string& path) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return write_failure_now();
    ::close(fd);
    return HttpFailure::None;
}

HttpResult failed(HttpFailure failure) {
    HttpResult result;
    result.failure = failure;
    return result;
}

}  // namespace

// ---- One request, from beginning to end --------------------------------------------------------------------------

HttpResult CurlHttpClient::fetch(const HttpRequest& request, const Progress& progress) {
    const bool https = text::starts_with(request.url, "https://");
    const bool loopback = rules_.loopback_http && is_loopback_http(request.url);
    if (!https && !loopback) return failed(HttpFailure::Tls);   // refused before anything is sent
    if (stopping_.load()) return failed(HttpFailure::Cancelled);
    CURL* curl = curl_easy_init();
    if (curl == nullptr) return failed(HttpFailure::Network);

    Transfer transfer;
    transfer.request = &request;
    transfer.progress = &progress;
    transfer.stopping = &stopping_;
    transfer.curl = curl;
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
    set_rules(curl, request, rules_, loopback);
    set_callbacks(curl, &transfer);
    curl_slist* headers = set_range(curl, request);

    const CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    if (transfer.fd >= 0) {
        if (::fsync(transfer.fd) != 0 && transfer.write_failure == HttpFailure::None && code == CURLE_OK) {
            transfer.write_failure = HttpFailure::CannotWrite;
        }
        ::close(transfer.fd);
    }

    HttpResult result;
    result.status = static_cast<int>(status);
    result.bytes = transfer.written;
    result.resumed = transfer.resumed;
    result.etag = transfer.etag;
    result.last_modified = transfer.last_modified;
    if (status == 206) result.total = transfer.range_total;
    if (status == 200) result.total = transfer.content_length;
    result.failure = judge(transfer, code, status);
    if (result.failure == HttpFailure::None && !transfer.opened) result.failure = make_empty(request.to_path);
    return result;
}

}  // namespace spz::platform
