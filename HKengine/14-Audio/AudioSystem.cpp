#include "AudioSystem.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <objbase.h>
#include <xaudio2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <vector>

#include "02-Debug/Logger.h"
#include "14-Audio/AudioMath.h"
#include "14-Audio/WaveFile.h"

#pragma comment(lib, "xaudio2.lib")
#pragma comment(lib, "ole32.lib")

namespace
{
    constexpr float MIN_PITCH = 0.5f;
    constexpr float MAX_PITCH = 2.0f;
    constexpr UINT32 BUS_CHANNELS = 2; //!< 定位のため各系統はステレオで混合します。

    // WAVデータからXAudio2のフォーマット記述を作る関数
    WAVEFORMATEX MakeFormat(const WaveData& _wave)
    {
        WAVEFORMATEX format{};
        if (_wave.m_sampleFormat == WAVE_SAMPLE_FORMAT::IEEE_FLOAT)
        {
            format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        }
        else
        {
            format.wFormatTag = WAVE_FORMAT_PCM;
        }
        format.nChannels = _wave.m_channels;
        format.nSamplesPerSec = _wave.m_sampleRate;
        format.wBitsPerSample = _wave.m_bitsPerSample;
        format.nBlockAlign = _wave.m_blockAlign;
        format.nAvgBytesPerSec = _wave.m_sampleRate * _wave.m_blockAlign;
        format.cbSize = 0;
        return format;
    }

    // 同じボイスを使い回せるフォーマットか比較する関数
    bool IsSameFormat(const WAVEFORMATEX& _left, const WAVEFORMATEX& _right)
    {
        return _left.wFormatTag == _right.wFormatTag
            && _left.nChannels == _right.nChannels
            && _left.nSamplesPerSec == _right.nSamplesPerSec
            && _left.wBitsPerSample == _right.wBitsPerSample;
    }

    // HRESULTをログ用の16進表記へ変換する関数
    std::string FormatHresult(HRESULT _result)
    {
        char buffer[16]{};
        std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(_result));
        return buffer;
    }
}

/**
 * @brief XAudio2の型をヘッダーへ漏らさないための実装本体です。
 */
struct AudioSystem::Impl
{
    /** @brief 使い回すソースボイス1つ分の状態です。 */
    struct VoiceSlot
    {
        IXAudio2SourceVoice* m_voice = nullptr;
        WAVEFORMATEX m_format{};
        AUDIO_BUS m_bus = AUDIO_BUS::SFX;
        std::uint64_t m_startedOrder = 0; //!< 上限時に最も古い音を止めるための開始順です。
        bool m_isBusy = false;
    };

    IXAudio2* m_engine = nullptr;
    IXAudio2MasteringVoice* m_masteringVoice = nullptr;
    std::array<IXAudio2SubmixVoice*, static_cast<std::size_t>(AUDIO_BUS::COUNT)> m_busVoices{};
    std::vector<VoiceSlot> m_slots;
    std::unordered_map<std::string, std::shared_ptr<WaveData>> m_sounds;
    std::size_t m_maxVoices = 32;
    std::uint64_t m_nextStartedOrder = 1;
    bool m_hasComInitialized = false;

    // 再生を終えたボイスを空き状態へ戻す関数
    void RefreshBusyFlags()
    {
        for (VoiceSlot& slot : m_slots)
        {
            if (!slot.m_isBusy || slot.m_voice == nullptr)
            {
                continue;
            }
            XAUDIO2_VOICE_STATE state{};
            slot.m_voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (state.BuffersQueued == 0)
            {
                slot.m_isBusy = false;
            }
        }
    }

