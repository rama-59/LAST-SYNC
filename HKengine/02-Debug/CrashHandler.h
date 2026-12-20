#pragma once

namespace CrashHandler
{
    /** @brief 未処理のSEH、std::terminateをログとminidumpへ記録します。 */
    void Install();
}
