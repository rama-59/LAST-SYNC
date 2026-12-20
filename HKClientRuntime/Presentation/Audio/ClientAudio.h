#pragma once

#include <cstdint>
#include <random>

#include "03-Math/Vector.h"
#include "14-Audio/AudioSystem.h"
#include "HKClientRuntime/Presentation/Audio/ClientAudioCues.h"

/**
 * @brief プレイヤーが変更できる音量です。値はすべて0～1のスライダー値です。
 */
struct AudioVolumeSettings
{
    float m_master = 0.8f; //!< 全体の音量です。
    float m_effects = 1.0f; //!< ゲーム内効果音の音量です。
    float m_interface = 0.7f; //!< メニュー操作音の音量です。
};

/**
 * @brief ゲームの出来事を効果音へ変換して鳴らすクライアント専用の窓口です。
 * @note 位置付きの音は最後に設定した聴取者から距離減衰とパンを計算します。
 */
class ClientAudio final
{
public:
    /**
     * @brief デバイスを初期化してData/Soundsの全効果音を読み込みます。
     * @return デバイスを利用できる場合はtrueです。失敗しても無音で続行できます。
     */
    bool Initialize();

    /** @brief 再生中の音とデバイスを解放します。 */
    void Shutdown();

    /** @brief 終わった音のボイスを再利用可能にします。毎フレーム呼び出します。 */
    void Update();

    /**
     * @brief 聴取者の位置と水平向きを設定します。
     * @param[in] _position 聴取者のワールド位置です。
     * @param[in] _yawDegrees 聴取者の水平向きです。
     */
    void SetListener(const Vector3& _position, float _yawDegrees);

    /**
     * @brief 聴取者自身が出す音を定位なしで鳴らします。
     * @param[in] _sound 鳴らす効果音です。
     * @param[in] _volume 音量倍率です。
     * @param[in] _pitchVariation 再生速度をランダムに揺らす幅です。0で揺らしません。
     */
    void Play(GAME_SOUND _sound, float _volume = 1.0f, float _pitchVariation = 0.0f);

    /**
     * @brief ワールド上の位置から聞こえる音を鳴らします。
     * @param[in] _sound 鳴らす効果音です。
     * @param[in] _position 音源のワールド位置です。
     * @param[in] _volume 音量倍率です。
     * @param[in] _pitchVariation 再生速度をランダムに揺らす幅です。
     */
    void PlayAt(GAME_SOUND _sound, const Vector3& _position, float _volume = 1.0f, float _pitchVariation = 0.05f);

    /** @brief メニュー操作音を鳴らします。 @param[in] _sound 鳴らす効果音です。 */
    void PlayUi(GAME_SOUND _sound);

    /** @brief 音量設定を反映します。 @param[in] _volumes 反映する音量です。 */
    void ApplyVolumes(const AudioVolumeSettings& _volumes);

    /** @brief 現在の音量設定を取得します。 @return 最後に反映した音量です。 */
    const AudioVolumeSettings& GetVolumes() const;

    /** @brief デバイスを利用できるか確認します。 @return 再生可能な場合はtrueです。 */
    bool IsAvailable() const;

private:
    /** @brief 揺らし幅から再生速度を決めます。 */
    float ResolvePitch(float _pitchVariation);

    AudioSystem m_audioSystem;
    AudioVolumeSettings m_volumes;
    Vector3 m_listenerPosition{};
    float m_listenerYawDegrees = 0.0f;
    std::minstd_rand m_random{ 0x484BU };
};
