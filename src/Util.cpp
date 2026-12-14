#include "Util.h"
#include <shlwapi.h>
#include <chrono>

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

std::string FormatTime(double sec) {
    if (!(sec > 0) || !std::isfinite(sec)) sec = 0;
    long long t = (long long)(sec + 0.5);
    long long h = t / 3600, m = (t / 60) % 60, s = t % 60;
    char buf[32];
    snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld", h, m, s);
    return buf;
}

std::string FormatTimeFile(double sec) {
    if (!(sec > 0) || !std::isfinite(sec)) sec = 0;
    long long ms = (long long)(sec * 1000.0 + 0.5);
    long long h = ms / 3600000, m = (ms / 60000) % 60, s = (ms / 1000) % 60, f = ms % 1000;
    char buf[40];
    snprintf(buf, sizeof buf, "%02lld-%02lld-%02lld.%03lld", h, m, s, f);
    return buf;
}

std::wstring DirOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    if (p == std::wstring::npos) return L".";
    return path.substr(0, p);
}

std::wstring StemOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    std::wstring name = (p == std::wstring::npos) ? path : path.substr(p + 1);
    size_t d = name.find_last_of(L'.');
    if (d == std::wstring::npos || d == 0) return name;
    return name.substr(0, d);
}

std::wstring ExtOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    std::wstring name = (p == std::wstring::npos) ? path : path.substr(p + 1);
    size_t d = name.find_last_of(L'.');
    if (d == std::wstring::npos) return L"";
    std::wstring e = name.substr(d);
    for (auto& c : e) c = (wchar_t)towlower(c);
    return e;
}

static const wchar_t* const kExts[] = {
    L".mp4", L".mkv", L".avi", L".mov", L".webm", L".flv", L".wmv",
    L".m4v", L".ts", L".m2ts", L".mpg", L".mpeg", L".3gp", L".ogv",
    L".rmvb", L".rm", L".vob", L".asf", L".divx", L".f4v", L".mts"
};

const std::vector<std::wstring>& VideoExtList() {
    static const std::vector<std::wstring> v = [] {
        std::vector<std::wstring> o;
        for (auto* e : kExts) o.emplace_back(e);
        return o;
    }();
    return v;
}

static bool IsVideoExt(const std::wstring& ext) {
    for (auto* e : kExts) if (ext == e) return true;
    return false;
}

std::vector<std::wstring> ListVideoFiles(const std::wstring& dir) {
    std::vector<std::wstring> out;
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        if (!IsVideoExt(ExtOf(name))) continue;
        out.push_back(dir + L"\\" + name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
    });
    return out;
}

std::wstring UniquePath(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return path;
    size_t dot = path.find_last_of(L'.');
    size_t sep = path.find_last_of(L"\\/");
    std::wstring stem = path, ext;
    if (dot != std::wstring::npos && (sep == std::wstring::npos || dot > sep)) {
        stem = path.substr(0, dot);
        ext = path.substr(dot);
    }
    for (int i = 1; i < 10000; ++i) {
        std::wstring cand = stem + L"_" + std::to_wstring(i) + ext;
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) return cand;
    }
    return path;
}

double NowSeconds() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return duration<double>(steady_clock::now() - t0).count();
}