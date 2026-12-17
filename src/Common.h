#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <shellapi.h>

#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>

using Microsoft::WRL::ComPtr;

// mpv 有新帧要画：它从自己的线程 PostMessage 过来，UI 侧只负责把 dirty 立起来
inline constexpr UINT WM_APP_MPV_FRAME = WM_APP + 9;

// 播放列表连播：前一片 EOF 后延迟换片（避免紧贴片尾误触发）
inline constexpr UINT WM_APP_ADVANCE = WM_APP + 1;
// 异步开片失败：渲染线程发现 → UI 线程弹框
inline constexpr UINT WM_APP_OPEN_FAIL = WM_APP + 2;

template <class T>
inline void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

inline void ThrowIfFailed(HRESULT hr) { if (FAILED(hr)) throw hr; }