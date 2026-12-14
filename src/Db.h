#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "Common.h"

// 播放资料库：<exe 目录>\VideoPlayer.db（SQLite，单文件）。
//
// 它**不治起播延迟**。延迟在"进程冷加载 + D3D11 + mpv 初始化"这三段固定成本上，
// 多开一个库只会多一次文件打开。这一点在 digiKam 上验证过：它的 main.cpp 是在建主窗口
// 之前同步 setDatabase() 的，库是相册元数据/缩略图缓存，不是起播加速器。
//
// 它的正当用途是记住"每次打开都要问一次"的那些事实：
//   1) 时长/尺寸/帧率 —— 换片那一刻进度条就有真实长度、无边框窗口能先按比例收，
//      不用等 mpv 把 duration 推上来（那一下就是用户看到的"进度条先乱跳"）
//   2) 上次播放位置 —— 双击同一部片从上次停的地方继续（A/Z 换片、连播不续播）
//   3) 每片的字幕轨/音轨选择 —— 下次打开自动套用
//   4) 最近文件 —— 没有片时 A/Z 也有东西可翻
//
// 【写不在调用线程】所有 Put* 只是把一条闭包投进队列，由一条后台线程执行。
// 理由（实测过的现象，不是推测）：按 A/Z 换片时 UI 线程要做两次写事务，SQLite 默认的
// DELETE journal 每次提交都要"建 -journal 文件 → 写 → 删"，遇到实时扫描就是几十到几百毫秒，
// 频繁换片会叠成"沙漏循环"。投递只需一次 push + notify，代价是纳秒级。
// 附带好处：崩溃/杀进程最多丢最后几条位置记录，而位置本来就是"丢了也无所谓"的数据。
//
// 打不开（目录只读 / 文件被占用 / 磁盘满）时降级成"什么都不记"，绝不因此让程序起不来。
struct MediaRec {
    double dur = 0.0;
    int w = 0, h = 0;
    double fps = 0.0;
    double pos = 0.0;       // 上次停住的位置（秒）
    int sub = -2;           // 字幕轨序号（-1 = 关；-2 = 没有记录）
    int audio = -2;         // 音轨序号（-2 = 没有记录；现在 mpv 是 aid=no，还没有音轨切换功能）
    long long size = 0;     // 记录时的文件字节数
    long long mtime = 0;    // 记录时的文件修改时间（unix 秒）
    bool hasMeta = false;   // 记录里的 dur/w/h/fps 与当前文件对得上（size+mtime 一致）
};

class Db {
public:
    ~Db();
    bool Open();
    bool Ready() const { return m_db != nullptr; }
    void Close();

    // 读：同步执行（要等写队列里在跑的那一条，但那条已经不含磁盘 fsync）
    // 没有记录返回 false，out 保持原样。
    // 文件被换过（size/mtime 不一致）时只保留 pos/sub/audio，hasMeta=false —— 那三个是
    // "跟文件内容无关的偏好"，而时长尺寸必须重新问一遍，否则进度条会按错的长短画。
    bool Get(const std::wstring& path, MediaRec& out) const;

    // 写：只投递，不等磁盘
    void PutMeta(const std::wstring& path, double dur, int w, int h, double fps);
    void PutPos(const std::wstring& path, double pos);
    void PutSub(const std::wstring& path, int sub);
    void PutAudio(const std::wstring& path, int audio);

    // 最近播放过的文件（按最后播放时间倒序），只回还在磁盘上的
    std::vector<std::wstring> Recent(int n) const;

private:
    struct sqlite3* m_db = nullptr;
    mutable std::mutex m_mtx;                  // 保护 m_db 上的每一次调用
    std::thread m_writer;
    std::condition_variable m_cv;
    std::deque<std::function<void()>> m_jobs;
    bool m_quit = false;

    void StartWriter();
    void StopWriter();                          // 把队列跑完再退（关窗时那一条位置不能丢）
    void Post(std::function<void()> job);
};