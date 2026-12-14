#include "Db.h"
#include "Util.h"

#include <cmath>
#include <ctime>
#include <sqlite3.h>
#include <string>

// 为什么用 SQLite 而不是 ini / JSON：
//   1) 要按"最后播放时间"排序取最近 N 个，纯文本得每次全读全排；
//   2) 频繁开关片会频繁写位置，需要"只改一行、其余不动"的原子更新；
//   3) 一个文件、无需服务、静态链进 exe（vcpkg 的 sqlite3.lib），跟 ini 一样是绿色的。
// 表只有一张：key 是 ASCII 小写化的路径（Windows 路径大小写不敏感），path 存原始写法给界面用。

namespace {

std::wstring ExeDir() {
    wchar_t buf[MAX_PATH] = L"";
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L".";
    return p.substr(0, slash);
}

// 路径 key：ASCII 折叠成小写（中文/其它字符原样，它们没有大小写概念）
std::string KeyOf(const std::wstring& path) {
    std::wstring w = path;
    for (auto& c : w)
        if (c < 128) c = (wchar_t)towlower(c);
    return WideToUtf8(w);
}

bool FileStamp(const std::wstring& path, long long& size, long long& mtime) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return false;
    size = ((long long)fa.nFileSizeHigh << 32) | (long long)fa.nFileSizeLow;
    ULARGE_INTEGER t{};
    t.LowPart = fa.ftLastWriteTime.dwLowDateTime;
    t.HighPart = fa.ftLastWriteTime.dwHighDateTime;
    // FILETIME（1601-01-01 起 100ns）→ unix 秒
    mtime = (long long)(t.QuadPart / 10000000ULL) - 11644473600LL;
    return true;
}

long long NowUnix() { return (long long)std::time(nullptr); }

void BindText(sqlite3_stmt* st, int i, const std::string& s) {
    sqlite3_bind_text(st, i, s.c_str(), (int)s.size(), SQLITE_TRANSIENT);
}

}  // namespace

Db::~Db() { Close(); }

void Db::StartWriter() {
    m_writer = std::thread([this] {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lk(m_mtx);
                m_cv.wait(lk, [&] { return m_quit || !m_jobs.empty(); });
                if (m_jobs.empty()) {
                    if (m_quit) return;
                    continue;
                }
                job = std::move(m_jobs.front());
                m_jobs.pop_front();
            }
            job();   // 闭包内部自己拿锁（和读操作互斥）
        }
    });
}

void Db::StopWriter() {
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        m_quit = true;
    }
    m_cv.notify_all();
    if (m_writer.joinable()) m_writer.join();
    // join 之后队列已跑完（线程只在空队列时才退）
}

void Db::Post(std::function<void()> job) {
    if (!m_db) return;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        if (m_quit) return;
        m_jobs.push_back(std::move(job));
    }
    m_cv.notify_one();
}

void Db::Close() {
    if (!m_db) return;
    StopWriter();
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool Db::Open() {
    if (m_db) return true;
    sqlite3* db = nullptr;
    const std::string file = WideToUtf8(ExeDir() + L"\\VideoPlayer.db");
    // 不用 NOMUTEX：写线程与 UI 线程（读）会同时碰这个连接，默认的串行化最省心
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }
    m_db = db;
    sqlite3_busy_timeout(db, 300);
    // 【别改回 DELETE 日志 + FULL】这条路的每一次提交都会建/删 -journal 文件并 fsync，
    // 实时扫描和机械盘上就是几十到几百毫秒；这个库里全是"丢了也无所谓"的缓存数据，
    // 用内存日志 + 不 fsync 换来 UI 线程完全不碰磁盘。
    sqlite3_exec(db, "PRAGMA journal_mode=MEMORY;", nullptr, nullptr, nullptr);
    sqlite3_exec(db, "PRAGMA synchronous=OFF;", nullptr, nullptr, nullptr);
    sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS media("
        "key TEXT PRIMARY KEY,"          // ASCII 小写路径（查询用）
        "path TEXT NOT NULL DEFAULT ''," // 原始路径（界面显示用）
        "dur REAL NOT NULL DEFAULT 0,"
        "w INTEGER NOT NULL DEFAULT 0,"
        "h INTEGER NOT NULL DEFAULT 0,"
        "fps REAL NOT NULL DEFAULT 0,"
        "pos REAL NOT NULL DEFAULT 0,"
        "sub INTEGER NOT NULL DEFAULT -2,"
        "aid INTEGER NOT NULL DEFAULT -2,"
        "size INTEGER NOT NULL DEFAULT 0,"
        "mtime INTEGER NOT NULL DEFAULT 0,"
        "played INTEGER NOT NULL DEFAULT 0);",
        nullptr, nullptr, nullptr);
    sqlite3_exec(db, "CREATE INDEX IF NOT EXISTS media_played ON media(played);", nullptr, nullptr, nullptr);
    StartWriter();
    return true;
}

