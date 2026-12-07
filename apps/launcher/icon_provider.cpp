#include "shell_common.h"

#include "icon_provider.h"

#include <shobjidl.h>
#include <shellapi.h>

#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <cstring>
#include <vector>

using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;

namespace SpotSearching {
namespace {

constexpr int kIconSize = 32;

std::wstring CacheKey(std::wstring_view target) {
    std::wstring key{target};
    std::transform(key.begin(), key.end(), key.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return key;
}

/* HBITMAP → 顶行优先的 BGRA 像素。空 vector 表示失败。 */
std::vector<std::uint8_t> ReadPixels(HBITMAP bitmap, int& width, int& height) {
    BITMAP info{};
    if (bitmap == nullptr || GetObjectW(bitmap, sizeof(info), &info) == 0 || info.bmWidth <= 0 || info.bmHeight <= 0) {
        return {};
    }
    width = info.bmWidth;
    height = info.bmHeight;

    BITMAPINFO header{};
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = width;
    header.bmiHeader.biHeight = -height; /* 负值 = 顶行优先，省一次翻转 */
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 32;
    header.bmiHeader.biCompression = BI_RGB;

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
    const HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), pixels.data(), &header, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines == 0) {
        return {};
    }
    return pixels;
}

ImageSource ToImageSource(HBITMAP bitmap) {
    int width = 0;
    int height = 0;
    const std::vector<std::uint8_t> pixels = ReadPixels(bitmap, width, height);
    if (pixels.empty()) {
        return nullptr;
    }

    WriteableBitmap writeable(width, height);
    const auto buffer = writeable.PixelBuffer();
    std::memcpy(buffer.data(), pixels.data(), pixels.size());
    return writeable;
}

/* 首选 IShellItemImageFactory（跟随快捷方式取目标应用图标），失败再退回 SHGetFileInfo。 */
ImageSource LoadIcon(std::wstring const& target) {
    winrt::com_ptr<IShellItemImageFactory> factory;
    const HRESULT create =
        ::SHCreateItemFromParsingName(target.c_str(), nullptr, __uuidof(IShellItemImageFactory), factory.put_void());
    if (SUCCEEDED(create)) {
        HBITMAP bitmap = nullptr;
        if (SUCCEEDED(factory->GetImage(SIZE{kIconSize, kIconSize}, SIIGBF_ICONONLY, &bitmap)) && bitmap != nullptr) {
            ImageSource image = ToImageSource(bitmap);
            DeleteObject(bitmap);
            if (image != nullptr) {
                return image;
            }
        }
    }

    SHFILEINFOW file_info{};
    if (SHGetFileInfoW(target.c_str(), 0, &file_info, sizeof(file_info), SHGFI_ICON | SHGFI_SMALLICON) == 0) {
        return nullptr;
    }
    ICONINFO icon_info{};
    ImageSource image = nullptr;
    if (GetIconInfo(file_info.hIcon, &icon_info)) {
        image = ToImageSource(icon_info.hbmColor);
        if (icon_info.hbmColor != nullptr) {
            DeleteObject(icon_info.hbmColor);
        }
        if (icon_info.hbmMask != nullptr) {
            DeleteObject(icon_info.hbmMask);
        }
    }
    DestroyIcon(file_info.hIcon);
    return image;
}

} // namespace

ImageSource IconProvider::Get(std::wstring_view target) {
    if (target.empty()) {
        return nullptr;
    }

    const std::wstring key = CacheKey(target);
    if (const auto found = cache_.find(key); found != cache_.end()) {
        return found->second;
    }

    ImageSource image = LoadIcon(std::wstring{target});
    cache_.emplace(key, image);
    return image;
}

} // namespace SpotSearching
