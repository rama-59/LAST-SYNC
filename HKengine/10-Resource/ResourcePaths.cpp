#include "ResourcePaths.h"

#include <algorithm>
#include <cctype>
#include <limits>

std::string ResourcePaths::NormalizeKey(const std::filesystem::path& _path)
{
    std::string key = _path.lexically_normal().generic_string();
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char _character)
    {
        return static_cast<char>(std::tolower(_character));
    });
    return key;
}

std::vector<std::filesystem::path> ResourcePaths::BuildTextureCandidates(
    const std::filesystem::path& _modelFilePath,
    const std::string& _textureNameFromMaterial)
{
    const std::filesystem::path texturePath(_textureNameFromMaterial);
    const std::filesystem::path modelDirectory = _modelFilePath.parent_path();
    return { texturePath, modelDirectory / texturePath, modelDirectory / texturePath.filename() };
}

bool ResourcePaths::TryParseEmbeddedTextureIndex(
    const std::string& _textureNameFromMaterial,
    unsigned int& _outIndex)
{
    if (_textureNameFromMaterial.size() < 2 || _textureNameFromMaterial.front() != '*')
    {
        return false;
    }

    unsigned long long value = 0;
    for (std::size_t index = 1; index < _textureNameFromMaterial.size(); ++index)
    {
        const unsigned char character = static_cast<unsigned char>(_textureNameFromMaterial[index]);
        if (!std::isdigit(character))
        {
            return false;
        }
        value = value * 10 + static_cast<unsigned int>(character - '0');
        if (value > (std::numeric_limits<unsigned int>::max)())
        {
            return false;
        }
    }
    _outIndex = static_cast<unsigned int>(value);
    return true;
}
