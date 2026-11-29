// pal_fs backend over stdio and std::filesystem See pal_fs.h.
#include "pal_fs.h"

#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>

#include <stdlib.h>

#include <string.h>
#include <strings.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>

#ifdef _WIN32
#include <direct.h>
#define fseeko _fseeki64
#define ftello _ftelli64
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {
// Linux: the game spells paths in any case ("FrontEnd\\WR.ds"), the file system is case-sensitive. A path that
// does not exist as spelled is matched component by component, ignoring case (directory listings cached; the cache
// forgets a directory whenever this layer changes anything). Windows and the Switch's SD card need none of this.
std::string exact(const std::string& s);
std::string norm(const char* p)
{
    std::string s(p ? p : "");
#ifndef _WIN32
    for (char& c : s)
        if (c == '\\') c = '/';
    s = exact(s);
#endif
    return s;
}
} // namespace

static std::atomic<uint64_t> g_changes;
#ifndef _WIN32
#include <dirent.h>
#include <map>
#include <mutex>
namespace {
std::mutex g_ci_mx;
struct DirList { bool ok; std::vector<std::string> names; };
std::map<std::string, DirList> g_ci_dirs;
uint64_t g_ci_seen = ~0ull;
thread_local bool t_missing;     // the last exact() found the path missing from a cached directory listing
// The path as the file system spells it, matched component by component through cached directory listings, ignoring
// case. A component missing from a listing that could be read means the file does not exist: t_missing is set and the
// callers answer without touching the SD card (2026-11-27: the game probes loose Data\ files for every model and
// texture it loads; each failed stat/fopen on the console's SD card costs milliseconds on the game's threads, and the
// old code made three of them per probe). The cache forgets everything whenever this layer changes the file system.
std::string exact(const std::string& s)
{
    t_missing = false;
    if (s.empty()) return s;
    std::lock_guard<std::mutex> lk(g_ci_mx);
    if (g_ci_seen != g_changes.load()) { g_ci_dirs.clear(); g_ci_seen = g_changes.load(); }
    std::string out;
    size_t i = 0;
    size_t colon = s.find(":/");
    if (colon != std::string::npos && s.find('/') == colon + 1) { out = s.substr(0, colon + 2); i = colon + 2; }   // sdmc:/
    else if (s[0] == '/') { out = "/"; i = 1; }
    while (i <= s.size())
    {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        std::string part = s.substr(i, j - i), dir = out.empty() ? "." : out;
        if (dir.size() > 1 && dir.back() == '/' && dir[dir.size() - 2] != ':') dir.pop_back();
        if (!part.empty() && part != "." && part != "..")
        {
            auto it = g_ci_dirs.find(dir);
            if (it == g_ci_dirs.end())
            {
                DirList l{false, {}};
                if (DIR* d = opendir(dir.c_str()))
                {
                    l.ok = true;
                    while (dirent* e = readdir(d)) l.names.push_back(e->d_name);
                    closedir(d);
                }
                it = g_ci_dirs.emplace(dir, std::move(l)).first;
            }
            bool found = false;
            for (const std::string& n : it->second.names)
                if (!strcasecmp(n.c_str(), part.c_str())) { part = n; found = true; break; }
            if (!found && it->second.ok)
            {
                t_missing = true;                    // the folders as found, the rest as spelled (a file about to be made)
                if (!out.empty() && out.back() != '/') out += '/';
                return out + s.substr(i);
            }
        }
        if (!out.empty() && out.back() != '/') out += '/';
        out += part;
        i = j + 1;
    }
    return out;
}
} // namespace
#endif
uint64_t pal_fs_change_count() { return g_changes.load(); }
PalFile* pal_fs_open(const char* path, const char* mode)
{
    const bool writes = strpbrk(mode, "wa+") != nullptr;
    if (writes) ++g_changes;
    std::string p = norm(path);
#ifndef _WIN32
    if (!writes && t_missing) { errno = ENOENT; return nullptr; }
#endif
    FILE* f = fopen(p.c_str(), mode);
#ifdef __SWITCH__
    // newlib's default FILE buffer is 1 KB: every small read of the game would be one SD card access
    if (f) setvbuf(f, nullptr, _IOFBF, 64u << 10);
#endif
    return (PalFile*)f;
}
size_t pal_fs_read(void* buf, size_t n, PalFile* f) { return fread(buf, 1, n, (FILE*)f); }
size_t pal_fs_write(const void* buf, size_t n, PalFile* f) { ++g_changes; return fwrite(buf, 1, n, (FILE*)f); }
int pal_fs_seek(PalFile* f, int64_t off, int whence) { return fseeko((FILE*)f, off, whence); }
int64_t pal_fs_tell(PalFile* f) { return ftello((FILE*)f); }
void pal_fs_flush(PalFile* f) { fflush((FILE*)f); }
void pal_fs_close(PalFile* f) { fclose((FILE*)f); }
bool pal_fs_stat(const char* path, PalStat* st)
{
#ifdef _WIN32
    struct _stat64 s;
    if (_stat64(norm(path).c_str(), &s)) return false;
#else
    struct stat s;
    std::string p = norm(path);
    if (t_missing) return false;
    if (stat(p.c_str(), &s)) return false;
#endif
    st->dir = (s.st_mode & S_IFMT) == S_IFDIR;
    st->size = (uint64_t)s.st_size;
    st->mtime = (int64_t)s.st_mtime;
    return true;
}
bool pal_fs_list(const char* dir, std::vector<std::string>& names)
{
    static const bool log = getenv("MWR_FS_LOG") != nullptr;   // timing of directory scans
    static const auto t0 = std::chrono::steady_clock::now();
    if (log)
        fprintf(stderr, "[fs] %.2f list %s%c", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), dir, 10);
    std::error_code ec;
    for (auto& e : fs::directory_iterator(fs::path(norm(dir)), ec)) names.push_back(e.path().filename().string());
    return !ec;
}
bool pal_fs_mkdir(const char* path)
{
#ifdef _WIN32
    return _mkdir(norm(path).c_str()) == 0;
#else
    ++g_changes;
    return mkdir(norm(path).c_str(), 0777) == 0;
#endif
}
bool pal_fs_remove(const char* path) { ++g_changes; return remove(norm(path).c_str()) == 0; }
bool pal_fs_rename(const char* from, const char* to) { ++g_changes; return rename(norm(from).c_str(), norm(to).c_str()) == 0; }
// a plain read/write loop: std::filesystem::copy_file sizes the copy from fstat, which newlib's devoptabs (the Switch)
// do not promise
bool pal_fs_copy(const char* from, const char* to, bool fail_if_exists)
{
    const std::string src = norm(from), dst = norm(to);
    struct stat st;
    if (fail_if_exists && !stat(dst.c_str(), &st)) return false;
    FILE* in = fopen(src.c_str(), "rb");
    if (!in) return false;
    FILE* out = fopen(dst.c_str(), "wb");
    if (!out) { fclose(in); return false; }
    ++g_changes;
    static char buf[1 << 16];
    static std::mutex mx;
    std::lock_guard<std::mutex> lk(mx);
    bool ok = true;
    for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;)
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(out)) ok = false;
    return ok;
}
std::string pal_fs_resolve(const char* path) { return norm(path); }
void pal_fs_chdir(const char* path)
{
    std::error_code ec;
    ++g_changes;                                   // "." means another folder now
    fs::current_path(fs::path(norm(path)), ec);
}
std::string pal_fs_cwd()
{
    std::error_code ec;
    return fs::current_path(ec).string();
}
