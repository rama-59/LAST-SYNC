#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

struct WaveData;

/**
 * @brief 音量を個別に調整する出力系統です。
 */
enum class AUDIO_BUS : std::uint8_t
{
    SFX = 0, //!< ゲーム内の効果音です。
    UI = 1, //!< メニュー操作音です。
    COUNT = 2,
};

/**
 * @brief 1回の再生に指定する値です。
 */
struct SoundPlayParams
{
    float m_volume = 1.0f; //!< 0以上の音量倍率です。
    float m_pan = 0.0f; //!< -1(左)～1(右)の定位です。
    float m_pitch = 1.0f; //!< 再生速度の倍率です。0.5～2.0へ丸めます。
    AUDIO_BUS m_bus = AUDIO_BUS::SFX; //!< 出力する系統です。
};

/**
 * @brief XAudio2で効果音を再生する薄い所有者です。
 * @note HKengineはサーバーにもリンクされますが、Initializeを呼ぶのはクライアントだけです。
 *       デバイスが無い環境ではInitializeがfalseを返し、以降の再生要求は何もしません。
 */
class AudioSystem final
{
public:
    AudioSystem();
    ~AudioSystem();
    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    /**
     * @brief オーディオデバイスを初期化します。
     * @param[in] _maxVoices 同時に鳴らせる音の上限です。
     * @return 初期化できた場合はtrueです。失敗時は無音で動作を続けられます。
     */
    bool Initialize(std::size_t _maxVoices = 32);

    /** @brief 再生中の音とデバイスを解放します。 */
    void Shutdown();

    /** @brief デバイスを初期化済みか確認します。 @return 再生可能な場合はtrueです。 */
    bool IsInitialized() const;

    /**
     * @brief WAVファイルを名前付きで登録します。
     * @param[in] _name 再生時に指定する名前です。
     * @param[in] _path 読み込むWAVファイルです。
     * @return 登録できた場合はtrueです。
     * @note デバイスが無くても読み込みは行い、ファイルの誤りを検出できるようにします。
     */
    bool LoadSound(const std::string& _name, const std::filesystem::path& _path);

    /**
     * @brief 展開済みのWAVデータを名前付きで登録します。
     * @param[in] _name 再生時に指定する名前です。
     * @param[in] _wave 登録するWAVデータです。
     */
    void RegisterSound(const std::string& _name, WaveData _wave);

    /** @brief 名前の音が登録済みか確認します。 @param[in] _name 確認する名前です。 @return 登録済みの場合はtrueです。 */
    bool HasSound(const std::string& _name) const;

    /**
     * @brief 登録済みの音を再生します。
     * @param[in] _name 再生する音の名前です。
     * @param[in] _params 音量・定位・速度・系統です。
     * @return 再生を開始した場合はtrueです。
     * @note 同時発音数の上限に達している場合は、最も古い音を止めて再生します。
     */
    bool Play(const std::string& _name, const SoundPlayParams& _params = {});

    /** @brief 再生の終わったボイスを再利用可能にします。毎フレーム呼び出します。 */
    void Update();

    /** @brief 全体の音量を設定します。 @param[in] _gain 0以上の音量倍率です。 */
    void SetMasterVolume(float _gain);

    /** @brief 系統ごとの音量を設定します。 @param[in] _bus 対象の系統です。 @param[in] _gain 0以上の音量倍率です。 */
    void SetBusVolume(AUDIO_BUS _bus, float _gain);

    /** @brief 再生中のボイス数を取得します。 @return 再生中のボイス数です。 */
    std::size_t GetActiveVoiceCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
