#include "install/download.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <fstream>
#include <utility>
#include <vector>

namespace b2::install {

namespace fs = std::filesystem;

namespace {

struct Handle {
    HINTERNET handle = nullptr;
    explicit Handle(HINTERNET h) : handle(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (handle) WinHttpCloseHandle(handle);
    }
};

[[noreturn]] void fail(const std::string& host) {
    switch (const DWORD error = GetLastError()) {
        case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        case ERROR_WINHTTP_CANNOT_CONNECT:
        case ERROR_WINHTTP_CONNECTION_ERROR:
        case ERROR_WINHTTP_TIMEOUT:
            throw InstallError("There is no connection to " + host + ". Check the internet connection of this PC and try again.");
        case ERROR_WINHTTP_SECURE_FAILURE:
            throw InstallError("The connection to " + host + " is not secure, so nothing was downloaded. Check the date and the time of this PC.");
        default: throw InstallError("The download from " + host + " did not work, error " + std::to_string(error) + ".");
    }
}

std::string hex_of(const Hash256& hash) {
    std::string text;
    for (const u8 b : hash) {
        text += "0123456789abcdef"[b >> 4];
        text += "0123456789abcdef"[b & 15];
    }
    return text;
}

fs::path system_file(const wchar_t* name) {
    wchar_t folder[MAX_PATH];
    const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
    return fs::path(folder, folder + (length < MAX_PATH ? length : 0)) / name;
}

}  // namespace

void download_file(const RemoteFile& file, const fs::path& destination, const std::function<void(u64)>& progress, const std::function<bool()>& cancelled) {
    const std::wstring url(file.url.begin(), file.url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) throw InstallError("This address cannot be used: " + file.url);
    const std::wstring wide_host(parts.lpszHostName, parts.dwHostNameLength), path(parts.lpszUrlPath, parts.dwUrlPathLength);
    const std::string host = fs::path(wide_host).string();

    const Handle session(WinHttpOpen(L"downloader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.handle) fail(host);
    constexpr int kWait = 10'000;  // In milliseconds. Also the longest that it takes to stop.
    WinHttpSetTimeouts(session.handle, kWait, kWait, kWait, kWait);
    const Handle connection(WinHttpConnect(session.handle, wide_host.c_str(), parts.nPort, 0));
    if (!connection.handle) fail(host);
    const Handle request(WinHttpOpenRequest(connection.handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.handle || !WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.handle, nullptr)) {
        fail(host);
    }
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
        fail(host);
    }
    if (status != HTTP_STATUS_OK) {
        throw InstallError(host + " does not have the file now (answer " + std::to_string(status) + "). Try again later, or with a newer version of this launcher.");
    }

    std::vector<u8> data(file.size + 1);  // One more, to see when it is longer
    for (usize done = 0;;) {
        if (cancelled()) throw InstallCancelled();
        DWORD read = 0;
        const usize wanted = std::min<usize>(data.size() - done, usize{64} << 10);
        if (!WinHttpReadData(request.handle, data.data() + done, static_cast<DWORD>(wanted), &read)) fail(host);
        done += read;
        progress(std::min<u64>(done, file.size));
        if (read != 0 && done < data.size()) continue;
        if (done < file.size) throw InstallError("The connection to " + host + " ended before the file was complete. Try again.");
        data.resize(done);
        break;
    }
    write_checked(file, data, destination);
}

void write_checked(const RemoteFile& file, std::span<const u8> data, const fs::path& destination) {
    if (data.size() != file.size || hex_of(sha256(data)) != file.sha256) {
        throw InstallError("What was downloaded is not the expected file, so it was not kept. Try again later, or with a newer version of this launcher.");
    }
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    fs::path part = destination;
    part += ".part";
    std::ofstream out(part, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out || !MoveFileExW(part.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(part, ec);
        throw InstallError("Could not write " + destination.string() + ". Is the game still open, or the disk full?");
    }
}

bool has_visual_cpp() {
    constexpr DWORD kNeeded = MAKELONG(40, 14);  // 14.40
    std::error_code ec;
    if (!fs::exists(system_file(L"vcruntime140.dll"), ec) || !fs::exists(system_file(L"vcruntime140_1.dll"), ec)) return false;
    const fs::path library = system_file(L"msvcp140.dll");
    std::vector<u8> data(GetFileVersionInfoSizeW(library.c_str(), nullptr));
    if (data.empty() || !GetFileVersionInfoW(library.c_str(), 0, static_cast<DWORD>(data.size()), data.data())) return false;
    void* found = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", &found, &length) || length < sizeof(VS_FIXEDFILEINFO)) return false;
    return static_cast<const VS_FIXEDFILEINFO*>(found)->dwFileVersionMS >= kNeeded;
}

}  // namespace b2::install