    // 系統とフォーマットに合うボイスを空きから探すか新しく作る関数
    VoiceSlot* AcquireSlot(const WAVEFORMATEX& _format, AUDIO_BUS _bus)
    {
        RefreshBusyFlags();
        for (VoiceSlot& slot : m_slots)
        {
            if (!slot.m_isBusy && slot.m_bus == _bus && IsSameFormat(slot.m_format, _format))
            {
                return &slot;
            }
        }

        if (m_slots.size() >= m_maxVoices)
        {
            // 上限では最も古く始まった音を捨て、新しい音を優先します。
            auto oldest = std::min_element(m_slots.begin(), m_slots.end(),
                [](const VoiceSlot& _left, const VoiceSlot& _right)
                {
                    // 空きスロットを最優先で再利用します。
                    if (_left.m_isBusy != _right.m_isBusy)
                    {
                        return !_left.m_isBusy;
                    }
                    return _left.m_startedOrder < _right.m_startedOrder;
                });
            oldest->m_voice->DestroyVoice();
            m_slots.erase(oldest);
        }

        XAUDIO2_SEND_DESCRIPTOR send{ 0, m_busVoices[static_cast<std::size_t>(_bus)] };
        XAUDIO2_VOICE_SENDS sends{ 1, &send };
        IXAudio2SourceVoice* voice = nullptr;
        const HRESULT result = m_engine->CreateSourceVoice(
            &voice, &_format, 0, MAX_PITCH, nullptr, &sends, nullptr);
        if (FAILED(result))
        {
            Logger::Warning("[Audio] CreateSourceVoice failed: " + FormatHresult(result));
            return nullptr;
        }
        m_slots.push_back(VoiceSlot{ voice, _format, _bus, 0, false });
        return &m_slots.back();
    }

    // 全ボイスとデバイスを解放する関数
    void Release()
    {
        for (VoiceSlot& slot : m_slots)
        {
            if (slot.m_voice != nullptr)
            {
                slot.m_voice->DestroyVoice();
            }
        }
        m_slots.clear();
        for (IXAudio2SubmixVoice*& busVoice : m_busVoices)
        {
            if (busVoice != nullptr)
            {
                busVoice->DestroyVoice();
                busVoice = nullptr;
            }
        }
        if (m_masteringVoice != nullptr)
        {
            m_masteringVoice->DestroyVoice();
            m_masteringVoice = nullptr;
        }
        if (m_engine != nullptr)
        {
            m_engine->Release();
            m_engine = nullptr;
        }
        if (m_hasComInitialized)
        {
            CoUninitialize();
            m_hasComInitialized = false;
        }
    }
};

AudioSystem::AudioSystem()
    : m_impl(std::make_unique<Impl>())
{
}

AudioSystem::~AudioSystem()
{
    Shutdown();
}

bool AudioSystem::Initialize(std::size_t _maxVoices)
{
    if (IsInitialized())
    {
        return true;
    }
    m_impl->m_maxVoices = (std::max)(_maxVoices, std::size_t{ 1 });

    // 既に別のモードで初期化済みのスレッドでも、XAudio2自体は利用できます。
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_impl->m_hasComInitialized = SUCCEEDED(comResult);

    HRESULT result = XAudio2Create(&m_impl->m_engine, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(result))
    {
        Logger::Warning("[Audio] XAudio2Create failed: " + FormatHresult(result) + ". Audio is disabled.");
        m_impl->Release();
        return false;
    }

    result = m_impl->m_engine->CreateMasteringVoice(&m_impl->m_masteringVoice);
    if (FAILED(result))
    {
        // 出力デバイスが無いPCでもゲームは続行します。
        Logger::Warning("[Audio] No audio output device: " + FormatHresult(result) + ". Audio is disabled.");
        m_impl->Release();
        return false;
    }

    XAUDIO2_VOICE_DETAILS masterDetails{};
    m_impl->m_masteringVoice->GetVoiceDetails(&masterDetails);
    for (IXAudio2SubmixVoice*& busVoice : m_impl->m_busVoices)
    {
        result = m_impl->m_engine->CreateSubmixVoice(
            &busVoice, BUS_CHANNELS, masterDetails.InputSampleRate);
        if (FAILED(result))
        {
            Logger::Warning("[Audio] CreateSubmixVoice failed: " + FormatHresult(result) + ". Audio is disabled.");
            m_impl->Release();
            return false;
        }
    }

    Logger::Info("[Audio] XAudio2 initialized. Output = "
        + std::to_string(masterDetails.InputChannels) + "ch "
        + std::to_string(masterDetails.InputSampleRate) + "Hz");
    return true;
}

void AudioSystem::Shutdown()
{
    if (m_impl)
    {
        m_impl->Release();
    }
}

bool AudioSystem::IsInitialized() const
{
    return m_impl->m_engine != nullptr && m_impl->m_masteringVoice != nullptr;
}

