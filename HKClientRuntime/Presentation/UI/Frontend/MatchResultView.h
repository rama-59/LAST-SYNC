#pragma once

class ClientRuntime;

namespace MatchResultView
{
    /** @brief 勝敗と成績をまとめて表示し、ロビーへの退出要求を返します。 */
    bool Draw(const ClientRuntime& _runtime);
}
