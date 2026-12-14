#include "Shot.h"
#include "Util.h"

#include <vips/vips.h>

static bool g_vipsReady = false;

static bool EnsureVips() {
    if (g_vipsReady) return true;
    if (VIPS_INIT("VideoPlayer")) return false;
    g_vipsReady = true;
    return true;
}

bool SavePngBGRA(const std::wstring& path, const uint8_t* bgra, int w, int h) {
    if (!bgra || w <= 0 || h <= 0) return false;
    if (!EnsureVips()) return false;

    const size_t bytes = (size_t)w * h * 4;
    VipsImage* in = vips_image_new_from_memory_copy(bgra, bytes, w, h, 4, VIPS_FORMAT_UCHAR);
    if (!in) return false;

    // BGRA -> RGBA（PNG 按 band 顺序写）
    VipsImage *b = nullptr, *g = nullptr, *r = nullptr, *rgb = nullptr;
    bool ok = vips_extract_band(in, &b, 0, nullptr) == 0 &&
              vips_extract_band(in, &g, 1, nullptr) == 0 &&
              vips_extract_band(in, &r, 2, nullptr) == 0;
    if (ok) {
        VipsImage* arr[3] = { r, g, b };
        ok = vips_bandjoin(arr, &rgb, 3, nullptr) == 0;
    }

    if (ok) {
        std::string u8 = WideToUtf8(path);
        if (vips_pngsave(rgb, u8.c_str(), "compression", 3, nullptr) != 0) {
            // 非 UTF-8 路径兜底：用 ANSI
            int n = WideCharToMultiByte(CP_ACP, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                std::string ansi(n, '\0');
                WideCharToMultiByte(CP_ACP, 0, path.c_str(), -1, ansi.data(), n, nullptr, nullptr);
                ansi.resize(n - 1);
                ok = vips_pngsave(rgb, ansi.c_str(), "compression", 3, nullptr) == 0;
            } else ok = false;
        }
    }

    if (rgb) g_object_unref(rgb);
    if (r) g_object_unref(r);
    if (g) g_object_unref(g);
    if (b) g_object_unref(b);
    g_object_unref(in);
    return ok;
}