// Bench portable module — OS/process helpers. See ProcessUtil.h.
#include "ProcessUtil.h"
#include "Utf8Path.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
  #include <sys/wait.h>
#endif

#if defined(_WIN32)
  #include <windows.h>
#elif defined(__APPLE__) && !defined(__EMSCRIPTEN__)
  #include <mach-o/dyld.h>
  #include <climits>
#endif

namespace bench {

bool isValidUtf8(const std::string& s)
{
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n;) {
        const unsigned char c = p[i];
        size_t len = 0;
        unsigned min = 0;
        unsigned cp = 0;
        if (c < 0x80)                { ++i; continue; }
        else if ((c & 0xE0) == 0xC0) { len = 2; min = 0x80;    cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; min = 0x800;   cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; min = 0x10000; cp = c & 0x07; }
        else return false;
        if (i + len > n) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        // Overlong forms, UTF-16 surrogates and anything past U+10FFFF.
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

#ifdef _WIN32
namespace {

// The code page a child WITHOUT a manifest runs in. Not GetACP(): POM1.exe's
// own manifest makes that 65001, and cc65 does not inherit it.
UINT systemAnsiCodePage()
{
    DWORD cp = 0;
    if (GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT,
                        LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
                        reinterpret_cast<LPWSTR>(&cp),
                        static_cast<int>(sizeof(cp) / sizeof(wchar_t))) > 0 && cp != 0)
        return cp;
    return CP_ACP;
}

bool spellable(const std::wstring& w, UINT cp)
{
    if (w.empty() || cp == CP_UTF8) return true;
    BOOL lost = FALSE;
    const int n = WideCharToMultiByte(cp, WC_NO_BEST_FIT_CHARS, w.c_str(),
                                      static_cast<int>(w.size()), nullptr, 0, nullptr, &lost);
    return n > 0 && !lost;
}

std::wstring shortName(const std::wstring& w)
{
    const DWORD need = GetShortPathNameW(w.c_str(), nullptr, 0);
    if (need == 0) return {};
    std::wstring out(need, L'\0');
    const DWORD got = GetShortPathNameW(w.c_str(), out.data(), need);
    if (got == 0 || got >= need) return {};
    out.resize(got);
    return out;
}

std::mutex g_spellingMutex;
std::vector<std::pair<std::string, std::string>> g_spellings;   // short -> original

void rememberSpelling(const std::string& shortText, const std::string& original)
{
    std::lock_guard<std::mutex> lock(g_spellingMutex);
    for (const auto& s : g_spellings)
        if (s.first == shortText) return;
    g_spellings.emplace_back(shortText, original);
}

void restoreSpellings(std::string& text)
{
    std::lock_guard<std::mutex> lock(g_spellingMutex);
    for (const auto& s : g_spellings) {
        for (size_t at = text.find(s.first); at != std::string::npos;
             at = text.find(s.first, at + s.second.size()))
            text.replace(at, s.first.size(), s.second);
    }
}

std::string decodeCodePage(const std::string& bytes, UINT cp)
{
    const int wlen = MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()),
                                         nullptr, 0);
    if (wlen <= 0) return bytes;
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()), wide.data(), wlen);
    return pom1::utf8(std::filesystem::path(wide));   // path: only as the UTF-16 -> UTF-8 step
}

}  // namespace
#endif

std::string childPathArg(const std::string& utf8)
{
#ifdef _WIN32
    namespace fs = std::filesystem;
    bool ascii = true;
    for (unsigned char c : utf8) if (c >= 0x80) { ascii = false; break; }
    if (ascii) return utf8;
    const UINT cp = systemAnsiCodePage();
    const fs::path p = pom1::fsPath(utf8);
    if (spellable(p.native(), cp)) return utf8;

    // Shorten up to the deepest component the page cannot spell; keep the rest.
    const std::vector<fs::path> parts(p.begin(), p.end());
    size_t last = parts.size();
    for (size_t i = parts.size(); i-- > 0;)
        if (!spellable(parts[i].native(), cp)) { last = i; break; }
    if (last == parts.size()) return utf8;
    fs::path head;
    for (size_t i = 0; i <= last; ++i) head /= parts[i];
    const std::wstring shortHead = shortName(head.native());   // empty: not there, or no 8.3 names
    if (shortHead.empty() || !spellable(shortHead, cp)) return utf8;
    fs::path out(shortHead);
    for (size_t i = last + 1; i < parts.size(); ++i) out /= parts[i];
    const std::string text = pom1::utf8(out);
    rememberSpelling(pom1::utf8(fs::path(shortHead)), pom1::utf8(head));
    return text;
#else
    return utf8;
#endif
}

