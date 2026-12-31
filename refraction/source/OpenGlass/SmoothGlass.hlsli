#ifndef SMOOTH_GLASS_HLSLI
#define SMOOTH_GLASS_HLSLI
#include "Blur.Common.hlsli"

// The glass of Smooth: a flat, clear plate. Only a band along the outline bends what is behind it, and a hairline of
// light runs along the top and the bottom. Nothing here depends on a texture or a height map: depth and direction come
// from the exact distance to the outline, so the band has the same width all the way round.
//
// texture1 is the backdrop as it is or, where it is to be soft, a softened copy at half the size; texture0 a blurred copy at a quarter of the size, used only below full clarity.
// Both hold only the part around the glass: fgClearPane.xy is where that begins, .zw the last place in it, in uv.
// fgTex.xy, fgFull.xy: uv per physical pixel of the two. fgFull.z: clarity, .w: radius of the remaining softness.
// fgOptics.y: width of the band, .z: the furthest shift, both in logical pixels, .w: how much further it is in a corner.
// fgOptics.x: below 0 for a dock, which bends that many times as far.
// fgLook.w: below -1.5 for a pane that magnifies its screen (SgScreen); below -0.5 for a lens.
// fgLook.x: how much further blue is bent than red, as a share of the shift, .y: saturation, .z: 1 below white text. fgRim.x: strength of the light, .y: how much of the glass is there. fgDpi.y: what white is on a screen in linear light, else 0.

static const float SG_KEEP = 0.93f;
static const float SG_FROST = 0.03f;
static const int SG_TAPS = 24;
// A straight side against the plain settings: how much further it bends, and over how much wider a band.
static const float SG_SIDE = 1.5f;
static const float SG_SIDE_BAND = 1.7f;
// Shares of half the height: how wide the edge of a lens is, and how far in it looks, up and down and to the sides.
static const float SG_LENS_BAND = 0.46f;
static const float SG_LENS_TALL = 0.95f;
static const float SG_LENS_WIDE = 1.5f;

// A screen with HDR or managed colours is composed in linear light, where white is well above 1. The glass is worked
// out in the usual encoding, so it looks the same there, and nothing is cut off at 1.
float3 SgEncode(float3 c)
{
	return fgDpi.y > 0.0f ? pow(max(c / fgDpi.y, 0.0f), 1.0f / 2.2f) : c;
}
float3 SgDecode(float3 c)
{
	return fgDpi.y > 0.0f ? pow(max(c, 0.0f), 2.2f) * fgDpi.y : saturate(c);
}

// How deep a point is below the outline (negative outside), and the direction outward. Physical pixels.
// Glass that is pulled is the image of an upright one: `c`, `halfSize` and `turned` are on the upright one.
float2 SgBack(float2 v)
{
	float3 m = fgBend.xyz;
	return fgBend.w > 0.5f ? float2(m.y * v.x - m.z * v.y, m.x * v.y - m.z * v.x) / (m.x * m.y - m.z * m.z) : v;
}
// A screen on its side: the shape and its light are worked out upright, only the looking happens on the target.
float2 SgUpright(float2 v)
{
	return float2(dot(v, fgTurn.xy), dot(v, fgTurn.zw));
}
float2 SgTurned(float2 v)
{
	return v.x * fgTurn.xy + v.y * fgTurn.zw;
}
float SgDepth(float2 p, out float2 n, out float radius, out float2 c, out float2 halfSize)
{
	halfSize = (fgRect.zw - fgRect.xy) * 0.5f;
	c = SgBack(p - (fgRect.xy + fgRect.zw) * 0.5f);
	radius = min(fgTex.z, min(halfSize.x, halfSize.y));
	float2 q = abs(c) - halfSize + radius;
	float2 a = max(q, 0.0f);
	float l = length(a);
	n = (l > 1e-4f ? a / l : (q.x > q.y ? float2(1, 0) : float2(0, 1))) * float2(c.x < 0 ? -1 : 1, c.y < 0 ? -1 : 1);
	float depth = radius - l - min(max(q.x, q.y), 0.0f);
	if (fgBend.w > 0.5f)
	{
		// The matrix is symmetric, so normals go the way back, too. Their length says how much closer the outline has come.
		float2 to = SgBack(n);
		float far = max(length(to), 1e-4f);
		n = to / far;
		depth /= far;
	}
	return depth;
}

