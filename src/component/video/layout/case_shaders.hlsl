// Layout C's jewel cases (case_style.cpp): each case drawn into a tile of its own with smoothed
// edges (several samples a pixel), then set into the cast picture over a soft drop shadow. Compiled
// by the Windows SDK's fxc when the component is built (shader model 4): nothing is compiled while
// it runs. The arithmetic of the ribs and the gloss has its twin, tested, in
// core/video/layout/case_light.h.

// ---------------------------------------------------------------- the case, into its tile

cbuffer Case : register(b0) {
  row_major float4x4 to_clip;  // the case (millimetres) into the tile's clip space
  row_major float4x4 to_view;  // the case into the view: the camera at the origin, looking along +z, y down
  float4 light;                // xyz: toward the light (view space, unit); w: the ambient share
  float4 tint;                 // rgb: the plastic's colour; a: the clear lid's own opacity
  float4 finish;               // x: gloss (0-1); y: shininess; z, w: the ribs' pitch and depth (mm)
  float4 print_crop;           // the cover's part on the print: left, top, width, height (0-1)
  float4 look;                 // x: dim (0-1 of black over it all); y: 1 with a cover; z: 1 with an inlay
  float4 blank;                // rgb: the print with no cover; a: the paper's grey with no inlay
  float4 tray;                 // rgb: the tray's colour (black, or clear as the lid); a: its depth from (mm)
  float4 tray_seen;            // x: the inlay's share seen through the tray's front (clear: some; black: none)
};

Texture2D<float4> cover : register(t0);
Texture2D<float4> inlay : register(t1);
SamplerState smooth : register(s0);

// jewel_case.h's CaseSurface.
static const uint kPrint = 0;
static const uint kInlay = 1;
static const uint kTrayFront = 2;
static const uint kPlastic = 3;
static const uint kRibbed = 4;
static const uint kGap = 5;

// case_light.h's twins.
static const float kRibLeast = 2.0;
static const float kRibFade = 4.0;
static const float kStraightOn = 0.0519;  // polystyrene's (refractive index 1.59)

float rib_slope(float along, float pitch, float depth, float footprint) {
  if (!(pitch > 1e-4)) {
    return 0.0;
  }
  float fade = saturate(((pitch / max(footprint, 1e-4)) - kRibLeast) / kRibFade);
  float phase = (along / pitch) - floor(along / pitch);
  float rising = phase < 0.5 ? 1.0 : -1.0;
  return fade * rising * 2.0 * depth / pitch;
}

float3 rib_normal(float along, float pitch, float depth, float footprint, float3 normal, float3 tangent) {
  return normalize(normal - (rib_slope(along, pitch, depth, footprint) * tangent));
}

float sheen(float facing, float gloss) {
  float away = 1.0 - saturate(facing);
  return gloss * (kStraightOn + ((1.0 - kStraightOn) * pow(away, 5.0)));
}

struct CaseIn {
  float3 position : POSITION;
  float3 normal : NORMAL;
  float2 uv : TEXCOORD0;
  uint surface : SURFACE;
};

struct CaseOut {
  float4 position : SV_Position;
  float3 model : TEXCOORD0;   // where on the case (mm): the ribs run across x
  float3 normal : TEXCOORD1;  // the case's own normal
  float3 view : TEXCOORD2;    // where in the view (mm)
  float2 uv : TEXCOORD3;
  nointerpolation uint surface : SURFACE;
};

CaseOut case_vs(CaseIn input) {
  CaseOut output;
  output.position = mul(float4(input.position, 1.0), to_clip);
  output.model = input.position;
  output.normal = input.normal;
  output.view = mul(float4(input.position, 1.0), to_view).xyz;
  output.uv = input.uv;
  output.surface = input.surface;
  return output;
}

// The sky the plastic reflects: soft and bright from above, darker below.
float3 sky(float3 reflected) {
  return lerp(float3(0.30, 0.31, 0.34), float3(0.95, 0.96, 1.0), saturate(0.5 - (reflected.y * 0.5)));
}

// The plastic's coat over whatever lies under it: the light's highlight and the sky's sheen.
float3 coat(float3 normal, float3 to_eye, float gloss) {
  float3 halfway = normalize(light.xyz + to_eye);
  float highlight = pow(saturate(dot(normal, halfway)), finish.y) * gloss;
  float3 reflected = reflect(-to_eye, normal);
  return highlight.xxx + (sheen(dot(normal, to_eye), gloss) * sky(reflected));
}

float3 lit(float3 base, float3 normal) {
  return base * (light.w + ((1.0 - light.w) * saturate(dot(normal, light.xyz))));
}

