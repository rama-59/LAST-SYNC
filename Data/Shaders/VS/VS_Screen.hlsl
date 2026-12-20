struct VSInput
{
    float3 m_position : POSITION;
    float2 m_texcoord : TEXCOORD0;
};

struct VSOutput
{
    float4 m_position : SV_POSITION;
    float2 m_texcoord : TEXCOORD0;
};

VSOutput main(VSInput _input)
{
    VSOutput output;
    output.m_position = float4(_input.m_position, 1.0f);
    output.m_texcoord = _input.m_texcoord;
    return output;
}
