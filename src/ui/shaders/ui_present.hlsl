// The window's letterbox pass (src/ui/presenter.cpp): the game's 4:3 image, drawn into the viewport that holds it.
Texture2D image : register(t0);
SamplerState linear_clamp : register(s15);

void VSMain(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0)
{
    uv = float2(float((id << 1) & 2u), float(id & 2u));
    pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    pos.y = -pos.y;
}

float4 PSMain(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return float4(image.SampleLevel(linear_clamp, uv, 0).rgb, 1.0);
}
