#include "data/GoogleSheetsFetcher.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif

namespace fiskal::data {

namespace {

bool hasControlChars(std::string_view s) noexcept {
    for (unsigned char ch : s) {
        if (ch < 0x20u || ch == 0x7Fu) return true;
    }
    return false;
}

std::string extractGid(std::string_view url) {
    size_t search_from = 0;
    while (search_from < url.size()) {
        const size_t pos = url.find("gid=", search_from);
        if (pos == std::string_view::npos) return "0";
        const bool delimited = (pos == 0) || url[pos - 1] == '?' || url[pos - 1] == '&' || url[pos - 1] == '#';
        if (!delimited) {
            search_from = pos + 4;
            continue;
        }
        size_t p = pos + 4;
        std::string gid;
        while (p < url.size() && std::isdigit(static_cast<unsigned char>(url[p]))) {
            gid.push_back(url[p++]);
        }
        if (!gid.empty()) return gid;
        search_from = p;
    }
    return "0";
}

bool looksLikeHtmlLoginPage(std::string_view body) {
    const std::string lower = toLowerAscii(body.substr(0, std::min<size_t>(body.size(), 1024)));
    return lower.find("<!doctype html") != std::string::npos ||
           lower.find("<html") != std::string::npos ||
           lower.find("accounts.google.com") != std::string::npos;
}

struct HttpResponse {
    int status_code = 0;
    std::string body;
    std::string error;
};

#ifdef _WIN32
std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

HttpResponse httpGetWinHttp(const std::string& url, int timeout_ms) {
    HttpResponse resp;
    const std::wstring wurl = utf8ToWide(url);

    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &parts)) {
        resp.error = "Invalid URL format. Please provide a valid https:// Google Sheets URL.";
        return resp;
    }

    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path_and_query(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength > 0) {
        path_and_query.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    if (path_and_query.empty()) {
        path_and_query = L"/";
    }

    HINTERNET session = WinHttpOpen(
        L"FiskalsAnalysisTool/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session) {
        resp.error = "Failed to initialize WinHTTP session.";
        return resp;
    }

    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        resp.error = "Network connection failed (check internet connectivity or firewall).";
        return resp;
    }

    const DWORD flags = (parts.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(
        connect, L"GET", path_and_query.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        resp.error = "Failed to create HTTP request.";
        return resp;
    }

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        const DWORD err_code = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        if (err_code == ERROR_WINHTTP_NAME_NOT_RESOLVED ||
            err_code == ERROR_WINHTTP_CANNOT_CONNECT) {
            resp.error = "Offline or unable to reach remote host (DNS/connect error).";
        } else if (err_code == ERROR_WINHTTP_TIMEOUT) {
            resp.error = "HTTPS request timed out while downloading sheet.";
        } else {
            resp.error = "HTTPS request failed (WinHTTP error " + std::to_string(err_code) + ").";
        }
        return resp;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &status_size, WINHTTP_NO_HEADER_INDEX);
    resp.status_code = static_cast<int>(status);

    static constexpr size_t kMaxBytes = 64 * 1024 * 1024;
    DWORD avail = 0;
    while (true) {
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            resp.error = "HTTPS download interrupted (WinHTTP error " + std::to_string(GetLastError()) + ").";
            break;
        }
        if (avail == 0) break;

        while (avail > 0) {
            const size_t remaining = (resp.body.size() < kMaxBytes) ? (kMaxBytes - resp.body.size()) : 0;
            if (remaining == 0) {
                resp.error = "Remote file exceeded 64 MB safety limit.";
                avail = 0;
                break;
            }
            const DWORD to_read = static_cast<DWORD>(std::min<size_t>({static_cast<size_t>(avail), 65536u, remaining + 1}));
            std::string chunk(to_read, '\0');
            DWORD read_bytes = 0;
            if (!WinHttpReadData(request, chunk.data(), to_read, &read_bytes)) {
                resp.error = "HTTPS read failed (WinHTTP error " + std::to_string(GetLastError()) + ").";
                avail = 0;
                break;
            }
            if (read_bytes == 0) {
                avail = 0;
                break;
            }
            if (resp.body.size() + read_bytes > kMaxBytes) {
                resp.error = "Remote file exceeded 64 MB safety limit.";
                avail = 0;
                break;
            }
            resp.body.append(chunk.data(), read_bytes);
            avail = (read_bytes < avail) ? (avail - read_bytes) : 0;
        }
        if (!resp.error.empty()) break;
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return resp;
}
#else
size_t curlWriteCallback(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    const size_t bytes = size * nmemb;
    if (out->size() + bytes > 64 * 1024 * 1024) return 0;
    out->append(ptr, bytes);
    return bytes;
}