std::string shellQuote(const std::string& s)
{
#ifdef _WIN32
    return "\"" + childPathArg(s) + "\"";
#else
    std::string out = "'";
    for (char c : s) { if (c == '\'') out += "'\\''"; else out += c; }
    out += "'";
    return out;
#endif
}

int runCapture(const std::string& cmd, std::string& out)
{
    out.clear();
#if defined(__EMSCRIPTEN__)
    (void)cmd;
    return -1;   // no subprocesses in the browser
#else
  #ifdef _WIN32
    // _popen runs the command through `cmd.exe /c`, which strips the OUTERMOST
    // quote pair from its argument. Our commands start with a quoted program path
    // AND carry quoted arguments (-I "<dir>", "<src>", -o "<obj>"), so that strip
    // desyncs the remaining quotes: a cc65 path containing a space — e.g.
    // "C:\...\POM1-Windows-v1.9.2 (1)\cc65\bin\ca65.exe", a OneDrive "Bureau",
    // "Program Files", … — then gets split at the space and cmd reports
    // "'C:\...' n'est pas reconnu en tant que commande …". Wrapping the whole
    // command in one extra quote pair makes cmd strip THOSE and pass the original
    // command through intact (the same `cmd /c "…"` idiom the packaging
    // PowerShell already uses — see packaging/windows/fetch_cc65.ps1).
    const std::string full = "\"" + cmd + " 2>&1\"";
    // Wide: the narrow _popen hands the command to cmd.exe through the ANSI
    // code page. fsPath is used here only as the UTF-8 -> UTF-16 converter; a
    // path object does not alter the text it is built from.
    FILE* pipe = _wpopen(pom1::fsPath(full).c_str(), L"r");
  #else
    const std::string full = cmd + " 2>&1";
    FILE* pipe = popen(full.c_str(), "r");
  #endif
    if (!pipe) return -1;
    char buf[1024];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0) out.append(buf, n);
  #ifdef _WIN32
    const int rc = _pclose(pipe);
    // A narrow tool prints a path in the system ANSI code page: make it UTF-8
    // like everything else POM1 holds, then give back the names the user knows.
    if (!isValidUtf8(out)) {
        const UINT cp = systemAnsiCodePage();
        if (cp != CP_UTF8) out = decodeCodePage(out, cp);
    }
    restoreSpellings(out);
    return rc;
  #else
    int rc = pclose(pipe);
    if (rc != -1 && WIFEXITED(rc)) return WEXITSTATUS(rc);
    return rc;
  #endif
#endif
}

std::string executableDir()
{
    namespace fs = std::filesystem;
    std::error_code ec;
#if defined(__EMSCRIPTEN__)
    return "";   // no real executable path in the browser
#elif defined(_WIN32)
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return "";
    return pom1::utf8(fs::path(std::wstring(buf, n)).parent_path());
#elif defined(__APPLE__)
    char buf[PATH_MAX];
    uint32_t n = sizeof(buf);
    if (_NSGetExecutablePath(buf, &n) != 0) return "";   // buffer too small
    fs::path p = fs::canonical(pom1::fsPath(buf), ec);
    if (ec) p = pom1::fsPath(buf);
    return pom1::utf8(p.parent_path());
#else  // Linux / other POSIX
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return "";
    return pom1::utf8(p.parent_path());
#endif
}

std::string whichExe(const char* name, const std::vector<std::string>& extraDirs)
{
    namespace fs = std::filesystem;
    std::vector<std::string> dirs;
    // Caller-supplied dirs win (e.g. an exe-relative bundled toolchain).
    for (const auto& d : extraDirs)
        if (!d.empty()) dirs.push_back(d);
    if (const std::string p = pom1::envUtf8("PATH"); !p.empty()) {
#ifdef _WIN32
        const char sep = ';';
#else
        const char sep = ':';
#endif
        size_t start = 0;
        while (start <= p.size()) {
            size_t e = p.find(sep, start);
            if (e == std::string::npos) e = p.size();
            if (e > start) dirs.push_back(p.substr(start, e - start));
            start = e + 1;
        }
    }
    dirs.push_back("/usr/local/bin");
    dirs.push_back("/opt/cc65/bin");
    std::string exe = name;
#ifdef _WIN32
    exe += ".exe";
#endif
    std::error_code ec;
    for (const auto& d : dirs) {
        fs::path cand = pom1::fsPath(d) / pom1::fsPath(exe);
        if (fs::exists(cand, ec) && !fs::is_directory(cand, ec))
            return pom1::utf8(cand);
    }
    return "";
}

} // namespace bench
