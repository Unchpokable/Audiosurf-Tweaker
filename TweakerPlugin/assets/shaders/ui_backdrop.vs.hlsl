// Vertex stage shared by every backdrop pass: the capture aliases go through StretchRect, while the
// two blur passes and the final composite draw quads with it. Vertices arrive already in the
// destination target's pixels (FVF_XYZ | FVF_TEX1, z unused), so there is no world/view/projection
// matrix inherited from the game - only the target size is needed to turn pixel coordinates into
// clip space. The pixel position is passed through for the composite's SDF mask, which is evaluated
// in target pixels.
//
// The 0.5 subtraction is D3D9's half-pixel convention: unlike OpenGL, the centre of target pixel
// (0,0) sits at integer screen coordinate (0,0), so a logical pixel coordinate c (whose centre is
// c+0.5) has to land at screen coordinate c-0.5. Without it the whole quad, both blur passes and
// the SDF mask are shifted half a pixel up-left and the outermost pixel row/column only gets half
// coverage. ImGui's own DX9 projection applies the same +0.5 shift (imgui_impl_dx9.cpp).
float2 target_size : register(c0); // destination viewport, in pixels

struct vs_in {
    float3 pos : POSITION;
    float2 uv : TEXCOORD0;
};

struct vs_out {
    float4 pos : POSITION;
    float2 uv : TEXCOORD0;
    float2 pixel : TEXCOORD1;
};

vs_out main(vs_in input)
{
    vs_out output;

    output.pos = float4((input.pos.x - 0.5) / target_size.x * 2.0 - 1.0, 1.0 - (input.pos.y - 0.5) / target_size.y * 2.0, 0.0, 1.0);
    output.uv = input.uv;
    output.pixel = input.pos.xy;

    return output;
}
