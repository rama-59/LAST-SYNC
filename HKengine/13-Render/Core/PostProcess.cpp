#include "PostProcess.h"

#include "10-Resource/ShaderLibrary.h"
#include "Shader.h"

bool PostProcess::Initialize()
{
    m_copyShader = std::static_pointer_cast<PixelShader>(
        ShaderLibrary::Load("PS/PS_ScreenCopy", SHADER_STAGE::PIXEL));
    m_grayscaleShader = std::static_pointer_cast<PixelShader>(
        ShaderLibrary::Load("PS/PS_ScreenGrayscale", SHADER_STAGE::PIXEL));
    m_vignetteShader = std::static_pointer_cast<PixelShader>(
        ShaderLibrary::Load("PS/PS_ScreenVignette", SHADER_STAGE::PIXEL));
    if (!m_copyShader || !m_grayscaleShader || !m_vignetteShader)
    {
        Shutdown();
        return false;
    }

    m_effect = POST_PROCESS_EFFECT::COPY;
    return true;
}

void PostProcess::Shutdown()
{
    m_vignetteShader.reset();
    m_grayscaleShader.reset();
    m_copyShader.reset();
    m_effect = POST_PROCESS_EFFECT::COPY;
}

void PostProcess::SetEffect(POST_PROCESS_EFFECT _effect)
{
    switch (_effect)
    {
    case POST_PROCESS_EFFECT::COPY:
    case POST_PROCESS_EFFECT::GRAYSCALE:
    case POST_PROCESS_EFFECT::VIGNETTE:
        m_effect = _effect;
        break;
    default:
        m_effect = POST_PROCESS_EFFECT::COPY;
        break;
    }
}

POST_PROCESS_EFFECT PostProcess::GetEffect() const
{
    return m_effect;
}

PixelShader* PostProcess::GetPixelShader() const
{
    switch (m_effect)
    {
    case POST_PROCESS_EFFECT::GRAYSCALE:
        return m_grayscaleShader.get();
    case POST_PROCESS_EFFECT::VIGNETTE:
        return m_vignetteShader.get();
    case POST_PROCESS_EFFECT::COPY:
    default:
        return m_copyShader.get();
    }
}
