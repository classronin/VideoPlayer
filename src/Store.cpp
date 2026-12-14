#include "Store.h"

#include <algorithm>
#include <cmath>

void FrameStore::SetBudget(long long bytes) {
    m_budget = bytes > (1LL << 20) ? bytes : (1LL << 20);
    Trim();
}

void FrameStore::SetWindow(int slot, double pos, double behindSec, double aheadSec) {
    Win& w = m_win[slot == 0 ? 0 : 1];
    w.on = true;
    w.pos = pos;
    w.lo = pos - behindSec;
    w.hi = pos + aheadSec;
    if (slot == 0) m_pos = pos;
    Trim();
}

void FrameStore::ClearWindow(int slot) {
    m_win[slot == 0 ? 0 : 1].on = false;
    Trim();
}

double FrameStore::Dist(double pts) const {
    // 身后的帧罚 2 倍：回退是高频动作，前进由解码顺着来，贵的留在身后那一批。
    return pts < m_pos ? (m_pos - pts) * 2.0 : (pts - m_pos);
}

void FrameStore::Put(GpuFrame f, double pts) {
    if (!f.tex) return;
    // 同一个 pts 只留一份：cache 命中后解码线程还会把这一段再解一遍（它并不知道仓里已经有了），
    // 不去重的话预算全花在同一格上。
    for (const Ent& e : m_frames) {
        if (std::fabs(e.pts - pts) < 1e-6) {
            GpuFrame tmp = f;
            tmp.Release();
            return;
        }
    }
    m_bytes += f.Bytes();
    if (m_frames.empty() || pts >= m_frames.back().pts) {
        m_frames.push_back(Ent{ f, pts });
    } else {
        auto it = m_frames.begin();
        while (it != m_frames.end() && it->pts < pts) ++it;
        m_frames.insert(it, Ent{ f, pts });
    }
    Trim();
}

void FrameStore::Clear() {
    for (Ent& e : m_frames) e.f.Release();
    m_frames.clear();
    m_bytes = 0;
}

void FrameStore::Trim() {
    // 1) 两个窗口之外的一律不留（哪怕还没到预算）。
    for (auto it = m_frames.begin(); it != m_frames.end();) {
        if (!Kept(it->pts)) {
            m_bytes -= it->f.Bytes();
            it->f.Release();
            it = m_frames.erase(it);
        } else {
            ++it;
        }
    }
    // 2) 仍超预算：先扔离播放头最远的「不属于跳位/预解窗口」的帧；
    //    只剩窗口 1 的帧可扔时才动它（那是刚为跳位解好的一仓，不能先扔它）。
    while (m_bytes > m_budget && m_frames.size() > 1) {
        size_t worst = m_frames.size();
        double wd = -1.0;
        for (size_t pass = 0; pass < 2 && worst == m_frames.size(); ++pass) {
            for (size_t i = 0; i < m_frames.size(); ++i) {
                const bool pinned = m_win[1].Has(m_frames[i].pts);
                if (pass == 0 && pinned) continue;
                const double d = Dist(m_frames[i].pts);
                if (d > wd) { wd = d; worst = i; }
            }
        }
        if (worst == m_frames.size()) break;
        m_bytes -= m_frames[worst].f.Bytes();
        m_frames[worst].f.Release();
        m_frames.erase(m_frames.begin() + (std::ptrdiff_t)worst);
    }
}

const GpuFrame* FrameStore::Find(double sec, double tol, double* outPts) const {
    const GpuFrame* best = nullptr;
    double bestErr = 1e18;
    double bestPts = 0.0;
    for (const Ent& e : m_frames) {
        const double err = std::fabs(e.pts - sec);
        if (err <= tol && err < bestErr) { bestErr = err; best = &e.f; bestPts = e.pts; }
    }
    if (!best) return nullptr;
    if (outPts) *outPts = bestPts;
    return best;
}

const GpuFrame* FrameStore::FindBefore(double limit, double* outPts) const {
    for (auto it = m_frames.rbegin(); it != m_frames.rend(); ++it) {
        if (it->pts <= limit) {
            if (outPts) *outPts = it->pts;
            return &it->f;
        }
    }
    return nullptr;
}