float4 case_ps(CaseOut input) : SV_Target {
  // (Everything with a rate of change first: outside any branch.)
  float footprint = fwidth(input.model.x);
  float3 printed = cover.Sample(smooth, print_crop.xy + (input.uv * print_crop.zw)).rgb;
  float3 inlaid = inlay.Sample(smooth, input.uv).rgb;
  float3 normal = normalize(input.normal);
  if (input.surface == kRibbed) {
    // The edges' ribs: ridges across x, bent into the normal; finer than a few pixels, gone.
    normal = rib_normal(input.model.x, finish.z, finish.w, footprint, normal, float3(1.0, 0.0, 0.0));
  }
  float3 seen = normalize(mul(float4(normal, 0.0), to_view).xyz);
  float3 to_eye = normalize(-input.view);
  float gloss = finish.x;
  float3 colour;
  if (input.surface == kPrint) {
    float3 paper = look.y > 0.5 ? printed : blank.rgb;
    colour = lit(paper, seen);
  } else if (input.surface == kInlay || input.surface == kTrayFront) {
    float3 paper = look.z > 0.5 ? inlaid : blank.aaa;
    if (input.surface == kTrayFront) {
      colour = lit(lerp(min(tray.rgb, tint.rgb * 0.2), paper, tray_seen.x), seen);  // the tray, behind the lid's clear strip
    } else {
      colour = lit(paper, seen) + (coat(seen, to_eye, gloss) * 0.6);  // behind the tray's clear wall
    }
  } else if (input.surface == kGap) {
    colour = lit(lerp(tray.rgb, tint.rgb, 0.3) * 0.35, seen);
  } else {  // the plastic, ribbed or plain: the lid's clear edge in front, the tray seen through the sides behind
    float3 base = input.model.z < tray.a ? tint.rgb : tray.rgb;
    colour = lit(base, seen) + coat(seen, to_eye, gloss);
  }
  return float4(saturate(colour) * (1.0 - look.x), 1.0);
}

// The clear lid: its own faint tint, the highlight and the sheen - over what lies under it
// (premultiplied: the colour already scaled by its cover).
float4 lid_ps(CaseOut input) : SV_Target {
  float3 seen = normalize(mul(float4(normalize(input.normal), 0.0), to_view).xyz);
  float3 to_eye = normalize(-input.view);
  float3 shine = coat(seen, to_eye, finish.x);
  float cover_share = saturate(tint.a + max(shine.r, max(shine.g, shine.b)));
  float3 colour = (tint.rgb * tint.a) + shine;
  return float4(saturate(colour) * (1.0 - look.x), cover_share);
}

// ---------------------------------------------------------------- the tile, into the picture

cbuffer Place : register(b1) {
  float4 rect;        // where the quad goes on the picture (pixels): left, top, right, bottom
  float4 target;      // xy: the picture's size (pixels); zw: the tile's corner on the picture
  float4 shade;       // x: the shadow's softness (pixels); y: its strength (0-1); z: how far inside its
                      // outline its edge lies (pixels); w: the outline's points
  float4 outline[4];  // the shadow's outline (pixels): the case's, seen and moved; two points a row
  float4 grid;        // x: the picture's pixels to one of the shadows' buffer's; yz: its corner on the picture
};

Texture2DMS<float4, 4> tile4 : register(t0);
Texture2D<float4> tile1 : register(t0);
Texture2D<float> shades : register(t0);
SamplerState even : register(s1);

float4 place_vs(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2(id & 1, id >> 1);
  float2 pixel = lerp(rect.xy, rect.zw, corner);
  return float4((pixel / target.xy * float2(2.0, -2.0)) + float2(-1.0, 1.0), 0.0, 1.0);
}

// The tile's samples, averaged (premultiplied: laid over the picture as they are).
float4 tile4_ps(float4 position : SV_Position) : SV_Target {
  int2 at = int2(position.xy - target.zw);
  return (tile4.Load(at, 0) + tile4.Load(at, 1) + tile4.Load(at, 2) + tile4.Load(at, 3)) * 0.25;
}

float4 tile1_ps(float4 position : SV_Position) : SV_Target {
  return tile1.Load(int3(int2(position.xy - target.zw), 0));
}

float2 outline_point(uint at) {
  float4 row = outline[at >> 1];
  return (at & 1) != 0 ? row.zw : row.xy;
}

// How far a pixel is from the outline (pixels; less than 0 inside): the nearest of its edges, the sign
// by how many of them a line from it crosses.
float outline_distance(float2 at) {
  uint count = (uint)shade.w;
  float2 first = outline_point(0);
  float nearest = dot(at - first, at - first);
  float inside = 1.0;
  uint before = count - 1;
  [loop] for (uint corner = 0; corner < count; ++corner) {
    float2 here = outline_point(corner);
    float2 edge = outline_point(before) - here;
    float2 from = at - here;
    float2 off = from - (edge * saturate(dot(from, edge) / dot(edge, edge)));
    nearest = min(nearest, dot(off, off));
    bool3 crossing = bool3(at.y >= here.y, at.y < here.y + edge.y, edge.x * from.y > edge.y * from.x);
    if (all(crossing) || all(!crossing)) {
      inside = -inside;
    }
    before = corner;
  }
  return inside * sqrt(nearest);
}

// The case's shade, into the shadows' buffer (one channel: how much): its outline as seen, moved and
// softened - it turns, tips and moves with the case. A buffer pixel stands for grid.x of the picture's
// each way: its middle's distance is the one taken.
float4 shadow_ps(float4 position : SV_Position) : SV_Target {
  float2 at = (position.xy * grid.x) + grid.yz;
  float distance = outline_distance(at) + shade.z;
  float alpha = shade.y * (1.0 - smoothstep(-shade.x, shade.x, distance));
  return alpha.xxxx;
}

// The shadows' buffer over the band (premultiplied black), stretched back to the picture's pixels.
float4 shades_ps(float4 position : SV_Position) : SV_Target {
  uint width;
  uint height;
  shades.GetDimensions(width, height);
  float2 texel = (position.xy - grid.yz) / grid.x;
  float alpha = shades.SampleLevel(even, texel / float2(width, height), 0.0);
  return float4(0.0, 0.0, 0.0, alpha);
}
