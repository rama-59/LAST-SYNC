Texture2D SourceTexture : register(t0);
SamplerState LinearSampler : register(s0);

struct PSInput
{
    float4 m_position : SV_POSITION;
    float2 m_texcoord : TEXCOORD0;
};

float4 main(PSInput _input) : SV_TARGET
{
    const float3 color = SourceTexture.Sample(LinearSampler, _input.m_texcoord).rgb;
    const float luminance = dot(color, float3(0.299f, 0.587f, 0.114f));
    return float4(luminance, luminance, luminance, 1.0f);
}