bool Db::Get(const std::wstring& path, MediaRec& out) const {
    if (!m_db) return false;
    std::lock_guard<std::mutex> lk(m_mtx);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(m_db,
                           "SELECT dur,w,h,fps,pos,sub,aid,size,mtime FROM media WHERE key=?1",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    BindText(st, 1, KeyOf(path));
    bool ok = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        MediaRec r;
        r.dur = sqlite3_column_double(st, 0);
        r.w = sqlite3_column_int(st, 1);
        r.h = sqlite3_column_int(st, 2);
        r.fps = sqlite3_column_double(st, 3);
        r.pos = sqlite3_column_double(st, 4);
        r.sub = sqlite3_column_int(st, 5);
        r.audio = sqlite3_column_int(st, 6);
        r.size = sqlite3_column_int64(st, 7);
        r.mtime = sqlite3_column_int64(st, 8);
        long long sz = 0, mt = 0;
        r.hasMeta = FileStamp(path, sz, mt) && sz == r.size && mt == r.mtime && r.dur > 0.0;
        if (!r.hasMeta) { r.dur = 0.0; r.w = r.h = 0; r.fps = 0.0; }
        out = r;
        ok = true;
    }
    sqlite3_finalize(st);
    return ok;
}

void Db::PutMeta(const std::wstring& path, double dur, int w, int h, double fps) {
    if (!m_db || !(dur > 0.0)) return;
    long long sz = 0, mt = 0;
    FileStamp(path, sz, mt);
    const std::string key = KeyOf(path);
    const std::string u8 = WideToUtf8(path);
    Post([this, key, u8, dur, w, h, fps, sz, mt] {
        std::lock_guard<std::mutex> lk(m_mtx);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT INTO media(key,path,dur,w,h,fps,size,mtime,played)"
                " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)"
                " ON CONFLICT(key) DO UPDATE SET path=excluded.path,dur=excluded.dur,w=excluded.w,"
                "h=excluded.h,fps=excluded.fps,size=excluded.size,mtime=excluded.mtime,"
                "played=excluded.played",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        BindText(st, 1, key);
        BindText(st, 2, u8);
        sqlite3_bind_double(st, 3, dur);
        sqlite3_bind_int(st, 4, w);
        sqlite3_bind_int(st, 5, h);
        sqlite3_bind_double(st, 6, fps);
        sqlite3_bind_int64(st, 7, sz);
        sqlite3_bind_int64(st, 8, mt);
        sqlite3_bind_int64(st, 9, NowUnix());
        sqlite3_step(st);
        sqlite3_finalize(st);
    });
}

void Db::PutPos(const std::wstring& path, double pos) {
    if (!m_db || !std::isfinite(pos) || pos < 0.0) return;
    const std::string key = KeyOf(path);
    const std::string u8 = WideToUtf8(path);
    Post([this, key, u8, pos] {
        std::lock_guard<std::mutex> lk(m_mtx);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT INTO media(key,path,pos,played) VALUES(?1,?2,?3,?4)"
                " ON CONFLICT(key) DO UPDATE SET path=excluded.path,pos=excluded.pos,played=excluded.played",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        BindText(st, 1, key);
        BindText(st, 2, u8);
        sqlite3_bind_double(st, 3, pos);
        sqlite3_bind_int64(st, 4, NowUnix());
        sqlite3_step(st);
        sqlite3_finalize(st);
    });
}

void Db::PutSub(const std::wstring& path, int sub) {
    if (!m_db) return;
    const std::string key = KeyOf(path);
    const std::string u8 = WideToUtf8(path);
    Post([this, key, u8, sub] {
        std::lock_guard<std::mutex> lk(m_mtx);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT INTO media(key,path,sub,played) VALUES(?1,?2,?3,?4)"
                " ON CONFLICT(key) DO UPDATE SET path=excluded.path,sub=excluded.sub,played=excluded.played",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        BindText(st, 1, key);
        BindText(st, 2, u8);
        sqlite3_bind_int(st, 3, sub);
        sqlite3_bind_int64(st, 4, NowUnix());
        sqlite3_step(st);
        sqlite3_finalize(st);
    });
}

void Db::PutAudio(const std::wstring& path, int audio) {
    if (!m_db) return;
    const std::string key = KeyOf(path);
    const std::string u8 = WideToUtf8(path);
    Post([this, key, u8, audio] {
        std::lock_guard<std::mutex> lk(m_mtx);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT INTO media(key,path,aid,played) VALUES(?1,?2,?3,?4)"
                " ON CONFLICT(key) DO UPDATE SET path=excluded.path,aid=excluded.aid,played=excluded.played",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        BindText(st, 1, key);
        BindText(st, 2, u8);
        sqlite3_bind_int(st, 3, audio);
        sqlite3_bind_int64(st, 4, NowUnix());
        sqlite3_step(st);
        sqlite3_finalize(st);
    });
}

std::vector<std::wstring> Db::Recent(int n) const {
    std::vector<std::wstring> out;
    if (!m_db || n <= 0) return out;
    std::lock_guard<std::mutex> lk(m_mtx);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "SELECT path FROM media WHERE played>0 ORDER BY played DESC LIMIT ?1",
            -1, &st, nullptr) != SQLITE_OK)
        return out;
    sqlite3_bind_int(st, 1, n);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* t = sqlite3_column_text(st, 0);
        const int len = sqlite3_column_bytes(st, 0);
        if (!t || len <= 0) continue;
        std::wstring w = Utf8ToWide(std::string((const char*)t, (size_t)len));
        if (w.empty()) continue;
        // 只回还在硬盘上的：库会越攒越多，删掉的文件不该出现在 A/Z 循环里
        if (GetFileAttributesW(w.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        out.push_back(std::move(w));
        if ((int)out.size() >= n) break;
    }
    sqlite3_finalize(st);
    return out;
}