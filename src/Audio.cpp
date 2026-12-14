#include "Audio.h"

template <class T> static void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

bool Audio::Init() {
    ComPtr<IMMDeviceEnumerator> devEnum;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&devEnum)))) return false;

    ComPtr<IMMDevice> dev;
    if (FAILED(devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&m_client))) return false;

    WAVEFORMATEX* mix = nullptr;
    if (FAILED(m_client->GetMixFormat(&mix))) return false;

    m_rate = (int)mix->nSamplesPerSec;
    m_channels = mix->nChannels;
    const bool isFloat = (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                         (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                          ((WAVEFORMATEXTENSIBLE*)mix)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    const REFERENCE_TIME dur = 200000; // 20ms
    HRESULT hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                      AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                      dur, 0, mix, nullptr);
    if (FAILED(hr)) {
        hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, dur, 0, mix, nullptr);
    }
    CoTaskMemFree(mix);
    if (FAILED(hr)) return false;

    UINT32 bufFrames = 0;
    if (FAILED(m_client->GetBufferSize(&bufFrames))) return false;
    m_bufferFrames = bufFrames;

    if (FAILED(m_client->GetService(IID_PPV_ARGS(&m_render)))) return false;
    if (FAILED(m_client->GetService(IID_PPV_ARGS(&m_volume)))) { /* 可选 */ }
    if (m_event) m_client->SetEventHandle(m_event);

    m_cap = (size_t)m_rate;             // 1 秒环形缓冲
    m_ring.assign(m_cap * (size_t)m_channels, 0.f);
    m_head = m_tail = 0; m_fill.store(0);
    m_float = isFloat;

    m_thread = std::thread([this] { ThreadProc(); });
    return true;
}

void Audio::Shutdown() {
    m_quit = true;
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();

    std::lock_guard lk(m_devMtx);
    if (m_client && m_started) m_client->Stop();
    m_started = false;
    m_render.Reset();
    m_volume.Reset();
    m_client.Reset();
    if (m_event) { CloseHandle(m_event); m_event = nullptr; }
}

DWORD Audio::ServiceOnce() {
    std::lock_guard lk(m_devMtx);
    if (!m_render || !m_client) return 0;

    UINT32 pad = 0;
    if (FAILED(m_client->GetCurrentPadding(&pad))) return 0;
    m_devicePadding = pad;

    UINT32 space = m_bufferFrames - pad;
    if (space == 0) return 0;

    size_t take = 0;
    {
        std::lock_guard rl(m_mtx);
        take = std::min<size_t>(space, m_fill.load());
    }

    BYTE* p = nullptr;
    if (FAILED(m_render->GetBuffer(space, &p))) return 0;

    if (take > 0) {
        std::lock_guard rl(m_mtx);
        size_t first = std::min(take, m_cap - m_tail);
        size_t stride = (size_t)m_channels * sizeof(float);
        memcpy(p, m_ring.data() + m_tail * m_channels, first * stride);
        if (take > first)
            memcpy(p + first * stride, m_ring.data(), (take - first) * stride);
        m_tail = (m_tail + take) % m_cap;
        m_fill.fetch_sub(take);
    }
    if (take < space)
        memset(p + take * (size_t)m_channels * sizeof(float), 0,
               (space - take) * (size_t)m_channels * sizeof(float));
    m_render->ReleaseBuffer(space, 0);
    m_delivered.fetch_add((long long)take);   // 时钟按「真正交给设备的量」走，不看写进环多少
    m_cv.notify_all();
    return (DWORD)take;
}

void Audio::ThreadProc() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (m_volume) m_volume->SetMute(m_muted ? TRUE : FALSE, nullptr);

    while (!m_quit) {
        {
            std::lock_guard lk(m_devMtx);
            if (!m_paused && !m_started && m_client) {
                if (m_client->Start() == S_OK) m_started = true;
            } else if (m_paused && m_started && m_client) {
                m_client->Stop();
                m_started = false;
            }
        }

        if (m_event) WaitForSingleObject(m_event, 20);
        else Sleep(5);

        if (m_quit) break;
        if (m_paused) continue;
        ServiceOnce();
    }

    std::lock_guard lk(m_devMtx);
    if (m_client && m_started) m_client->Stop();
    m_started = false;
    CoUninitialize();
}

bool Audio::Write(const float* data, int frames) {
    if (!m_client || frames <= 0) return false;
    std::unique_lock lk(m_mtx);
    size_t left = (size_t)frames;
    const float* src = data;
    const size_t stride = (size_t)m_channels * sizeof(float);

    // 画面是主时钟，声音不许把解封装线程顶住：环满了就丢掉最旧的一段再写。
    // 以前这里是 wait_for 等空间，视频队列一满、音频环一满，两个都停，整个播放器就冻住。
    while (left > 0 && !m_quit) {
        size_t space = m_cap - m_fill.load();
        if (space == 0) {
            size_t drop = m_cap / 8 ? m_cap / 8 : 1;
            if (drop > m_fill.load()) drop = m_fill.load();
            if (drop == 0) break;
            m_tail = (m_tail + drop) % m_cap;
            m_fill.fetch_sub(drop);
            continue;
        }
        size_t n = std::min(space, left);
        size_t first = std::min(n, m_cap - m_head);
        memcpy(m_ring.data() + m_head * m_channels, src, first * stride);
        if (n > first)
            memcpy(m_ring.data(), src + first * m_channels, (n - first) * stride);
        m_head = (m_head + n) % m_cap;
        m_fill.fetch_add(n);
        src += n * m_channels;
        left -= n;
    }
    m_cv.notify_all();
    return true;
}

void Audio::Flush() {
    {
        std::lock_guard lk(m_mtx);
        m_fill.store(0); m_head = m_tail = 0;
        m_delivered = 0;            // 时钟基准随之归零
    }
    std::lock_guard lk(m_devMtx);
    if (m_client) {
        if (m_started) { m_client->Stop(); m_started = false; }
        m_client->Reset();
    }
    m_devicePadding = 0;
    if (!m_paused) {
        if (m_client && m_client->Start() == S_OK) m_started = true;
    }
    m_cv.notify_all();
}

void Audio::SetPaused(bool paused) {
    if (paused == m_paused) return;
    m_paused = paused;
    m_cv.notify_all();   // 由输出线程执行真正的 Stop/Start
}

void Audio::SetMuted(bool muted) {
    m_muted = muted;
    std::lock_guard lk(m_devMtx);
    if (m_volume) m_volume->SetMute(muted ? TRUE : FALSE, nullptr);
}

double Audio::PlayedFrames() const {
    // 只减设备里还没播的部分。以前用 written - fill - padding：written 与 fill 是两个原子，
    // 解码线程突发写入时两者会短暂错位，算出来的「已播」能往回跳几百毫秒，
    // 表现就是进度条倒退、播放头快进-消失-再来一次。
    long long played = m_delivered.load() - (long long)m_devicePadding.load();
    return played < 0 ? 0.0 : (double)played;
}
