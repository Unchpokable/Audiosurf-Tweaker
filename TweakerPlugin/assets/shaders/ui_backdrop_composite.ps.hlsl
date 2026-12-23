// Final backdrop composite: samples the blurred capture through a rounded-rectangle SDF mask, mixes
// it towards the tint by tint.a and returns straight (non-premultiplied) alpha = coverage * opacity
// for the SRCALPHA / INVSRCALPHA blend. With has_texture = 0 the same mask and tint draw a solid
// fallback - no texture is sampled, and none needs to be bound.
sampler2D backdrop_tex : register(s0);

float4 rect_geometry : register(c0); // xy = authored rect origin in target pixels, zw = its size
float4 tint_color : register(c1);    // rgb = tint, a = how far the tint replaces the backdrop
float4 layer_params : register(c2);  // x = corner rounding px, y = opacity, z = has_texture, w = noise

float4 main(float2 uv : TEXCOORD0, float2 pixel : TEXCOORD1) : COLOR0
{
    float2 half_size = rect_geometry.zw * 0.5;
    float radius = min(layer_params.x, min(half_size.x, half_size.y));
    float2 local = pixel - rect_geometry.xy - half_size;
    float2 corner = abs(local) - (half_size - radius);
    float sdf = length(max(corner, 0.0)) + min(max(corner.x, corner.y), 0.0) - radius;

    // 1px-wide analytic coverage: full inside, zero half a pixel outside, linear in between. The SDF
    // is in target pixels, so the edge needs no derivatives and stays deterministic across drivers.
    float coverage = saturate(0.5 - sdf);

    float3 color = tint_color.rgb;
    if(layer_params.z > 0.5) {
        float3 backdrop = tex2D(backdrop_tex, uv).rgb;
        color = lerp(backdrop, tint_color.rgb, tint_color.a);
    }

    if(layer_params.w > 0.5) {
        // Deterministic per-pixel grain (no time, no random state): a tiny brightness nudge that
        // keeps the same pattern on the same target pixel between frames.
        float grain = frac(sin(dot(pixel, float2(12.9898, 78.233))) * 43758.5453);
        color += (grain - 0.5) * 0.018;
    }

    return float4(color, coverage * layer_params.y);
}
