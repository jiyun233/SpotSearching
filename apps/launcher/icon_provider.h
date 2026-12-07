#pragma once

#include <string>
#include <memory>
#include <unordered_map>
#include <vector>

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

#include "spot/core/interop.hpp"

namespace SpotSearching {

/*
 * 固定两个后台 worker 提取 Shell 像素；UI 线程只创建/缓存 WriteableBitmap。
 * Update 替换待加载集合，避免快速输入时积压过期图标任务。
 */
struct IconProvider : winrt::implements<IconProvider, winrt::Windows::Foundation::IInspectable> {
  public:
    struct Request {
        std::wstring target;
        winrt::Microsoft::UI::Xaml::Controls::Image image{nullptr};
    };

    explicit IconProvider(winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher);
    ~IconProvider();

    /* 只在 UI 线程调用；传空集合会丢弃尚未开始的加载。 */
    void Update(const std::vector<Request>& requests);

  private:
    struct State;
    struct Worker;
    struct Pixels;
    static Pixels Load(std::wstring const& target);
    static void RunWorker(void* user, const spot_cancel_source* cancel);
    void StartWorkers();
    void Apply(std::wstring const& key, Pixels const& pixels);

    winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher_{nullptr};
    std::shared_ptr<State> state_;
    /* 析构时先停止/等待 worker，之后再释放 UI 缓存。 */
    std::unique_ptr<spot::interop::ThreadPool> pool_;
    std::unordered_map<std::wstring, winrt::Microsoft::UI::Xaml::Media::ImageSource> cache_;
    std::unordered_map<std::wstring, std::vector<winrt::weak_ref<winrt::Microsoft::UI::Xaml::Controls::Image>>>
        targets_;
};

} // namespace SpotSearching
