#define HK_MODEL_SURFACE
#include "Common.hlsli"

struct PSIn {
	float4 m_pos : SV_POSITION;
	float2 m_uv : TEXCOORD0;
	float3 m_worldPos : TEXCOORD1;
	float3 m_worldNormal : NORMAL0;
	float3 m_worldTangent : TANGENT0;
};
Texture2D modelTexture : register(t0);
Texture2D normalTexture : register(t1);
SamplerState modelSampler : register(s0);
float4 main(PSIn _pin) : SV_TARGET0 {
    // 可視部分の深度を保存し、後段でモデルの外側だけを縁取ります。
    if (surfaceDepthMask > 0.5f) return 1.0f - _pin.m_pos.z;
    // 固定の画素パターンで抜き、味方の背後の色と深度を残します。
    if (surfaceCoverage < 1.0f)
    {
        static const uint bayer[16] = {0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
        uint2 pixel = (uint2)_pin.m_pos.xy & 3u;
        clip(surfaceCoverage - (bayer[pixel.x + 4 * pixel.y] + 0.5f) / 16.0f);
    }
    if (surfaceSolid > 0.5f) return float4(surfaceAccent.rgb, 1.0f);
	float3 baseColor = matDiffuse.rgb;
	// テクスチャがある素材だけ、素材色へサンプルした色を掛けます。
	if (matFlags.x > 0.5f) {
		float4 tex = modelTexture.Sample(modelSampler, _pin.m_uv);
		baseColor *= tex.rgb;
	}
	float3 normal = normalize(_pin.m_worldNormal);
	// 法線マップがある場合は、頂点法線を表面の細かな向きで補正します。
	if (matFlags.y > 0.5f)
	{
		float3 tangent = normalize(_pin.m_worldTangent - normal * dot(normal, _pin.m_worldTangent));
		float3 bitangent = normalize(cross(normal, tangent));
		float3 normalSample = normalTexture.Sample(modelSampler, _pin.m_uv).xyz * 2.0f - 1.0f;
		normal = normalize(
			tangent * normalSample.x
			+ bitangent * normalSample.y
			+ normal * normalSample.z);
    }
    const float shadowFactor = CalculateShadowFactor(normal, _pin.m_worldPos);
    float3 lit;
    if (shadowParameters.w > 0.5f)
    {
        lit = CalculateShadowedDiffuseLighting(baseColor, normal, shadowFactor);
    }
    else
    {
        lit = CalculateDiffuseLighting(baseColor, normal);
    }
    lit += CalculateSpecularLighting(normal, _pin.m_worldPos) * shadowFactor;
	return float4(lit, matDiffuse.a * modelColor.a);
}
