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

std::string extractGid(std::string_view url) {
    size_t pos = url.find("gid=");
    if (pos == std::string_view::npos) return "0";
    pos += 4;
    std::string gid;
    while (pos < url.size() && std::isdigit(static_cast<unsigned char>(url[pos]))) {
        gid.push_back(url[pos++]);
    }
    return gid.empty() ? "0" : gid;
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

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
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

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(request, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request, chunk.data(), avail, &read_bytes)) {
            break;
        }
        chunk.resize(read_bytes);
        resp.body.append(chunk);
        if (resp.body.size() > 64 * 1024 * 1024) {
            resp.error = "Remote file exceeded 64 MB safety limit.";
            break;
        }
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
    if (url.empty()) return url;

    const std::string lower = toLowerAscii(url);
    const std::string marker = "docs.google.com/spreadsheets/d/";
    const size_t marker_pos = lower.find(marker);
    if (marker_pos == std::string::npos) {
        return url;
    }

    // Already a published CSV export URL
    if (lower.find("/pub?") != std::string::npos && lower.find("output=csv") != std::string::npos) {
        return url;
    }

    const size_t id_start = marker_pos + marker.size();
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

    if (lower_url.find(".json") != std::string::npos ||
        (!resp.body.empty() && (resp.body.front() == '[' || resp.body.front() == '{'))) {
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
