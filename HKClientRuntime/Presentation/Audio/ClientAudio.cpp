#include "ClientAudio.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

#include "02-Debug/Logger.h"
#include "08-Platform/DataPathResolver.h"
#include "14-Audio/AudioMath.h"

namespace
{
    constexpr char SOUND_DIRECTORY[] = "Data/Sounds";
    constexpr float REFERENCE_DISTANCE = 3.0f; //!< この距離までは音量を落としません。
    constexpr float MAX_DISTANCE = 80.0f; //!< この距離で聞こえなくなります。
    constexpr float MIN_AUDIBLE_GAIN = 0.01f; //!< これ未満の音量はボイスを消費しないよう鳴らしません。

    // 効果音の列挙値を登録名へ変換する関数
    std::string ToSoundKey(GAME_SOUND _sound)
    {
        const char* fileName = GetGameSoundFileName(_sound);
        if (fileName != nullptr)
        {
            return fileName;
        }
        return {};
    }
}

bool ClientAudio::Initialize()
{
    const bool isAvailable = m_audioSystem.Initialize();
    // デバイスが無くても読み込みは行い、欠けたファイルを早期に検出します。
    int loadedCount = 0;
    for (std::size_t index = 0; index < static_cast<std::size_t>(GAME_SOUND::COUNT); ++index)
    {
        const GAME_SOUND sound = static_cast<GAME_SOUND>(index);
        const std::filesystem::path path =
            DataPathResolver::Resolve(std::filesystem::path(SOUND_DIRECTORY) / GetGameSoundFileName(sound));
        if (m_audioSystem.LoadSound(ToSoundKey(sound), path))
        {
            ++loadedCount;
        }
    }
    Logger::Info("[ClientAudio] Loaded " + std::to_string(loadedCount) + " / "
        + std::to_string(static_cast<int>(GAME_SOUND::COUNT)) + " sounds.");
    ApplyVolumes(m_volumes);
    return isAvailable;
}

void ClientAudio::Shutdown()
{
    m_audioSystem.Shutdown();
}

void ClientAudio::Update()
{
    m_audioSystem.Update();
}

void ClientAudio::SetListener(const Vector3& _position, float _yawDegrees)
{
    m_listenerPosition = _position;
    m_listenerYawDegrees = _yawDegrees;
}

void ClientAudio::Play(GAME_SOUND _sound, float _volume, float _pitchVariation)
{
    SoundPlayParams params;
    params.m_volume = _volume;
    params.m_pitch = ResolvePitch(_pitchVariation);
    params.m_bus = AUDIO_BUS::SFX;
    (void)m_audioSystem.Play(ToSoundKey(_sound), params);
}

void ClientAudio::PlayAt(GAME_SOUND _sound, const Vector3& _position, float _volume, float _pitchVariation)
{
    const Vector3 offset = _position - m_listenerPosition;
    const float distance = std::sqrt(offset.x * offset.x + offset.y * offset.y + offset.z * offset.z);
    const float gain = _volume * AudioMath::ComputeDistanceGain(distance, REFERENCE_DISTANCE, MAX_DISTANCE);
    if (gain < MIN_AUDIBLE_GAIN)
    {
        return;
    }

    // 近い音は左右へ振り切らず、真横でも反対側の耳へ少し残します。
    const float panStrength = std::clamp(distance / REFERENCE_DISTANCE, 0.0f, 1.0f) * 0.8f;
    SoundPlayParams params;
    params.m_volume = gain;
    params.m_pan = AudioMath::ComputeStereoPan(m_listenerPosition, m_listenerYawDegrees, _position) * panStrength;
    params.m_pitch = ResolvePitch(_pitchVariation);
    params.m_bus = AUDIO_BUS::SFX;
    (void)m_audioSystem.Play(ToSoundKey(_sound), params);
}

void ClientAudio::PlayUi(GAME_SOUND _sound)
{
    SoundPlayParams params;
    params.m_bus = AUDIO_BUS::UI;
    (void)m_audioSystem.Play(ToSoundKey(_sound), params);
}

void ClientAudio::ApplyVolumes(const AudioVolumeSettings& _volumes)
{
    m_volumes = _volumes;
    m_audioSystem.SetMasterVolume(AudioMath::SliderToGain(_volumes.m_master));
    m_audioSystem.SetBusVolume(AUDIO_BUS::SFX, AudioMath::SliderToGain(_volumes.m_effects));
    m_audioSystem.SetBusVolume(AUDIO_BUS::UI, AudioMath::SliderToGain(_volumes.m_interface));
}

const AudioVolumeSettings& ClientAudio::GetVolumes() const
{
    return m_volumes;
}

bool ClientAudio::IsAvailable() const
{
    return m_audioSystem.IsInitialized();
}

float ClientAudio::ResolvePitch(float _pitchVariation)
{
    if (!std::isfinite(_pitchVariation) || _pitchVariation <= 0.0f)
    {
        return 1.0f;
    }
    // 連射や足音が機械的に同じ音に聞こえないよう、再生速度を少しだけ揺らします。
    std::uniform_real_distribution<float> distribution(-_pitchVariation, _pitchVariation);
    return 1.0f + distribution(m_random);
}
