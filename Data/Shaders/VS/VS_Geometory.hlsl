struct VSIn {
	float3 m_pos : POSITION0;
	float4 m_color : COLOR0;
	float3 m_normal : NORMAL0;
};
struct VSOut {
	float4 m_pos : SV_POSITION;
	float4 m_color : COLOR0;
	float3 m_worldPos : TEXCOORD0;
	float3 m_worldNormal : NORMAL0;
	// xがハーフランバートの拡散係数、yが影を受けるかのフラグです。
	float2 m_lighting : TEXCOORD1;
};
cbuffer Matrix : register(b0) {
	float4x4 world;
	float4x4 view;
	float4x4 proj;
};
cbuffer Param : register(b1) {
	float4 color;
	float4 light;
};
VSOut main(VSIn _vin) {
	VSOut vout;
	float4 worldPosition = mul(float4(_vin.m_pos, 1.0f), world);
	vout.m_pos = mul(worldPosition, view);
	vout.m_pos = mul(vout.m_pos, proj);

	float3 n = normalize(mul(_vin.m_normal, (float3x3)world));
	float3 l = normalize(light.xyz);
	float diffuse = dot(n, l) * 0.5f + 0.5f;
	diffuse = saturate(diffuse + light.w);

	// 拡散係数を焼き込むと環境光の下限が計算できないため、素の色のまま渡します。
	vout.m_color = _vin.m_color * color;
	vout.m_worldPos = worldPosition.xyz;
	vout.m_worldNormal = n;
	vout.m_lighting.x = diffuse;
	// light.wはライティング無効フラグです。線やグリッドには影を落としません。
	if (light.w > 0.5f)
	{
		vout.m_lighting.y = 0.0f;
	}
	else
	{
		vout.m_lighting.y = 1.0f;
	}

	return vout;
}
