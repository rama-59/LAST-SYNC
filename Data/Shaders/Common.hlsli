#ifndef HKFRAMEWORK_COMMON_HLSLI
#define HKFRAMEWORK_COMMON_HLSLI

cbuffer Param : register(b1)
{
    float4 modelColor;
    float4 light;
    float4 lightColorIntensity;
    float4 ambientColorIntensity;
    float4 specular;
    float4 cameraPosition;
#ifdef HK_MODEL_SURFACE
    float4 surfaceAccent;
    float surfaceCoverage;
    float surfaceSolid;
    float surfaceDepthMask;
    float surfacePadding;
#endif
};

cbuffer Material : register(b2)
{
    float4 matDiffuse;
    float4 matAmbient;
    float4 matFlags;
};

#include "Shadow.hlsli"

/** @brief 既存のハーフランバート係数を計算します。 */
float CalculateDiffuseFactor(float3 _normal)
{
    const float3 lightDirection = normalize(light.xyz);
    return saturate(dot(_normal, lightDirection) * 0.5f + 0.5f + light.w);
}

/** @brief 直接光のディフューズ色を計算します。 */
float3 CalculateDirectDiffuseLighting(float3 _baseColor, float3 _normal)
{
    const float diffuseFactor = CalculateDiffuseFactor(_normal);
    return _baseColor
        * modelColor.rgb
        * diffuseFactor
        * lightColorIntensity.rgb
        * lightColorIntensity.a;
}

/** @brief マテリアルとシーンの環境光を計算します。 */
float3 CalculateAmbientLighting(float3 _baseColor)
{
    const float3 materialAmbient = _baseColor * matAmbient.rgb;
    const float3 sceneAmbient = _baseColor
        * ambientColorIntensity.rgb
        * ambientColorIntensity.a;
    return max(materialAmbient, sceneAmbient);
}

/** @brief シーンの平行光源と環境光を使ったディフューズ色を計算します。 */
float3 CalculateDiffuseLighting(float3 _baseColor, float3 _normal)
{
    const float3 direct = CalculateDirectDiffuseLighting(_baseColor, _normal);
    return max(direct, CalculateAmbientLighting(_baseColor));
}

/** @brief 直接光だけへシャドウ係数を適用したディフューズ色を計算します。 */
float3 CalculateShadowedDiffuseLighting(
    float3 _baseColor,
    float3 _normal,
    float _shadowFactor)
{
    return max(
        CalculateDirectDiffuseLighting(_baseColor, _normal) * _shadowFactor,
        CalculateAmbientLighting(_baseColor));
}

/** @brief Blinn-Phongのスペキュラ色を計算します。 */
float3 CalculateSpecularLighting(float3 _normal, float3 _worldPosition)
{
    const float3 lightDirection = normalize(light.xyz);
    const float3 viewDirection = normalize(cameraPosition.xyz - _worldPosition);
    const float3 halfDirection = normalize(lightDirection + viewDirection);
    const float highlight = pow(
        saturate(dot(_normal, halfDirection)),
        max(specular.x, 1.0f));
    // ディフューズはハーフランバートで裏面も明るくなるため、
    // スペキュラは光の当たる面だけへ出します。
    const float facing = saturate(dot(_normal, lightDirection));
    return lightColorIntensity.rgb * highlight * specular.y * facing;
}

#endif
