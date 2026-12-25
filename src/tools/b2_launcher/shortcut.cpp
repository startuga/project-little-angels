#include "shortcut.hpp"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <system_error>

namespace b2::launcher {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

class Com {
public:
    Com() : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~Com() {
        if (SUCCEEDED(result_)) CoUninitialize();
    }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;

private:
    HRESULT result_;  // Fails when the thread already uses it in another way, which is fine here
};

bool same_text(const std::wstring& a, const std::wstring& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }

bool opens(const fs::path& shortcut, const fs::path& program) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    wchar_t target[MAX_PATH]{};
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, &link)) || FAILED(link.As(&file)) ||
        FAILED(file->Load(shortcut.c_str(), STGM_READ)) || link->GetPath(target, MAX_PATH, nullptr, 0) != S_OK) {
        return false;
    }
    // The name first: looking for the file of any other shortcut could take long, if it is on a network that is not there
    std::error_code ec;
    return same_text(fs::path(target).filename(), program.filename()) && fs::equivalent(target, program, ec);
}

}  // namespace

fs::path desktop_folder() {
    PWSTR text = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &text))) folder = text;
    CoTaskMemFree(text);
    return folder;
}

fs::path find_shortcut(const fs::path& folder, const fs::path& program) {
    const Com com;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (same_text(it->path().extension(), L".lnk") && opens(it->path(), program)) return it->path();
    }
    return {};
}

fs::path create_shortcut(const fs::path& folder, const fs::path& program, const std::wstring& name) {
    const Com com;
    std::error_code ec;
    fs::path path = folder / (name + L".lnk");
    for (int i = 2; fs::exists(path, ec); ++i) path = folder / (name + L" (" + std::to_wstring(i) + L").lnk");
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, &link)) || FAILED(link.As(&file)) ||
        FAILED(link->SetPath(program.c_str())) || FAILED(link->SetWorkingDirectory(program.parent_path().c_str())) ||
        FAILED(file->Save(path.c_str(), TRUE))) {
        return {};
    }
    return path;
}

}  // namespace b2::launcher