HttpResponse httpGetCurl(const std::string& url, int timeout_ms) {
    HttpResponse resp;
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.error = "Failed to initialize libcurl.";
        return resp;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
#ifdef CURLOPT_REDIR_PROTOCOLS_STR
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#elif defined(CURLOPT_REDIR_PROTOCOLS)
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "FiskalsAnalysisTool/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        resp.error = std::string("Network fetch failed: ") + curl_easy_strerror(rc);
    } else {
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        resp.status_code = static_cast<int>(code);
    }
    curl_easy_cleanup(curl);
    return resp;
}
#endif

} // namespace

std::string rewriteGoogleSheetsUrl(std::string_view input_url) {
    std::string url = trimWhitespace(input_url);
    if (url.empty() || hasControlChars(url)) return url;

    const std::string lower = toLowerAscii(url);
    size_t host_start = 0;
    if (lower.rfind("https://", 0) == 0) host_start = 8;
    else if (lower.rfind("http://", 0) == 0) host_start = 7;

    const std::string marker = "docs.google.com/spreadsheets/d/";
    if (lower.compare(host_start, marker.size(), marker) != 0) {
        return url;
    }

    // Already a published CSV export URL
    if (lower.find("/pub?") != std::string::npos && lower.find("output=csv") != std::string::npos) {
        return url;
    }

    const size_t id_start = host_start + marker.size();
    // Skip "/d/e/" published IDs if not already output=csv
    if (url.substr(id_start, 2) == "e/") {
        return url;
    }

    size_t id_end = url.find_first_of("/?#", id_start);
    if (id_end == std::string::npos) {
        id_end = url.size();
    }
    const std::string sheet_id = url.substr(id_start, id_end - id_start);
    if (sheet_id.empty()) {
        return url;
    }
    for (unsigned char ch : sheet_id) {
        if (!std::isalnum(ch) && ch != '_' && ch != '-') {
            return url;
        }
    }

    const std::string gid = extractGid(url);
    return "https://docs.google.com/spreadsheets/d/" + sheet_id + "/export?format=csv&gid=" + gid;
}

LoadResult fetchGoogleSheetOrUrl(std::string_view input_url, int timeout_ms) {
    LoadResult result;
    const std::string trimmed = trimWhitespace(input_url);
    if (trimmed.empty()) {
        result.error = "Please enter a Google Sheets or CSV URL.";
        return result;
    }
    if (hasControlChars(trimmed)) {
        result.error = "URL contains invalid control characters.";
        return result;
    }

    const std::string fetch_url = rewriteGoogleSheetsUrl(trimmed);
    const std::string lower_url = toLowerAscii(fetch_url);
    if (lower_url.rfind("https://", 0) != 0 && lower_url.rfind("http://", 0) != 0) {
        result.error = "URL must start with https:// or http://.";
        return result;
    }

#ifdef _WIN32
    const HttpResponse resp = httpGetWinHttp(fetch_url, timeout_ms);
#else
    const HttpResponse resp = httpGetCurl(fetch_url, timeout_ms);
#endif

    if (!resp.error.empty()) {
        result.error = resp.error;
        return result;
    }

    if (resp.status_code == 401 || resp.status_code == 403) {
        result.error = "Access denied (HTTP " + std::to_string(resp.status_code) +
                       "). Ensure the Google Sheet sharing setting is 'Anyone with the link can view'.";
        return result;
    }
    if (resp.status_code == 404) {
        result.error = "Sheet not found (HTTP 404). Verify the URL and sheet GID.";
        return result;
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        result.error = "HTTP request returned status " + std::to_string(resp.status_code) + ".";
        return result;
    }

    if (looksLikeHtmlLoginPage(resp.body)) {
        result.error = "Received an HTML sign-in page instead of CSV data. "
                       "Set the Google Sheet to public ('Anyone with the link can view') and retry.";
        return result;
    }

    const std::string source_label = (lower_url.find("docs.google.com") != std::string::npos)
                                         ? "Google Sheet"
                                         : "Remote URL";

    size_t first_non_ws = 0;
    if (resp.body.size() >= 3 &&
        static_cast<unsigned char>(resp.body[0]) == 0xEF &&
        static_cast<unsigned char>(resp.body[1]) == 0xBB &&
        static_cast<unsigned char>(resp.body[2]) == 0xBF) {
        first_non_ws = 3;
    }
    while (first_non_ws < resp.body.size() &&
           std::isspace(static_cast<unsigned char>(resp.body[first_non_ws]))) {
        ++first_non_ws;
    }
    const bool looks_json = (lower_url.find(".json") != std::string::npos) ||
                            (first_non_ws < resp.body.size() &&
                             (resp.body[first_non_ws] == '[' || resp.body[first_non_ws] == '{'));
    if (looks_json) {
        result = parseJsonText(resp.body, source_label);
    } else {
        result = parseDelimitedText(resp.body, source_label);
    }

    if (result.ok()) {
        result.workbook.source_path = fetch_url;
    }
    return result;
}

} // namespace fiskal::data
