cbuffer ParticleConstants : register(b0) {
    float2 inverseScreen;
    float time;
    uint style;
    float size;
    float speed;
    float wind;
    float turbulence;
    float opacity;
    float glow;
    float pulse;
    float padding;
    float3 tint;
    float reserved;
};

struct Particle {
    float4 position : SV_Position;
    float2 local : TEXCOORD0;
    float2 appearance : TEXCOORD1;
    float alpha : TEXCOORD2;
};

float random(uint value) {
    value = (value ^ (value >> 16)) * 0x7feb352du;
    value = (value ^ (value >> 15)) * 0x846ca68bu;
    return float((value ^ (value >> 16)) & 0xffffu) / 65536.0;
}

// Whole cycles over the wrapped clock preserve positions at the wrap.
float cycle(float rate) {
    return time * round(rate * 256.0) / 256.0;
}

Particle VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    if (style == 8u) {
        float2 uv = float2(vertex & 1u, (vertex >> 1u) & 1u);
        Particle mist;
        mist.position = float4(2 * uv.x - 1, 1 - 2 * uv.y, 0, 1);
        mist.local = uv;
        mist.alpha = 1;
        mist.appearance = 0;
        return mist;
    }
    uint seed = instance * 7u + 1u + style * 6373u;
    float2 origin = float2(random(seed), random(seed + 1u));
    float phase = random(seed + 2u);
    float depth = random(seed + 3u);
    float variation = random(seed + 4u);
    float2 drift = float2(wind * 0.2, 0.02);
    float2 radius = size * lerp(0.4, 1.0, depth) * float2(1.0, 1.0);
    float alpha = lerp(0.25, 0.85, depth);
    float angle = 0.0;
    float sway = turbulence * (0.012 + depth * 0.02);

    if (style == 0u) {
        drift.y = 1.0 + depth * 0.65;
        radius *= float2(0.13, 2.0);
        angle = -wind * 0.38;
    } else if (style == 1u) {
        drift.y = 0.12 + depth * 0.22;
        radius *= 0.64;
    } else if (style == 2u) {
        drift.y = 0.16 + depth * 0.18;
        radius.x *= 0.65 + 0.27 * sin(6.283185 * (phase + cycle(0.45)));
        angle = 6.283185 * (phase + cycle(0.18 + variation * 0.3));
        sway *= 1.5;
    } else if (style == 3u) {
        drift.y = 0.015 * (2.0 * variation - 1.0);
        alpha *= 0.5 + 0.5 * sin(6.283185 * (phase + cycle(0.15 + variation * 0.35)));
        sway *= 2.5;
    } else if (style == 4u) {
        drift.y = -0.15 - depth * 0.32;
        radius *= float2(0.38, 0.72);
        alpha *= 0.45 + 0.55 * sin(3.141593 * frac(origin.y + cycle(drift.y * speed)));
    } else if (style == 5u) {
        drift.y = 0.035 * (2.0 * variation - 1.0);
        radius *= 0.65;
        alpha *= 0.46;
    } else if (style == 6u) {
        float travel = saturate(frac(phase + cycle(0.11 + variation * 0.04)) * 13.0);
        drift = 0;
        origin += travel * float2(0.74, 0.35) * (0.3 + speed);
        alpha *= sin(3.141593 * travel);
        radius *= float2(3.0, 0.16);
        angle = 0.44;
        sway = 0;
    } else {
        drift.y = -0.025 - depth * 0.04;
        radius *= 3.0;
        alpha *= 0.32;
    }

    float2 margin = 4.25 * size * inverseScreen;
    float2 motion = float2(cycle(drift.x * speed), cycle(drift.y * speed));
    motion.x += sway * sin(6.283185 * (phase + cycle(0.25 + variation * 0.2)));
    motion.y += sway * 0.3 * cos(6.283185 * (variation + cycle(0.17)));
    float2 center = frac(origin + motion) * (1.0 + 2.0 * margin) - margin;

    float2 corner = 2.0 * float2(vertex & 1u, (vertex >> 1u) & 1u) - 1.0;
    float2 offset = corner * radius;
    float s, c;
    sincos(angle, s, c);
    offset = float2(c * offset.x - s * offset.y, s * offset.x + c * offset.y);
    float2 uv = center + offset * inverseScreen;

    Particle outParticle;
    outParticle.position = float4(2.0 * uv.x - 1.0, 1.0 - 2.0 * uv.y, 0.0, 1.0);
    outParticle.local = corner;
    outParticle.appearance = float2(depth, variation);
    outParticle.alpha = alpha;
    return outParticle;
}

float4 PSMain(Particle particle) : SV_Target {
    float2 p = particle.local;
    if (style == 8u) {
        float drift = 6.283185 * cycle(.029);
        float curtain = .44 + .11 * sin(6 * p.x + drift) + .035 * sin(15 * p.x - 2 * drift);
        float veils = .52 + .22 * sin(22 * p.y + 3 * p.x + drift) + .12 * sin(42 * p.y - 8 * p.x - drift);
        float mist = opacity * smoothstep(curtain, curtain + .32, p.y) * veils * (1 - .25 * p.y);
        return float4(lerp(tint, .55, .27) * mist, mist);
    }
    float r = length(p);
    float core = 1.0 - smoothstep(0.18, 0.78, r);
    if (style == 0u) {
        core = (1.0 - smoothstep(0.16, 0.88, abs(p.x))) * (1.0 - abs(p.y)) * (0.45 + 0.55 * p.y);
    } else if (style == 2u) {
        core = (1.0 - smoothstep(0.76, 0.98, length(float2(p.x * (1.25 - 0.31 * p.y), p.y))))
            * (0.72 + 0.19 * p.x);
    } else if (style == 6u) {
        core = (1.0 - smoothstep(0.21, 0.86, abs(p.y))) * pow(saturate((1.0 + p.x) * 0.5), 2.5)
            * (1.0 - smoothstep(0.82, 0.99, p.x));
    } else if (style == 7u) {
        core = (1.0 - smoothstep(0.70, 0.97, r)) * (0.55 + 0.45 * smoothstep(0.57, 0.90, r));
    }
    float halo = (1.0 - smoothstep(0.10, 1.0, r)) * glow * 0.32;
    float alpha = min(0.85, (core + halo) * opacity * particle.alpha * (1.0 + 0.25 * pulse));
    float3 color = lerp(tint, float3(1.0, 1.0, 1.0), 0.13 * particle.appearance.y);
    return float4(color * alpha, alpha);
}
