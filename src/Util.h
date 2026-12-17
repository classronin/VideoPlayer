#pragma once
#include "Common.h"

std::wstring Utf8ToWide(const std::string& s);
std::string  WideToUtf8(const std::wstring& s);

// "HH:MM:SS"，负数/NaN 输出 "00:00:00"
std::string FormatTime(double sec);
// "HH-MM-SS.mmm"，用于截图文件名
std::string FormatTimeFile(double sec);

std::wstring DirOf(const std::wstring& path);
std::wstring StemOf(const std::wstring& path);      // 无扩展名的文件名
std::wstring ExtOf(const std::wstring& path);       // 小写扩展名，含点

// 当前目录下的全部视频文件（自然序），不含目录项
std::vector<std::wstring> ListVideoFiles(const std::wstring& dir);   // 只看这一层，不递归
// 支持的视频扩展名（带点、小写）。文件关联注册用它，和 ListVideoFiles 同一份表。
const std::vector<std::wstring>& VideoExtList();

// 若 path 已存在，返回 path_1.ext / path_2.ext ...
std::wstring UniquePath(const std::wstring& path);

double NowSeconds();

// HSV(0..360, 0..1, 0..1) ↔ 0xRRGGBB。拾色器唯一一份颜色换算（Hud 画色块图 / App 交互共用）。
uint32_t HsvToRgb(float h, float s, float v);
void RgbToHsv(uint32_t rgb, float& h, float& s, float& v);