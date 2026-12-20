Texture2D<float> visibleDepth : register(t0);

struct OutlinePixel
{
    float4 color : SV_TARGET;
    float depth : SV_DEPTH;
};

// モデル内の画素は保持し、シルエットから2画素以内の外周だけを着色します。
OutlinePixel main(float4 position : SV_POSITION)
{
    int2 pixel = int2(position.xy);
    if (visibleDepth.Load(int3(pixel, 0)) > 0.0f) discard;
    float nearest = 0.0f;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            if (x*x + y*y <= 4 && (x != 0 || y != 0))
                nearest = max(nearest, visibleDepth.Load(int3(pixel + int2(x,y), 0)));
        }
    }
    if (nearest == 0.0f) discard;
    OutlinePixel result;
    result.color = float4(1.0f, 0.43f, 0.075f, 1.0f);
    // 手前の壁の上に線がはみ出さないよう、元の輪郭の深度で合成します。
    result.depth = 1.0f - nearest;
    return result;
}