// The backdrop with a little softness of radius fgFull.w. Enough samples that fine print turns soft and not double.
// `split`: how far red and blue lie from green, in uv. Glass bends blue a little more.
float3 SgTap(float2 uv, float2 split)
{
	uv = min(uv, fgClearPane.zw);
	float3 c = texture1.SampleLevel(sampler0, uv, 0.0f).rgb;
	[branch] if (any(split != 0.0f))
	{
		c.r = texture1.SampleLevel(sampler0, uv - split, 0.0f).r;
		c.b = texture1.SampleLevel(sampler0, uv + split, 0.0f).b;
	}
	return c;
}
float3 SgSoft(float2 uv, float2 split)
{
	float3 sum = SgTap(uv, split);
	float weight = 1.0f;
	[branch] if (fgFull.w >= 0.05f)
	{
		[loop] for (int i = 0; i < SG_TAPS; ++i)
		{
			float r = sqrt((i + 0.5f) / SG_TAPS);
			float a = i * 2.39996323f;
			float w = exp(-2.0f * r * r);
			sum += SgTap(uv + float2(cos(a), sin(a)) * r * fgFull.w * fgFull.xy, split) * w;
			weight += w;
		}
	}
	return sum / weight;
}

// What is behind, larger: Catmull-Rom, which keeps writing much crisper than going straight from pixel to pixel, and
// shows exactly the pixels when nothing is larger. The nine samples are put between texels, so they stand for sixteen.
float3 SgLarger(float2 at)
{
	float2 base = floor(at - 0.5f) + 0.5f, f = at - base;
	float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f)), w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
	float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f)), w3 = f * f * (-0.5f + 0.5f * f);
	float2 w12 = w1 + w2, middle = base + w2 / w12;
	float2 x[3] = { base - 1.0f, middle, base + 2.0f }, w[3] = { w0, w12, w3 };
	float3 sum = 0.0f;
	[unroll] for (int i = 0; i < 3; ++i)
	{
		[unroll] for (int j = 0; j < 3; ++j)
		{
			sum += SgTap(float2(x[i].x, x[j].y) * fgFull.xy, 0.0f) * w[i].x * w[j].y;
		}
	}
	return max(sum, 0.0f);
}
// A magnified screen, and nothing else. fgBend: the point that stays where it is, and how much larger everything is around it.
float4 SgScreen(float2 p)
{
	float2 focus = fgRect.xy + fgBend.xy;
	float2 at = focus + (p - focus) / max(fgBend.z, 1.0f);
	return float4(SgLarger(SgTurned(at) + fgMove.xy - fgClearPane.xy), 1.0f);
}

