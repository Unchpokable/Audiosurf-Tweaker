// One separable 9-tap pass of the backdrop blur, run twice (horizontal then vertical) at half
// resolution. The host sets step_uv to one tap spacing: four steps either side cover exactly the
// requested blur radius in target pixels, which is also the margin the capture region was expanded
// by. Sampling is linear, so the half-resolution pass reads between texels; the sampler is CLAMP so
// the capture's edge pixels repeat instead of wrapping.
sampler2D capture_tex : register(s0);
float2 step_uv : register(c0);

// Weights sum to 1.0. The kernel's standard deviation is a little over two tap spacings per pass.
static const float k_center_weight = 0.2270;
static const float k_near_weight = 0.1946;
static const float k_mid_weight = 0.1216;
static const float k_far_weight = 0.0541;
static const float k_outer_weight = 0.0162;

float4 main(float2 uv : TEXCOORD0) : COLOR0
{
    float3 color = tex2D(capture_tex, uv).rgb * k_center_weight;
    color += (tex2D(capture_tex, uv + step_uv).rgb + tex2D(capture_tex, uv - step_uv).rgb) * k_near_weight;
    color += (tex2D(capture_tex, uv + step_uv * 2.0).rgb + tex2D(capture_tex, uv - step_uv * 2.0).rgb) * k_mid_weight;
    color += (tex2D(capture_tex, uv + step_uv * 3.0).rgb + tex2D(capture_tex, uv - step_uv * 3.0).rgb) * k_far_weight;
    color += (tex2D(capture_tex, uv + step_uv * 4.0).rgb + tex2D(capture_tex, uv - step_uv * 4.0).rgb) * k_outer_weight;

    return float4(color, 1.0);
}
