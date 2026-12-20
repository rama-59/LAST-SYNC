Texture2D SourceTexture : register(t0);
SamplerState LinearSampler : register(s0);

struct PSInput
{
    float4 m_position : SV_POSITION;
    float2 m_texcoord : TEXCOORD0;
};

float4 main(PSInput _input) : SV_TARGET
{
    return SourceTexture.Sample(LinearSampler, _input.m_texcoord);
}
