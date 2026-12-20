#ifndef HKFRAMEWORK_SHADOW_HLSLI
#define HKFRAMEWORK_SHADOW_HLSLI

cbuffer Shadow : register(b4)
{
    float4x4 shadowView;
    float4x4 shadowProjection;
    float4 shadowParameters; //!< xが定数バイアス、yが法線オフセット、zが解像度、wが有効フラグです。
    float4 shadowAmbient; //!< 影の中でも残す環境光の色と強さです。
};

Texture2D shadowMap : register(t2);
SamplerComparisonState shadowSampler : register(s1);

/** @brief PCF 3x3でライト空間のシャドウ係数を計算します。 */
float CalculateShadowFactor(float3 _normal, float3 _worldPosition)
{
    if (shadowParameters.w < 0.5f)
    {
        return 1.0f;
    }

    const float3 offsetPosition = _worldPosition + normalize(_normal) * shadowParameters.y;
    float4 lightPosition = mul(float4(offsetPosition, 1.0f), shadowView);
    lightPosition = mul(lightPosition, shadowProjection);
    // 射影除算が不安定になる位置では、影を付けずに返します。
    if (lightPosition.w <= 0.00001f)
    {
        return 1.0f;
    }

    const float3 ndc = lightPosition.xyz / lightPosition.w;
    float2 uv = ndc.xy * 0.5f + 0.5f;
    uv.y = 1.0f - uv.y;
    // シャドウマップに収まらない位置は、比較できる深度がありません。
    if (ndc.z < 0.0f || ndc.z > 1.0f
        || uv.x < 0.0f || uv.x > 1.0f
        || uv.y < 0.0f || uv.y > 1.0f)
    {
        return 1.0f;
    }

    const float2 texel = 1.0f / max(shadowParameters.z, 1.0f);
    const float comparisonDepth = ndc.z - shadowParameters.x;
    float visibility = 0.0f;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            visibility += shadowMap.SampleCmpLevelZero(
                shadowSampler,
                uv + float2(x, y) * texel,
                comparisonDepth);
        }
    }
    return visibility / 9.0f;
}

#endif
