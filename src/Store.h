#pragma once
// 帧仓：按 pts 升序存**已经缩到显示尺寸的** GPU 帧（NV12 纹理），按「保留窗口 + 字节预算」淘汰。
// 只管三件事：放入、按时间找、淘汰。不解码、不加锁、不缩放、不知道线程。
//
// 为什么存缩过的：4K 一帧 NV12 是 12.7MB，256MB 只装 20 帧（0.8 秒），逐格后退永远落空；
// 缩到 1280x720 一帧 1.4MB，同样预算装 186 帧（7.4 秒），来回拖整段都不用碰解封装。
// VideoEditor 的 preview.h 里同样是按预览尺寸解码（ops.cpp:2052-2072 按条带屏幕尺寸、64px 一档）。
//
// 淘汰规则对齐 Blender 的 final_image_cache.cc:267-276：窗口外先扔，预算不够时扔离播放头
// 最远的那帧，身后罚 2 倍——来回拖要的是「刚才那几格还在」，不是先进先出。
#include <deque>

#include <d3d11.h>

// 一帧画面：纹理归仓所有（Put 拿走所有权，淘汰时 Release）
struct GpuFrame {
    ID3D11Texture2D* tex = nullptr;
    UINT slice = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_NV12;
    int w = 0, h = 0;

    long long Bytes() const {
        long long b = (long long)w * h * 3 / 2;   // NV12：亮度 1 份 + 色度 0.5 份
        return b > 0 ? b : 1;
    }
    void Release() {
        if (tex) { tex->Release(); tex = nullptr; }
    }
};

class FrameStore {
public:
    FrameStore() = default;
    ~FrameStore() { Clear(); }
    FrameStore(const FrameStore&) = delete;
    FrameStore& operator=(const FrameStore&) = delete;

    void SetBudget(long long bytes);
    long long Budget() const { return m_budget; }

    // 窗口 0 = 播放头；窗口 1 = 跳位/悬停预解的目标（VideoEditor 的 preview 里那一路 lane）。
    // 两个窗口取并集保留：播放那一侧淘汰时不许把「跳位刚解好的那一仓」剪掉。
    void SetWindow(double pos, double behindSec, double aheadSec) { SetWindow(0, pos, behindSec, aheadSec); }
    void SetWindow(int slot, double pos, double behindSec, double aheadSec);
    void ClearWindow(int slot);

    void Put(GpuFrame f, double pts);   // 拿走所有权；同 pts 已在仓里就当场释放
    void Clear();

    // 命中：|pts - sec| <= tol 的最近一帧（借出，仓保留所有权）
    const GpuFrame* Find(double sec, double tol, double* outPts) const;
    // 播放取帧：pts <= limit 的最后一帧
    const GpuFrame* FindBefore(double limit, double* outPts) const;

    long long Bytes() const { return m_bytes; }
    int  Count() const { return (int)m_frames.size(); }
    bool Empty() const { return m_frames.empty(); }
    double Newest() const { return m_frames.empty() ? -1e18 : m_frames.back().pts; }

private:
    struct Ent {
        GpuFrame f;
        double pts = 0.0;
    };
    struct Win {
        bool on = false;
        double pos = 0.0, lo = -1e18, hi = 1e18;
        bool Has(double pts) const { return on && pts >= lo - 1e-9 && pts <= hi + 1e-9; }
    };
    bool Kept(double pts) const { return m_win[0].Has(pts) || m_win[1].Has(pts); }
    double Dist(double pts) const;   // 离播放头的距离，身后罚 2 倍
    void Trim();

    std::deque<Ent> m_frames;        // 按 pts 升序
    long long m_bytes = 0;
    long long m_budget = 256LL << 20;
    Win m_win[2];
    double m_pos = 0.0;              // = m_win[0].pos（淘汰按它算远近）
};