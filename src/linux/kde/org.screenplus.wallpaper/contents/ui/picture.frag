// Screen+ on Plasma: the whole Customise chain of video.hlsl's shade() in one pass over the display (or span box):
// layout (the picture at its rect; black, colour, blur, mirror or edges around it), upscaling (Catmull-Rom bicubic
// while enlarged, the Sharp deblur) and the look (brightness, contrast, gamma, saturation, hue, tint). `source` is the
// picture at its own resolution (main.qml's ShaderEffectSource; mipmapped only for the blur). Compiled with:
//   qsb --glsl "100 es,120,150" --hlsl 50 --msl 12 -o picture.frag.qsb picture.frag
#version 440
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec4 lay;        // the picture's rect in box fractions
    vec4 cover;      // the rect that would cover the box (blur border)
    vec4 up;         // x mode: 0 plain, 1 bicubic, 2 bicubic + sharpen, 3 sharpen; zw sharpen tap step (texture uv)
    vec2 texel;      // 1 / source size
    vec4 fill;       // x 0 colour, 1 blur, 2 mirror, 3 edges; y blur mip level
    vec4 fillColor;
    vec4 grade;      // x brightness offset, y contrast gain, z gamma exponent, w saturation gain
    vec4 hueTint;    // x hue (radians), y tint lift
    vec4 tint;       // rgb tint (with its brightness)
};
layout(binding = 1) uniform sampler2D source;

vec3 fetch(vec2 t) { return texture(source, clamp(t, texel * 0.5, 1.0 - texel * 0.5)).rgb; }

// Catmull-Rom in 9 bilinear taps (the two middle texels' weights folded into one tap)
vec3 bicubic(vec2 t)
{
    vec2 size = 1.0 / texel, p = t * size, p1 = floor(p - 0.5) + 0.5, f = p - p1;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (p1 - 1.0) * texel, t3 = (p1 + 2.0) * texel, t12 = (p1 + w2 / w12) * texel;
    vec3 r = fetch(vec2(t0.x, t0.y)) * w0.x * w0.y + fetch(vec2(t12.x, t0.y)) * w12.x * w0.y
           + fetch(vec2(t3.x, t0.y)) * w3.x * w0.y + fetch(vec2(t0.x, t12.y)) * w0.x * w12.y
           + fetch(vec2(t12.x, t12.y)) * w12.x * w12.y + fetch(vec2(t3.x, t12.y)) * w3.x * w12.y
           + fetch(vec2(t0.x, t3.y)) * w0.x * w3.y + fetch(vec2(t12.x, t3.y)) * w12.x * w3.y
           + fetch(vec2(t3.x, t3.y)) * w3.x * w3.y;
    return clamp(r, 0.0, 1.0);
}

// the deblur: a two-radius unsharp mask on brightness, kept inside the 3x3 range (no halos, no fringes)
vec3 sharpen(vec2 t, vec3 c)
{
    vec2 d = up.zw;
    vec3 n = fetch(t - vec2(0.0, d.y)), s = fetch(t + vec2(0.0, d.y)), w = fetch(t - vec2(d.x, 0.0)), e = fetch(t + vec2(d.x, 0.0));
    vec3 nw = fetch(t - d), se = fetch(t + d), ne = fetch(t + vec2(d.x, -d.y)), sw = fetch(t + vec2(-d.x, d.y));
    vec3 n2 = fetch(t - vec2(0.0, 2.0 * d.y)), s2 = fetch(t + vec2(0.0, 2.0 * d.y));
    vec3 w2 = fetch(t - vec2(2.0 * d.x, 0.0)), e2 = fetch(t + vec2(2.0 * d.x, 0.0));
    const vec3 L = vec3(0.2126, 0.7152, 0.0722);
    vec3 b1 = (c * 4.0 + (n + s + w + e) * 2.0 + (nw + ne + sw + se)) / 16.0;
    vec3 b2 = (b1 * 4.0 + n2 + s2 + w2 + e2) / 8.0;
    float detail = dot(c - b1, L) * 1.6 + dot(b1 - b2, L) * 1.2;
    vec3 mn = min(c, min(min(min(n, s), min(w, e)), min(min(nw, se), min(ne, sw))));
    vec3 mx = max(c, max(max(max(n, s), max(w, e)), max(max(nw, se), max(ne, sw))));
    return clamp(clamp(c + detail, mn - 0.02, mx + 0.02), 0.0, 1.0);
}

vec3 picture(vec2 q)
{
    vec3 c = up.x > 0.5 && up.x < 2.5 ? bicubic(q) : fetch(q);
    if (up.x > 1.5) c = sharpen(q, c);
    return c;
}

vec3 hue_rotate(vec3 c, float a)
{
    const mat3 toYIQ = mat3(0.299, 0.595716, 0.211456, 0.587, -0.274453, -0.522591, 0.114, -0.321263, 0.311135);
    const mat3 toRGB = mat3(1.0, 1.0, 1.0, 0.956296, -0.272122, -1.106989, 0.621024, -0.647381, 1.704615);
    vec3 yiq = toYIQ * c;
    float cs = cos(a), sn = sin(a);
    return toRGB * vec3(yiq.x, yiq.y * cs - yiq.z * sn, yiq.y * sn + yiq.z * cs);
}

vec3 graded(vec3 c)
{
    c += grade.x;
    c = (c - 0.5) * grade.y + 0.5;
    c = pow(clamp(c, 0.0, 1.0), vec3(grade.z));
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = luma + (c - luma) * grade.w;
    if (abs(hueTint.x) > 0.001) c = hue_rotate(c, hueTint.x);
    c = mix(c, max(c, tint.rgb), hueTint.y);
    return clamp(c, 0.0, 1.0);
}

// the blurred cover: a tent over a small mip of the picture
vec3 blurred(vec2 uv)
{
    vec2 q = (uv - cover.xy) / cover.zw, d = texel * exp2(fill.y);
    vec3 c = textureLod(source, q, fill.y).rgb * 4.0;
    c += (textureLod(source, q + vec2(d.x, 0.0), fill.y) + textureLod(source, q - vec2(d.x, 0.0), fill.y)
        + textureLod(source, q + vec2(0.0, d.y), fill.y) + textureLod(source, q - vec2(0.0, d.y), fill.y)).rgb * 2.0;
    c += (textureLod(source, q + d, fill.y) + textureLod(source, q - d, fill.y)
        + textureLod(source, q + vec2(d.x, -d.y), fill.y) + textureLod(source, q + vec2(-d.x, d.y), fill.y)).rgb;
    return c / 16.0;
}

void main()
{
    vec2 uv = qt_TexCoord0, q = (uv - lay.xy) / lay.zw;
    bool outside = any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0)));
    if (outside && fill.x > 2.5) q = clamp(q, 0.0, 1.0);
    else if (outside && fill.x > 1.5) q = abs(q - 2.0 * floor(q * 0.5 + 0.5));
    vec3 c;
    if (!outside || fill.x > 1.5) c = graded(picture(q));
    else if (fill.x > 0.5) c = graded(blurred(uv)) * 0.75;
    else c = fillColor.rgb;
    fragColor = vec4(c, 1.0) * qt_Opacity;
}
