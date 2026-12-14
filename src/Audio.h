#pragma once
#include "Common.h"
#include <audioclient.h>
#include <mmdeviceapi.h>

// WASAPI 共享模式输出 + 播放位置（用作主时钟）
class Audio {
public:
    ~Audio() { Shutdown(); }

    bool Init();
    void Shutdown();

    bool Ready() const { return m_client != nullptr; }
    int  Rate() const { return m_rate; }
    int  Channels() const { return m_channels; }

    // 阻塞写入（环形缓冲），返回 false 表示已关闭
    bool Write(const float* interleaved, int frames);
    void Flush();
    void SetPaused(bool paused);
    void SetMuted(bool muted);
    bool Muted() const { return m_muted; }

    // 已播出的帧数（含设备内已播放部分）
    double PlayedFrames() const;

private:
    void ThreadProc();
    DWORD ServiceOnce();

    ComPtr<IAudioClient>       m_client;
    ComPtr<IAudioRenderClient> m_render;
    ComPtr<ISimpleAudioVolume> m_volume;
    HANDLE m_event = nullptr;
    std::thread m_thread;

    int m_rate = 48000;
    int m_channels = 2;
    UINT32 m_bufferFrames = 0;

    std::vector<float> m_ring;
    size_t m_cap = 0;        // 帧
    size_t m_head = 0;
    size_t m_tail = 0;

    std::mutex m_mtx;
    std::mutex m_devMtx;
    std::condition_variable m_cv;
    std::atomic<bool> m_quit{ false };
    std::atomic<bool> m_paused{ false };
    std::atomic<bool> m_muted{ false };
    std::atomic<bool> m_started{ false };
    bool m_float = true;

    // m_fill 由音频线程/解码线程在同一把 m_mtx 下改写，但 PlayedFrames() 是渲染线程按帧调用、
    // 不能去抢 m_mtx（Write 会在里面阻塞等空间）——所以这一格必须是 atomic。
    std::atomic<size_t> m_fill{ 0 };
    std::atomic<long long> m_delivered{ 0 };   // 已交给设备的累计帧数（时钟唯一来源）
    std::atomic<long long> m_devicePadding{ 0 };
};