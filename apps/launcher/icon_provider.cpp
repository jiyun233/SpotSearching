#include "shell_common.h"

#include "icon_provider.h"

#include <shobjidl.h>
#include <shellapi.h>

#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_set>
#include <utility>

#include "spot/common/log.h"

using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;

namespace SpotSearching {
namespace {

constexpr int kIconSize = 32;
constexpr std::size_t kCacheCapacity = 256;
constexpr std::size_t kWorkerCount = 2;

std::wstring CacheKey(std::wstring const& target) {
    std::wstring key{target};
    std::transform(key.begin(), key.end(), key.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return key;
}

/* HBITMAP → 顶行优先的 BGRA 像素；此处不接触任何 XAML 对象。 */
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
    header.bmiHeader.biHeight = -height;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 32;
    header.bmiHeader.biCompression = BI_RGB;

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
    const HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), pixels.data(), &header, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    return lines == height ? std::move(pixels) : std::vector<std::uint8_t>{};
}

} // namespace

struct IconProvider::Pixels {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bytes;
};

struct IconProvider::State {
    std::mutex mutex;
    std::deque<std::wstring> pending;
    std::unordered_set<std::wstring> loading;
    std::size_t workers = 0;
    bool stopping = false;
};

struct IconProvider::Worker {
    std::shared_ptr<State> state;
    winrt::weak_ref<IconProvider> owner;
    winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher{nullptr};
    std::wstring key;
};

IconProvider::IconProvider(winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher)
    : dispatcher_(std::move(dispatcher)), state_(std::make_shared<State>()),
      pool_(std::make_unique<spot::interop::ThreadPool>(kWorkerCount, kWorkerCount)) {}

IconProvider::~IconProvider() {
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        state_->pending.clear();
    }
    pool_.reset();
}

/* 首选 Shell 图标工厂，失败再退回 SHGetFileInfo；所有句柄在 worker 内释放。 */
IconProvider::Pixels IconProvider::Load(std::wstring const& target) {
    Pixels pixels;
    winrt::com_ptr<IShellItemImageFactory> factory;
    const HRESULT create =
        ::SHCreateItemFromParsingName(target.c_str(), nullptr, __uuidof(IShellItemImageFactory), factory.put_void());
    if (SUCCEEDED(create)) {
        HBITMAP bitmap = nullptr;
        if (SUCCEEDED(factory->GetImage(SIZE{kIconSize, kIconSize}, SIIGBF_ICONONLY, &bitmap)) && bitmap != nullptr) {
            pixels.bytes = ReadPixels(bitmap, pixels.width, pixels.height);
            DeleteObject(bitmap);
            if (!pixels.bytes.empty()) {
                return pixels;
            }
        }
    }

    SHFILEINFOW file_info{};
    if (SHGetFileInfoW(target.c_str(), 0, &file_info, sizeof(file_info), SHGFI_ICON | SHGFI_SMALLICON) == 0) {
        return pixels;
    }
    ICONINFO icon_info{};
    if (GetIconInfo(file_info.hIcon, &icon_info)) {
        pixels.bytes = ReadPixels(icon_info.hbmColor, pixels.width, pixels.height);
        if (icon_info.hbmColor != nullptr) {
            DeleteObject(icon_info.hbmColor);
        }
        if (icon_info.hbmMask != nullptr) {
            DeleteObject(icon_info.hbmMask);
        }
    }
    DestroyIcon(file_info.hIcon);
    return pixels;
}

void IconProvider::Update(const std::vector<Request>& requests) {
    targets_.clear();
    std::deque<std::wstring> pending;
    for (const auto& request : requests) {
        if (request.target.empty()) {
            request.image.Source(nullptr);
            continue;
        }
        const std::wstring key = CacheKey(request.target);
        if (const auto found = cache_.find(key); found != cache_.end()) {
            request.image.Source(found->second);
            continue;
        }
        auto& images = targets_[key];
        if (images.empty()) {
            pending.push_back(key);
        }
        images.push_back(winrt::make_weak(request.image));
        request.image.Source(nullptr);
    }

    {
        std::lock_guard lock(state_->mutex);
        state_->pending.clear();
        for (auto& key : pending) {
            if (!state_->loading.contains(key)) {
                state_->pending.push_back(std::move(key));
            }
        }
    }
    StartWorkers();
}

void IconProvider::StartWorkers() {
    std::lock_guard lock(state_->mutex);
    while (!state_->pending.empty() && state_->workers < kWorkerCount) {
        auto worker = std::make_unique<Worker>(Worker{state_, get_weak(), dispatcher_, state_->pending.front()});
        state_->pending.pop_front();
        state_->loading.insert(worker->key);
        ++state_->workers;
        /* 任务不传 CancelSource，保证即使查询已过期也会执行清理。 */
        const spot_status status = pool_->submit(&IconProvider::RunWorker, worker.get(), nullptr);
        if (!spot_status_ok(status)) {
            --state_->workers;
            state_->loading.erase(worker->key);
            SPOT_LOG_WARN("icon worker submit failed (%s)", spot_status_name(status));
            break;
        }
        worker.release();
    }
}

void IconProvider::RunWorker(void* user, const spot_cancel_source*) {
    std::unique_ptr<Worker> worker(static_cast<Worker*>(user));
    {
        std::lock_guard lock(worker->state->mutex);
        if (worker->state->stopping) {
            --worker->state->workers;
            worker->state->loading.erase(worker->key);
            return;
        }
    }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Pixels pixels;
    try {
        const auto started = std::chrono::steady_clock::now();
        pixels = SUCCEEDED(initialized) ? Load(worker->key) : Pixels{};
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        SPOT_LOG_DEBUG("background icon extraction: %lld ms", static_cast<long long>(elapsed.count()));
    } catch (...) {
        SPOT_LOG_WARN("background icon extraction failed");
    }
    bool enqueued = false;
    try {
        /* UI 回填后才接下一张图标：后台任务与待回填回调合计最多两个。 */
        enqueued =
            worker->dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                          [owner = worker->owner, key = worker->key, pixels = std::move(pixels)] {
                                              if (auto self = owner.get()) {
                                                  self->Apply(key, pixels);
                                              }
                                          });
    } catch (...) {
        SPOT_LOG_WARN("icon dispatch failed");
    }
    if (!enqueued) {
        std::lock_guard lock(worker->state->mutex);
        --worker->state->workers;
        worker->state->loading.erase(worker->key);
    }
    if (SUCCEEDED(initialized)) {
        CoUninitialize();
    }
}

void IconProvider::Apply(std::wstring const& key, Pixels const& pixels) {
    {
        std::lock_guard lock(state_->mutex);
        --state_->workers;
        state_->loading.erase(key);
    }
    ImageSource image{nullptr};
    try {
        if (!pixels.bytes.empty()) {
            WriteableBitmap bitmap(pixels.width, pixels.height);
            std::memcpy(bitmap.PixelBuffer().data(), pixels.bytes.data(), pixels.bytes.size());
            bitmap.Invalidate();
            image = bitmap;
        }
        if (cache_.size() >= kCacheCapacity) {
            cache_.erase(cache_.begin());
        }
        cache_.insert_or_assign(key, image);
        if (const auto found = targets_.find(key); found != targets_.end()) {
            for (const auto& target : found->second) {
                if (auto control = target.get()) {
                    control.Source(image);
                }
            }
            targets_.erase(found);
        }
    } catch (winrt::hresult_error const& error) {
        SPOT_LOG_WARN("icon bitmap update failed (0x%08X)", static_cast<unsigned>(error.code().value));
    }
    StartWorkers();
}

} // namespace SpotSearching
