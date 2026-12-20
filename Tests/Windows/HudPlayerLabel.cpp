#include "HKClientRuntime/Presentation/UI/Hud/HudFeedback.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
    int checks = 0;
    /** @brief Releaseでも有効な検証を行います。 @param[in] _condition 成功条件です。 @param[in] _label 検証名です。 */
    void Check(bool _condition, const char* _label)
    {
        ++checks;
        if (!_condition)
        {
            std::cerr << "FAIL: " << _label << '\n';
            std::exit(1);
        }
    }
}

/** @brief キルログとスコアボードの表記が、自分・表示名・未着の順で決まることを検証します。 */
static void TestPlayerLabel()
{
    const ClientId local = 2;
    Check(FormatHudPlayerLabel(local, local, "テスト01") == "YOU", "local player stays YOU even with a name");
    Check(FormatHudPlayerLabel(3, local, "テスト02") == "テスト02", "received display name replaces P<ClientId>");
    Check(FormatHudPlayerLabel(3, local, "") == "P3", "missing name falls back to P<ClientId>");
    // スコアボードは自分の行にも名前を出すため、自分のIDを無効値で渡します。
    Check(FormatHudPlayerLabel(local, INVALID_CLIENT_ID, "テスト01") == "テスト01", "scoreboard shows own name");
    // 無効なIDどうしを自分と誤認しないこと。
    Check(FormatHudPlayerLabel(INVALID_CLIENT_ID, INVALID_CLIENT_ID, "") != "YOU", "invalid id is never YOU");
    Check(FormatHudPlayerLabel(4, local, "100%") == "100%", "name is copied as is");
}

int main()
{
    TestPlayerLabel();
    std::cout << "HudPlayerLabel: " << checks << " checks passed\n";
    return 0;
}
