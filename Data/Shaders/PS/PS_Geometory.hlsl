#include "Shadow.hlsli"

struct PSIn {
	float4 m_pos : SV_POSITION;
	float4 m_color : COLOR0;
	float3 m_worldPos : TEXCOORD0;
	float3 m_worldNormal : NORMAL0;
	// xがハーフランバートの拡散係数、yが影を受けるかのフラグです。
	float2 m_lighting : TEXCOORD1;
};
float4 main(PSIn _pin) : SV_TARGET0 {
	const float3 albedo = _pin.m_color.rgb;
	// 環境光は拡散係数を掛ける前の色から作ります。
	// 光に背を向けた面でも下限として残す必要があるためです。
	const float3 ambient = albedo * shadowAmbient.rgb * shadowAmbient.a;

	float shadowFactor;
	// 線やグリッドなど、影を受けない要素は元の明るさを保ちます。
	if (_pin.m_lighting.y < 0.5f)
	{
		shadowFactor = 1.0f;
	}
	else
	{
		shadowFactor = CalculateShadowFactor(_pin.m_worldNormal, _pin.m_worldPos);
	}
	// シャドウ係数は直接光だけへ掛けます。
	const float3 direct = albedo * _pin.m_lighting.x * shadowFactor;
	return float4(max(direct, ambient), _pin.m_color.a);
}
