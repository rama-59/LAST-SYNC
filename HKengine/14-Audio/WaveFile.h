#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

/**
 * @brief WAVファイルのサンプル形式です。
 */
enum class WAVE_SAMPLE_FORMAT : std::uint8_t
{
    PCM = 0, //!< 整数PCMです。
    IEEE_FLOAT = 1, //!< 32bit浮動小数PCMです。
};

/**
 * @brief 再生可能な状態へ展開したWAVデータです。
 */
struct WaveData
{
    WAVE_SAMPLE_FORMAT m_sampleFormat = WAVE_SAMPLE_FORMAT::PCM; //!< サンプルの数値形式です。
    std::uint16_t m_channels = 0; //!< チャンネル数です。
    std::uint32_t m_sampleRate = 0; //!< 1秒あたりのサンプル数です。
    std::uint16_t m_bitsPerSample = 0; //!< 1サンプルのビット数です。
    std::uint16_t m_blockAlign = 0; //!< 全チャンネル1フレーム分のバイト数です。
    std::vector<std::uint8_t> m_samples; //!< dataチャンクのサンプル列です。

    /**
     * @brief 再生時間を秒で求めます。
     * @return 形式が不正な場合は0です。
     */
    float GetDurationSeconds() const;
};

/**
 * @brief RIFF/WAVEの読み込みを行う名前空間です。
 * @note XAudio2へそのまま渡せる8/16/24/32bit整数PCMと32bit浮動小数PCMだけを受け付けます。
 */
namespace WaveFile
{
    /**
     * @brief メモリ上のWAVバイト列を解析します。
     * @param[in] _bytes ファイル全体のバイト列です。
     * @param[out] _wave 解析結果です。失敗時の内容は未定義です。
     * @param[out] _error 失敗理由です。不要な場合はnullptrです。
     * @return 解析に成功した場合はtrueです。
     */
    bool Parse(std::span<const std::uint8_t> _bytes, WaveData& _wave, std::string* _error = nullptr);

    /**
     * @brief WAVファイルを読み込みます。
     * @param[in] _path 読み込むファイルパスです。
     * @param[out] _wave 解析結果です。
     * @param[out] _error 失敗理由です。不要な場合はnullptrです。
     * @return 読み込みと解析に成功した場合はtrueです。
     */
    bool Load(const std::filesystem::path& _path, WaveData& _wave, std::string* _error = nullptr);
}
