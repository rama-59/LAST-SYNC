struct VSIn {
	float3 m_pos : POSITION0;
	float3 m_normal : NORMAL0;
	float2 m_uv : TEXCOORD0;
	float3 m_tangent : TANGENT0;
	int4 m_boneIndex : BLENDINDICES0;
	float4 m_boneWeight : BLENDWEIGHT0;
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
cbuffer Bone : register(b3) {
	float4x4 boneMatrices[256];
};
VSOut main(VSIn _vin) {
	VSOut vout;
	float4 skinnedPos = 0;
	float3 skinnedNrm = 0;
	float3 skinnedTangent = 0;
	float totalWeight = 0;
	[unroll]
	for (int i = 0; i < 4; ++i) {
		// 未割り当てのボーンや配列外の番号は参照しません。
		if (_vin.m_boneIndex[i] < 0 || _vin.m_boneIndex[i] >= 256)
		{
			continue;
		}
		float weight = _vin.m_boneWeight[i];
		float4x4 boneMatrix = boneMatrices[_vin.m_boneIndex[i]];
		skinnedPos += weight * mul(float4(_vin.m_pos, 1.0f), boneMatrix);
		skinnedNrm += weight * mul(_vin.m_normal, (float3x3)boneMatrix);
		skinnedTangent += weight * mul(_vin.m_tangent, (float3x3)boneMatrix);
		totalWeight += weight;
	}
	// 有効な重みがほぼない頂点は、変形前の位置と向きを使います。
	if (totalWeight < 1e-4f) {
		skinnedPos = float4(_vin.m_pos, 1.0f);
		skinnedNrm = _vin.m_normal;
		skinnedTangent = _vin.m_tangent;
	}
	float4 worldPosition = mul(skinnedPos, world);
	vout.m_pos = worldPosition;
	vout.m_pos = mul(vout.m_pos, view);
	vout.m_pos = mul(vout.m_pos, proj);
	vout.m_worldPos = worldPosition.xyz;
	vout.m_worldNormal = normalize(mul(skinnedNrm, (float3x3)world));
	vout.m_worldTangent = normalize(mul(skinnedTangent, (float3x3)world));
	vout.m_uv = _vin.m_uv;
	return vout;
}
