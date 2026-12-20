#include "WaveFile.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace
{
    constexpr std::uint16_t FORMAT_TAG_PCM = 0x0001;
    constexpr std::uint16_t FORMAT_TAG_IEEE_FLOAT = 0x0003;
    constexpr std::uint16_t FORMAT_TAG_EXTENSIBLE = 0xFFFE;
    constexpr std::size_t CHUNK_HEADER_SIZE = 8;
    constexpr std::size_t FMT_MIN_SIZE = 16;
    constexpr std::size_t FMT_EXTENSIBLE_MIN_SIZE = 40;
    constexpr std::size_t SUBFORMAT_OFFSET = 24; //!< fmtチャンク内のSubFormat GUIDの位置です。

    // リトルエンディアンの16bit値を読み取る関数
    std::uint16_t ReadU16(const std::uint8_t* _data)
    {
        return static_cast<std::uint16_t>(_data[0] | (_data[1] << 8));
    }

    // リトルエンディアンの32bit値を読み取る関数
    std::uint32_t ReadU32(const std::uint8_t* _data)
    {
        return static_cast<std::uint32_t>(_data[0])
            | (static_cast<std::uint32_t>(_data[1]) << 8)
            | (static_cast<std::uint32_t>(_data[2]) << 16)
            | (static_cast<std::uint32_t>(_data[3]) << 24);
    }

    // 失敗理由を設定してfalseを返す関数
    bool Fail(std::string* _error, const char* _message)
    {
        if (_error != nullptr)
        {
            *_error = _message;
        }
        return false;
    }
}

float WaveData::GetDurationSeconds() const
{
    if (m_blockAlign == 0 || m_sampleRate == 0)
    {
        return 0.0f;
    }
    return static_cast<float>(m_samples.size() / m_blockAlign) / static_cast<float>(m_sampleRate);
}

bool WaveFile::Parse(std::span<const std::uint8_t> _bytes, WaveData& _wave, std::string* _error)
{
    if (_bytes.size() < 12
        || std::memcmp(_bytes.data(), "RIFF", 4) != 0
        || std::memcmp(_bytes.data() + 8, "WAVE", 4) != 0)
    {
        return Fail(_error, "Not a RIFF/WAVE file.");
    }

    bool hasFormat = false;
    bool hasData = false;
    std::uint16_t formatTag = 0;
    std::size_t offset = 12;
    while (offset + CHUNK_HEADER_SIZE <= _bytes.size())
    {
        const std::uint8_t* header = _bytes.data() + offset;
        const std::uint32_t chunkSize = ReadU32(header + 4);
        const std::size_t bodyOffset = offset + CHUNK_HEADER_SIZE;
        if (chunkSize > _bytes.size() - bodyOffset)
        {
            return Fail(_error, "Chunk exceeds the file size.");
        }
        const std::uint8_t* body = _bytes.data() + bodyOffset;

        if (std::memcmp(header, "fmt ", 4) == 0)
        {
            if (chunkSize < FMT_MIN_SIZE)
            {
                return Fail(_error, "fmt chunk is too small.");
            }
            formatTag = ReadU16(body);
            _wave.m_channels = ReadU16(body + 2);
            _wave.m_sampleRate = ReadU32(body + 4);
            _wave.m_blockAlign = ReadU16(body + 12);
            _wave.m_bitsPerSample = ReadU16(body + 14);
            if (formatTag == FORMAT_TAG_EXTENSIBLE)
            {
                if (chunkSize < FMT_EXTENSIBLE_MIN_SIZE)
                {
                    return Fail(_error, "Extensible fmt chunk is too small.");
                }
                // SubFormat GUIDの先頭2バイトが実際の形式タグです。
                formatTag = ReadU16(body + SUBFORMAT_OFFSET);
            }
            hasFormat = true;
        }
        else if (std::memcmp(header, "data", 4) == 0)
        {
            _wave.m_samples.assign(body, body + chunkSize);
            hasData = true;
        }

        // RIFFチャンクは偶数境界へ揃えます。
        offset = bodyOffset + chunkSize + (chunkSize & 1U);
    }

    if (!hasFormat)
    {
        return Fail(_error, "Missing fmt chunk.");
    }
    if (!hasData)
    {
        return Fail(_error, "Missing data chunk.");
    }

    if (formatTag == FORMAT_TAG_PCM)
    {
        _wave.m_sampleFormat = WAVE_SAMPLE_FORMAT::PCM;
        if (_wave.m_bitsPerSample != 8 && _wave.m_bitsPerSample != 16
            && _wave.m_bitsPerSample != 24 && _wave.m_bitsPerSample != 32)
        {
            return Fail(_error, "Unsupported PCM bit depth.");
        }
    }
    else if (formatTag == FORMAT_TAG_IEEE_FLOAT)
    {
        _wave.m_sampleFormat = WAVE_SAMPLE_FORMAT::IEEE_FLOAT;
        if (_wave.m_bitsPerSample != 32)
        {
            return Fail(_error, "Unsupported float bit depth.");
        }
    }
    else
    {
        return Fail(_error, "Unsupported format tag (compressed WAV is not supported).");
    }

    if (_wave.m_channels == 0 || _wave.m_channels > 8 || _wave.m_sampleRate == 0)
    {
        return Fail(_error, "Invalid channel count or sample rate.");
    }
    if (_wave.m_blockAlign != _wave.m_channels * (_wave.m_bitsPerSample / 8))
    {
        return Fail(_error, "Block align does not match the format.");
    }
    if (_wave.m_samples.size() % _wave.m_blockAlign != 0)
    {
        // 末尾の端数フレームは再生できないので切り捨てます。
        _wave.m_samples.resize(_wave.m_samples.size() - _wave.m_samples.size() % _wave.m_blockAlign);
    }
    if (_wave.m_samples.empty())
    {
        return Fail(_error, "data chunk is empty.");
    }
    return true;
}

bool WaveFile::Load(const std::filesystem::path& _path, WaveData& _wave, std::string* _error)
{
    std::ifstream stream(_path, std::ios::binary);
    if (!stream)
    {
        return Fail(_error, "Could not open the file.");
    }
    const std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>());
    return Parse(bytes, _wave, _error);
}