float4 SgGlass(float2 p)
{
	// The step before: only the softness, at half the width and height. The glass then takes it from there.
	[branch] if (fgLook.w > 1.5f) return float4(SgSoft(p * fgRect.xy, 0.0f), 1.0f);
	p = SgUpright(p - fgMove.xy);
	[branch] if (fgLook.w < -1.5f) return SgScreen(p);
	float k = fgDpi.x;
	float2 n;
	float radius;
	float2 c;
	float2 halfSize;
	float depth = SgDepth(p, n, radius, c, halfSize);
	// Bending straight towards the centre of a round corner would show that one spot all along the arc. So the direction
	// is that of a rounder outline: it turns over a longer stretch, and the picture in the corner stays spread out.
	float wide = max(min(radius * 2.0f, min(halfSize.x, halfSize.y)), 1.0f);
	float2 a = max(abs(c) - halfSize + wide, 0.0f);
	float reach = length(a);
	float2 to = reach > 1e-4f ? a / reach * float2(c.x < 0 ? -1 : 1, c.y < 0 ? -1 : 1) : n;
	if (fgBend.w > 0.5f) to = reach > 1e-4f ? normalize(SgBack(to)) : n;
	float corner = 4.0f * to.x * to.x * to.y * to.y;
	// It grows all along the way to the corner, not just on the arc: from the middle of a side one sees it build up.
	float near = saturate(1.0f - length(max(halfSize - abs(c), 0.0f)) / max(radius * 3.5f, 1.0f));
	corner = max(corner, near * near * 0.6f);
	// Level where the band ends, steepest at the outline, like the shoulder of a polished pane. In a corner the shoulder
	// is wider and bends more; that comes and goes gradually. Never so far that it comes near the centre of the turn.
	// Nothing is written on a dock, so its edge may show much more.
	float deep = max(-fgOptics.x, 1.0f);
	float room = deep > 1.0f ? min(halfSize.x, halfSize.y) * 0.92f : radius;
	float band = max(lerp(min(fgOptics.y * k * SG_SIDE_BAND * (1.0f + 0.4f * (deep - 1.0f)), room), max(radius, room), corner), 1.0f);
	float x = saturate(1.0f - depth / band);
	float shift = fgOptics.z * k * lerp(SG_SIDE, fgOptics.w, corner) * deep * pow(x, lerp(2.5f, 2.4f, corner));
	shift = min(shift, min(fgLimit.x, lerp(fgLimit.x, reach * min(0.42f * deep, 0.6f), corner)));
	// A lens over writing: from the outline inward the picture runs backwards at first, up to where it turns and stands
	// still. So what is written shows once more in the edge, upside down and squeezed, and is left alone in the middle.
	bool lens = fgLook.w < -0.5f;
	[branch] if (lens)
	{
		float low = min(halfSize.x, halfSize.y);
		x = saturate(1.0f - max(depth, 0.0f) / (low * SG_LENS_BAND * (1.0f + 0.5f * n.x * n.x)));
		to = n;
		shift = min(low * lerp(SG_LENS_TALL, SG_LENS_WIDE, n.x * n.x) * x * x, fgLimit.x);
	}
	float2 at = SgTurned(p - to * shift) + fgMove.xy;
	float3 behind = 0.0f;
	[branch] if (fgFull.z > 0.001f) behind = SgSoft((at - fgClearPane.xy) * fgFull.xy, shift > 0.5f ? -SgTurned(to) * shift * fgLook.x * (lens ? 1.0f : 0.5f) * fgFull.xy : 0.0f);
	[branch] if (fgFull.z < 0.999f)
	{
		behind = lerp(texture0.SampleLevel(sampler0, (at - fgClearPane.xy) * fgTex.xy, 0.0f).rgb, behind, fgFull.z);
	}
	behind = SgEncode(behind);

	float grey = dot(behind, float3(0.2126f, 0.7152f, 0.0722f));
	float3 glass = max(lerp(grey.xxx, behind, fgLook.y), 0.0f) * (lens ? 0.97f : SG_KEEP) + (lens ? 0.045f : SG_FROST);

	// White text needs something darker than white below it. Only what is bright is held back, so the rest stays clear.
	float bright = dot(glass, float3(0.2126f, 0.7152f, 0.0722f));
	glass *= 1.0f - 0.3f * fgLook.z * smoothstep(0.35f, 1.0f, bright);

	// No frame: a line of one colour all round is what makes glass look like a box. The top and the bottom catch light, in
	// the colour of what is behind, and it dies away within a few pixels. The sides catch none and only close a little darker.
	float lit = smoothstep(0.1f, 0.9f, n.y * n.y) * (n.y < 0.0f ? 1.0f : 0.9f);
	float edge = saturate(depth + 0.5f) * saturate(0.75f * k - depth + 0.5f);
	float light = fgRim.x * lit * (edge * 0.42f + exp(-max(depth, 0.0f) / (1.7f * k)) * 0.24f);
	// Next to nothing behind gives next to no light that way, so what is dark gets some of its own.
	float dark = 1.0f - saturate(dot(glass, float3(0.2126f, 0.7152f, 0.0722f)) * 1.6f);
	glass = glass * (1.0f + light) + light * 0.07f + fgRim.x * lit * dark * (edge * 0.26f + exp(-max(depth, 0.0f) / (1.7f * k)) * 0.05f);
	glass *= 1.0f - 0.4f * fgRim.x * edge * (1.0f - lit);
	glass = min(glass, 1.0f);
	return float4(SgDecode(glass), 1.0f) * saturate(depth + 0.5f) * fgRim.y;
}
#endif
