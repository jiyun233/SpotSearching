#ifndef SPOT_UI_STRINGS_H
#define SPOT_UI_STRINGS_H

#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include "spot/common/status.h"

/*
 * UI 文案的唯一出口。
 * 实现由 WinUI 侧用 ResourceLoader 注入（.resw），测试或其它前端可注入内存字典。
 * core 永远不返回本地化文本，只返回错误码/固定 ASCII 标记。
 */
namespace spot::ui {

std::wstring_view StatusResourceKey(spot_status status) noexcept;

class Strings {
  public:
    using Lookup = std::function<std::wstring(std::wstring_view key)>;

    Strings() = default;
    explicit Strings(Lookup lookup) : lookup_(std::move(lookup)) {}

    /* 缺失时回退为 key 本身，界面上不会出现空白项。 */
    std::wstring Get(std::wstring_view key) const;

    /* 占位符为 {0}、{1}…；禁止在调用点用字符串拼接构造句子。 */
    std::wstring Format(std::wstring_view key, std::initializer_list<std::wstring_view> args) const;

  private:
    Lookup lookup_;
};

} // namespace spot::ui

#endif // SPOT_UI_STRINGS_H
