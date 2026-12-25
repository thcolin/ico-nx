// The GS pixel pipeline as far as this game uses it. One source for GL and
// deko3d; the build prepends #version and one of the STAGE_/FS_ defines.
layout(std140, binding = 0) uniform U {
    vec4 blend;
    vec4 tex;
    vec4 alpha;
    vec4 func;
    vec4 fx;
    vec4 size;
    vec4 edge;
} u;

#ifdef STAGE_VERTEX
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_rgba;
layout(location = 2) in vec3 in_stq;
layout(location = 0) out vec4 v_rgba;
layout(location = 1) out vec3 v_stq;
layout(location = 2) out vec2 v_pos;
void main() {
    vec2 p = in_pos.xy / u.size.xy;
    gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, in_pos.z, 1.0);
    v_rgba = in_rgba * 255.0;
    v_stq = in_stq;
    v_pos = p;
}
#else
layout(location = 0) in vec4 v_rgba;
layout(location = 1) in vec3 v_stq;
layout(location = 2) in vec2 v_pos;
layout(location = 0, index = 0) out vec4 o_color;
layout(location = 0, index = 1) out vec4 o_factor;

#if defined(FS_TEX) || defined(FS_EFFECT)
layout(binding = 0) uniform sampler2D t_source;

vec4 texture_function(vec4 ct) {
    vec4 c;
    c.rgb = mix(ct.rgb, ct.rgb * v_rgba.rgb / 128.0, u.tex.z) + v_rgba.a * u.tex.w;
    c.a = u.func.x * v_rgba.a + u.func.y * ct.a + u.func.z * ct.a * v_rgba.a / 128.0;
    return min(floor(c + 0.02), 255.0);
}

vec4 sample_plain() {
    vec2 uv = min(v_stq.xy / v_stq.z, u.edge.xy);
    // The GS places a texel to a sixteenth; twenty blurs in a row show it.
    if (u.edge.z > 0.0) uv = floor(uv * u.edge.zw + 0.02) / u.edge.zw;
    float lod = u.tex.x - log2(max(abs(v_stq.z), 1e-30));
    vec4 ct = floor(textureLod(t_source, uv, lod) * 255.0 + 0.5);
    if (u.tex.y >= 0.0) ct.a = u.tex.y;
    return ct;
}
#endif

#ifdef FS_EFFECT
layout(binding = 1) uniform sampler2D t_palette;
layout(binding = 2) uniform sampler2D t_target;

vec4 texel24(vec2 native) {
    ivec2 full = textureSize(t_source, 0);
    ivec2 p = ivec2((clamp(native, vec2(0.0), u.size.zw - 1.0) + 0.5) * vec2(full) / u.size.zw);
    vec4 c = floor(texelFetch(t_source, p, 0) * 255.0 + 0.5);
    if (u.fx.x == 3.0) c.rgb = vec3(mod(c.r - c.g, 256.0));
    c.a = c.rgb == vec3(0.0) ? 0.0 : u.tex.y;
    return c;
}

vec4 source() {
    if (u.fx.x == 4.0) {
        float z = texelFetch(t_source, ivec2(v_stq.xy / v_stq.z * vec2(textureSize(t_source, 0))), 0).r;
        if (z > u.fx.w) discard;
        return floor(texelFetch(t_palette, ivec2(int(z * u.fx.z) & 255, 0), 0) * 255.0 + 0.5);
    }
    if (u.fx.x >= 2.0) {
        vec2 p = v_stq.xy / v_stq.z * u.size.zw - 0.5;
        vec2 i = floor(p), f = p - i;
        return floor(mix(mix(texel24(i), texel24(i + vec2(1, 0)), f.x),
                         mix(texel24(i + vec2(0, 1)), texel24(i + vec2(1, 1)), f.x), f.y) + 0.02);
    }
    return sample_plain();
}
#endif

void main() {
#if defined(FS_COUNT)
    // Cs + Cd modulo 256 cannot blend: additions go to red, subtractions to green.
    float v = floor(v_rgba.r + 0.5);
    o_color = vec4(v < 128.0 ? v : 0.0, v < 128.0 ? 0.0 : 256.0 - v, 0.0, max(v_rgba.a, u.func.w)) / 255.0;
    o_factor = vec4(1.0);
#else
#if defined(FS_EFFECT)
    vec4 dst = vec4(0.0);
    if (u.fx.y > 0.0 || u.blend.z < 0.0) dst = texelFetch(t_target, ivec2(v_pos * vec2(textureSize(t_target, 0))), 0);
    if (u.fx.y > 0.0 && (dst.a > 0.5) != (u.fx.y > 1.0)) discard;
    vec4 c = u.fx.x == 1.0 ? floor(v_rgba + 0.02) : texture_function(source());
#elif defined(FS_TEX)
    vec4 c = texture_function(sample_plain());
#else
    vec4 c = floor(v_rgba + 0.02);
#endif
#if defined(FS_TEST) || defined(FS_EFFECT)
    if ((c.a >= u.alpha.x && c.a <= u.alpha.y) == (u.alpha.z > 0.0)) discard;
#endif
    float as = c.a / 128.0;
    float cs = u.blend.x + u.blend.y * as, cd = u.blend.z + u.blend.w * as;
    if (u.alpha.w > 0.0 && c.a < 128.0) { cs = 1.0; cd = 0.0; }
#ifdef FS_EFFECT
    // A factor past one is a sharpening: Cd counts negatively, no ROP does it.
    if (u.blend.z < 0.0) c.rgb = clamp(c.rgb * cs + dst.rgb * 255.0 * cd, 0.0, 255.0), cs = 1.0;
#endif
    // The GS truncates the blended sum and the ROP rounds it: truncating this
    // half keeps the many full-screen passes from brightening the picture.
    o_color = vec4(floor(c.rgb * cs + 0.02), c.a + (c.a < u.func.w ? 128.0 : 0.0)) / 255.0;
    o_factor = vec4(vec3(cd), 0.0);
#endif
}
#endif
