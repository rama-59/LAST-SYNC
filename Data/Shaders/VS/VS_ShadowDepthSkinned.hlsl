struct VSIn {
	float3 m_pos : POSITION0;
	float3 m_normal : NORMAL0;
	float2 m_uv : TEXCOORD0;
	float3 m_tangent : TANGENT0;
	int4 m_boneIndex : BLENDINDICES0;
	float4 m_boneWeight : BLENDWEIGHT0;
};
struct VSOut { float4 m_pos : SV_POSITION; };
cbuffer Matrix : register(b0) {
	float4x4 world;
	float4x4 view;
	float4x4 proj;
};
cbuffer Bone : register(b3) { float4x4 boneMatrices[256]; };
VSOut main(VSIn _vin) {
	VSOut vout;
	float4 skinnedPosition = 0;
	float totalWeight = 0;
	[unroll]
	for (int i = 0; i < 4; ++i) {
		// 通常描画と同じ条件で無効なボーンを除外し、影の変形をそろえます。
		if (_vin.m_boneIndex[i] < 0 || _vin.m_boneIndex[i] >= 256)
		{
			continue;
		}
		const float weight = _vin.m_boneWeight[i];
		skinnedPosition += weight * mul(float4(_vin.m_pos, 1.0f), boneMatrices[_vin.m_boneIndex[i]]);
		totalWeight += weight;
	}
	// 有効な重みがほぼない頂点は、変形前の位置で影を描きます。
	if (totalWeight < 1e-4f)
	{
		skinnedPosition = float4(_vin.m_pos, 1.0f);
	}
	vout.m_pos = mul(skinnedPosition, world);
	vout.m_pos = mul(vout.m_pos, view);
	vout.m_pos = mul(vout.m_pos, proj);
	return vout;
}
