cbuffer Controls : register(b0) {
    float4 adjustments;   // exposure factor, contrast, saturation, brightness
    float4 colors;        // temperature, tint, reciprocal gamma, vibrance
    float4 range;         // shadows, highlights, black level, vignette
    float4 detail;        // grain, aberration, sharpen, soft focus
    float4 bloom;         // intensity, threshold, radius, knee
    float4 image;         // inverse output size, light rays, LUT intensity
    float4 filter;        // blur direction in UV units
    float4 lut_scale;     // RGB input scale, texture coordinate scale
    float4 lut_offset;    // RGB input bias, half a LUT texel
};

Texture2D<float4> input_image : register(t0);
Texture2D<float4> small_bloom : register(t1);
Texture2D<float4> broad_bloom : register(t2);
Texture3D<float4> lut : register(t3);
SamplerState linear_clamp : register(s0);

struct Vertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

Vertex VS(uint index : SV_VertexID) {
    Vertex result;
    result.uv = float2((index << 1) & 2, index & 2);
    result.position = float4(result.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return result;
}

float3 linear_rgb(float3 srgb) {
    return lerp(srgb / 12.92, pow(max((srgb + .055) / 1.055, 0), 2.4), step(.04045, srgb));
}

float3 encoded_rgb(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

float luma(float3 rgb) {
    return dot(rgb, float3(.2126, .7152, .0722));
}

float3 graded(float3 rgb) {
    rgb *= adjustments.x;
    rgb += adjustments.w * .25;
    rgb = (rgb - .18) * adjustments.y + .18;
    rgb *= 1 + float3(colors.x * .20 + colors.y * .075, -colors.y * .15, -colors.x * .20 + colors.y * .075);
    float y = luma(rgb);
    float shade = 1 - smoothstep(.025, .5, y);
    float sun = smoothstep(.18, .95, y);
    rgb += range.z * .15 + range.x * shade * .20 + range.y * sun * .25;
    y = luma(rgb);
    float chroma = max(rgb.r, max(rgb.g, rgb.b)) - min(rgb.r, min(rgb.g, rgb.b));
    float saturation = max(0, adjustments.z + colors.w * (1 - saturate(chroma)));
    rgb = lerp(y.xxx, rgb, saturation);
    rgb = pow(max(rgb, 0), colors.z);
    [branch] if (image.w > 0) {
        float3 coordinate = saturate(encoded_rgb(rgb) * lut_scale.xyz + lut_offset.xyz);
        float3 value = lut.SampleLevel(linear_clamp, coordinate * lut_scale.w + lut_offset.w, 0).rgb;
        rgb = lerp(rgb, linear_rgb(saturate(value)), image.w);
    }
    return rgb;
}

float3 image_sample(float2 uv) {
    return input_image.SampleLevel(linear_clamp, uv, 0).rgb;
}

float3 base_color(Vertex vertex) {
    float2 uv = vertex.uv;
    float3 encoded = image_sample(uv);
    [branch] if (detail.y > 0) {
        float2 offset = (uv - .5) * detail.y * .009;
        encoded.r = image_sample(uv + offset).r;
        encoded.b = image_sample(uv - offset).b;
    }
    [branch] if (detail.z > 0 || detail.w > 0) {
        float2 span = image.xy * (1 + detail.w * 3);
        float3 adjacent = (
            image_sample(uv + float2(span.x, 0)) + image_sample(uv - float2(span.x, 0)) +
            image_sample(uv + float2(0, span.y)) + image_sample(uv - float2(0, span.y))) * .25;
        encoded = saturate(encoded + (encoded - adjacent) * (detail.z * .70 - detail.w * .65));
    }
    float3 rgb = graded(linear_rgb(encoded));
    [branch] if (range.w > 0) {
        float2 edge = abs(uv - .5) * 2;
        rgb *= 1 - .85 * range.w * smoothstep(.28, 1.60, dot(edge, edge));
    }
    return rgb;
}

float4 finish(float3 rgb, Vertex vertex) {
    float3 result = encoded_rgb(rgb);
    [branch] if (detail.x > 0) {
        // Screen-space grain is stable when a still image does not need an update.
        uint2 texel = uint2(vertex.position.xy);
        uint hash = 0x9e3779b1u * (texel.x + 1u) ^ 0x85ebca6bu * texel.y;
        hash ^= hash >> 15;
        hash *= 0x2c1b3c6du;
        float noise = float(hash & 0xffffu) / 65535 - .5;
        result = saturate(result + detail.x * .075 * noise * smoothstep(0, .14, luma(result)));
    }
    return float4(result, 1);
}

float4 GradePS(Vertex vertex) : SV_Target {
    return finish(base_color(vertex), vertex);
}

float4 ExtractPS(Vertex vertex) : SV_Target {
    float2 uv = vertex.uv;
    float2 half_texel = .5 * image.xy;
    float3 group = (linear_rgb(image_sample(uv + half_texel)) + linear_rgb(image_sample(uv - half_texel)) +
                    linear_rgb(image_sample(uv + float2(half_texel.x, -half_texel.y))) +
                    linear_rgb(image_sample(uv + float2(-half_texel.x, half_texel.y)))) * .25;
    float3 rgb = graded(group);
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    float knee = max(.001, bloom.w * .25);
    float excess = max(peak - bloom.y, 0);
    float soft = clamp(peak - bloom.y + knee, 0, 2 * knee);
    float weight = max(excess, soft * soft / (4 * knee)) / max(peak, .0001);
    return float4(min(rgb * weight, 1.5), 1);
}

float4 BlurPS(Vertex vertex) : SV_Target {
    float2 uv = vertex.uv;
    float2 step1 = filter.xy * 1.384615;
    float2 step2 = filter.xy * 3.230769;
    float3 rgb = image_sample(uv) * .227027;
    rgb += (image_sample(uv + step1) + image_sample(uv - step1)) * .316216;
    rgb += (image_sample(uv + step2) + image_sample(uv - step2)) * .070270;
    return float4(rgb, 1);
}

float4 CompositePS(Vertex vertex) : SV_Target {
    float2 uv = vertex.uv;
    float3 rgb = base_color(vertex);
    float3 halo = lerp(small_bloom.SampleLevel(linear_clamp, uv, 0).rgb,
                       broad_bloom.SampleLevel(linear_clamp, uv, 0).rgb, bloom.z);
    [branch] if (image.z > 0) {
        float2 ray = (.5 - uv) * .055;
        float3 glow = 0;
        [unroll] for (int i = 1; i <= 6; ++i)
            glow += broad_bloom.SampleLevel(linear_clamp, uv + ray * i, 0).rgb;
        rgb += min(glow * (.055 * image.z), .20);
    }
    // Leave room for the upper end of the grade instead of clipping it flat.
    rgb += min(halo * (1.35 * bloom.x), .55) * (1 - .65 * saturate(rgb));
    return finish(rgb, vertex);
}
