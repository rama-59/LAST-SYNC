#pragma once

#include <string>

struct UiLayout;

/** @brief HKUI形式の読み書きを管理します。 */
namespace UiLayoutSerializer
{
    bool Load(const std::string& _filePath, UiLayout& _layout);
    bool Save(const std::string& _filePath, const UiLayout& _layout);
    bool IsValid(const UiLayout& _layout);
}

