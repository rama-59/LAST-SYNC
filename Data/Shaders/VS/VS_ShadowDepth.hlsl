struct VSIn {
	float3 m_pos : POSITION0;
	float3 m_normal : NORMAL0;
	float2 m_uv : TEXCOORD0;
	float3 m_tangent : TANGENT0;
};
struct VSOut { float4 m_pos : SV_POSITION; };
cbuffer Matrix : register(b0) {
	float4x4 world;
	float4x4 view;
	float4x4 proj;
};
VSOut main(VSIn _vin) {
	VSOut vout;
	vout.m_pos = mul(float4(_vin.m_pos, 1.0f), world);
	vout.m_pos = mul(vout.m_pos, view);
	vout.m_pos = mul(vout.m_pos, proj);
	return vout;
}
