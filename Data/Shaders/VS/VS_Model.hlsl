struct VSIn {
	float3 m_pos : POSITION0;
	float3 m_normal : NORMAL0;
	float2 m_uv : TEXCOORD0;
	float3 m_tangent : TANGENT0;
};
struct VSOut {
	float4 m_pos : SV_POSITION;
	float2 m_uv : TEXCOORD0;
	float3 m_worldPos : TEXCOORD1;
	float3 m_worldNormal : NORMAL0;
	float3 m_worldTangent : TANGENT0;
};
cbuffer Matrix : register(b0) {
	float4x4 world;
	float4x4 view;
	float4x4 proj;
};
VSOut main(VSIn _vin) {
	VSOut vout;
	float4 worldPosition = mul(float4(_vin.m_pos, 1.0f), world);
	vout.m_pos = worldPosition;
	vout.m_pos = mul(vout.m_pos, view);
	vout.m_pos = mul(vout.m_pos, proj);
	vout.m_worldPos = worldPosition.xyz;
	vout.m_worldNormal = normalize(mul(_vin.m_normal, (float3x3)world));
	vout.m_worldTangent = normalize(mul(_vin.m_tangent, (float3x3)world));
	vout.m_uv = _vin.m_uv;
	return vout;
}