bool AudioSystem::LoadSound(const std::string& _name, const std::filesystem::path& _path)
{
    WaveData wave;
    std::string error;
    if (!WaveFile::Load(_path, wave, &error))
    {
        Logger::Warning("[Audio] Could not load " + _path.string() + ": " + error);
        return false;
    }
    RegisterSound(_name, std::move(wave));
    return true;
}

void AudioSystem::RegisterSound(const std::string& _name, WaveData _wave)
{
    m_impl->m_sounds[_name] = std::make_shared<WaveData>(std::move(_wave));
}

bool AudioSystem::HasSound(const std::string& _name) const
{
    return m_impl->m_sounds.contains(_name);
}

bool AudioSystem::Play(const std::string& _name, const SoundPlayParams& _params)
{
    if (!IsInitialized() || !std::isfinite(_params.m_volume) || _params.m_volume <= 0.0f)
    {
        return false;
    }
    const auto found = m_impl->m_sounds.find(_name);
    if (found == m_impl->m_sounds.end())
    {
        return false;
    }

    const WaveData& wave = *found->second;
    const WAVEFORMATEX format = MakeFormat(wave);
    Impl::VoiceSlot* slot = m_impl->AcquireSlot(format, _params.m_bus);
    if (slot == nullptr)
    {
        return false;
    }

    // 行列は[出力チャンネル][入力チャンネル]の並びです。
    float leftGain = 1.0f;
    float rightGain = 1.0f;
    AudioMath::ComputePanGains(_params.m_pan, leftGain, rightGain);
    // 中央で左右とも0.707になるため、中央の音量が1になるよう補正します。
    constexpr float CENTER_COMPENSATION = 1.41421356f;
    leftGain *= CENTER_COMPENSATION;
    rightGain *= CENTER_COMPENSATION;
    IXAudio2SubmixVoice* destination = m_impl->m_busVoices[static_cast<std::size_t>(_params.m_bus)];
    if (wave.m_channels == 1)
    {
        const float matrix[2] = { leftGain, rightGain };
        slot->m_voice->SetOutputMatrix(destination, 1, BUS_CHANNELS, matrix);
    }
    else if (wave.m_channels == 2)
    {
        const float matrix[4] = { leftGain, 0.0f, 0.0f, rightGain };
        slot->m_voice->SetOutputMatrix(destination, 2, BUS_CHANNELS, matrix);
    }

    slot->m_voice->SetVolume(_params.m_volume);
    // 非有限の再生速度は等速へ戻してから、対応範囲へ収めます。
    float pitch = 1.0f;
    if (std::isfinite(_params.m_pitch))
    {
        pitch = _params.m_pitch;
    }
    slot->m_voice->SetFrequencyRatio(std::clamp(pitch, MIN_PITCH, MAX_PITCH));

    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes = static_cast<UINT32>(wave.m_samples.size());
    buffer.pAudioData = wave.m_samples.data();
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    const HRESULT result = slot->m_voice->SubmitSourceBuffer(&buffer);
    if (FAILED(result))
    {
        Logger::Warning("[Audio] SubmitSourceBuffer failed: " + FormatHresult(result));
        return false;
    }
    slot->m_voice->Start(0);
    slot->m_isBusy = true;
    slot->m_startedOrder = m_impl->m_nextStartedOrder++;
    return true;
}

void AudioSystem::Update()
{
    if (IsInitialized())
    {
        m_impl->RefreshBusyFlags();
    }
}

void AudioSystem::SetMasterVolume(float _gain)
{
    if (m_impl->m_masteringVoice != nullptr && std::isfinite(_gain))
    {
        m_impl->m_masteringVoice->SetVolume((std::max)(_gain, 0.0f));
    }
}

void AudioSystem::SetBusVolume(AUDIO_BUS _bus, float _gain)
{
    const std::size_t index = static_cast<std::size_t>(_bus);
    if (index < m_impl->m_busVoices.size()
        && m_impl->m_busVoices[index] != nullptr
        && std::isfinite(_gain))
    {
        m_impl->m_busVoices[index]->SetVolume((std::max)(_gain, 0.0f));
    }
}

std::size_t AudioSystem::GetActiveVoiceCount() const
{
    return static_cast<std::size_t>(std::count_if(
        m_impl->m_slots.begin(), m_impl->m_slots.end(),
        [](const Impl::VoiceSlot& _slot) { return _slot.m_isBusy; }));
}
