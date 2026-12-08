#include "spot/platform/shell_events.h"

#include <windows.h>

#include <gtest/gtest.h>

namespace {

class HotkeyConflictTest : public testing::Test {
  protected:
    static constexpr unsigned kModifiers = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
    static constexpr int kProbeId = 1;
    static constexpr int kConflictId = 2;

    void TearDown() override {
        UnregisterHotKey(nullptr, kProbeId);
        UnregisterHotKey(nullptr, kConflictId);
    }

    static spot::platform::HotkeySpec Hotkey(unsigned key) {
        using namespace spot::platform;
        return {kHotkeyCtrl | kHotkeyAlt | kHotkeyShift, key};
    }
};

TEST_F(HotkeyConflictTest, RejectedReplacementKeepsOldRegistration) {
    unsigned original = 0;
    unsigned replacement = 0;
    for (unsigned key = VK_F13; key <= VK_F24; ++key) {
        if (RegisterHotKey(nullptr, kConflictId, kModifiers, key) == FALSE) {
            continue;
        }
        if (original == 0) {
            original = key;
            ASSERT_NE(UnregisterHotKey(nullptr, kConflictId), FALSE);
        } else {
            replacement = key;
            break;
        }
    }
    if (replacement == 0) {
        GTEST_SKIP() << "This desktop has fewer than two available test shortcuts";
    }

    spot::platform::ShellEvents shell;
    ASSERT_TRUE(shell.Start(Hotkey(original), {}, {}, {}, {}));
    EXPECT_TRUE(shell.UpdateHotkey(Hotkey(original)));
    EXPECT_FALSE(shell.UpdateHotkey(Hotkey(replacement)));
    EXPECT_EQ(RegisterHotKey(nullptr, kProbeId, kModifiers, original), FALSE);

    ASSERT_NE(UnregisterHotKey(nullptr, kConflictId), FALSE);
    EXPECT_TRUE(shell.UpdateHotkey(Hotkey(replacement)));
    EXPECT_NE(RegisterHotKey(nullptr, kProbeId, kModifiers, original), FALSE);
    ASSERT_NE(UnregisterHotKey(nullptr, kProbeId), FALSE);
    EXPECT_EQ(RegisterHotKey(nullptr, kProbeId, kModifiers, replacement), FALSE);
}

} // namespace
