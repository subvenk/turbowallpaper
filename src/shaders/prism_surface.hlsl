Texture2D Photo : register(t0);
Texture2D Depth : register(t1);
SamplerState LinearClamp : register(s0);

cbuffer View : register(b0) {
    float4 source;
    float4 destination;
    float2 travel;
    float strength;
    float invertDepth;
    float zoom;
    float focus;
    float2 texel;
};

struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
};

VertexOutput Vertex(uint id : SV_VertexID) {
    VertexOutput result;
    result.uv = float2((id << 1) & 2, id & 2);
    result.position = float4(result.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return result;
}

float4 Pixel(VertexOutput input) : SV_Target {
    float2 coord = (input.uv - destination.xy) / destination.zw;
    if (any(coord < 0) || any(coord > 1)) return float4(0, 0, 0, 1);
    float2 uv = lerp(source.xy, source.zw, coord);
    uv = lerp(uv, 0.5, zoom);
    if (any(travel != 0)) {
        // Overscan accounts for the maximum possible sampling offset.
        uv = lerp(uv, 0.5, min(max(abs(travel.x), abs(travel.y)) * 2.4, 0.14));
        // Sample the continuous motion field in the translated image's coordinates.
        // A per-pixel edge mask would pin silhouettes and split their outlines.
        uv -= travel * 0.20;
        float center = Depth.SampleLevel(LinearClamp, uv, 0).r;
        center = lerp(center, 1.0-center, invertDepth);
        uv -= travel * (center * 0.80 * strength);
    }
    float3 rgb = Photo.Sample(LinearClamp, uv).rgb;
    if (focus > 0) {
        float depth = Depth.SampleLevel(LinearClamp, uv, 0).g;
        depth = lerp(depth, 1.0-depth, invertDepth);
        float2 blur = texel * (1.0 - depth) * focus * 7.0;
        rgb = (rgb * 4.0 +
            Photo.Sample(LinearClamp, uv + blur).rgb +
            Photo.Sample(LinearClamp, uv - blur).rgb +
            Photo.Sample(LinearClamp, uv + float2(blur.x, -blur.y)).rgb +
            Photo.Sample(LinearClamp, uv + float2(-blur.x, blur.y)).rgb) / 8.0;
    }
    return float4(rgb, 1.0);
}
