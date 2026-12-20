Texture2D SourceTexture : register(t0);
SamplerState LinearSampler : register(s0);

struct PSInput
{
    float4 m_position : SV_POSITION;
    float2 m_texcoord : TEXCOORD0;
};

float4 main(PSInput _input) : SV_TARGET
{
    const float4 color = SourceTexture.Sample(LinearSampler, _input.m_texcoord);
    const float2 centered = _input.m_texcoord * 2.0f - 1.0f;
    const float distanceFromCenter = length(centered);
    const float vignette = 1.0f - smoothstep(0.35f, 1.25f, distanceFromCenter) * 0.35f;
    return float4(color.rgb * vignette, color.a);
}
