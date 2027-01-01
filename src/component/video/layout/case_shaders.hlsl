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
  float4 look;                 // x: dim (0-1 of black over it all); y: 1 with a cover; z: 1 with an inlay; w: 1
                               // for the visualizer's light's factor alone (kept_band: case_ps, lid_ps)
  float4 blank;                // rgb: the print with no cover; a: the paper's grey with no inlay
  float4 tray;                 // rgb: the tray's colour (black, or clear as the lid); a: its depth from (mm)
  float4 tray_seen;            // x: the inlay's share seen through the tray's front (clear: some; black: none)
  // The nearest cases (two at most), in this case's view (mm): each four rows of its box - its middle,
  // then its edges' directions (xyz) with half its size along each (w); its corners (bit 0 x, bit 1 y,
  // bit 2 z); its silhouette as the light sees it (x across, y down, z toward the light).
  float4 near_box[8];
  float4 near_corners[16];
  float4 near_outline[16];
  float4 light_plane[2];  // xyz: the light's plane's across, then down (unit); w: each silhouette's points
  float4 neighbors;       // x: how many; y: the light's spread (softness a millimetre the light goes); zw: one
                          // over the half-size buffer's width and height, if worked out there (near_ps; 0: not)
  float4 above;           // rgb: the band's backdrop's light from above, as a tint (white: none)
  float4 below;           // rgb: from below
  float4 near_reach[2];   // where on the tile each neighbor can matter (pixels): left, top, right, bottom
  float4 over_outline[8];       // the outlines, moved in, of the cases drawn over this one (tile pixels; two points a row,
                          // four rows each): what they cover is not lit
  float4 over_by;       // x, y: their points; zw: the tile's size (pixels)
  float4 visual;        // the visualizer's light: x: the tile's left less its place's (pixels); y: one over its
                        // width; z: its strength (0: none); w: the way to it (y: -1 above, 1 below)
};

Texture2D<float4> cover : register(t0);
Texture2D<float4> inlay : register(t1);
Texture2D<float4> glow : register(t2);  // the visualizer's colors across the band (one row)
Texture2D<float4> near_half : register(t3);  // the neighbors' light and sky at half size (near_ps)
SamplerState stretch : register(s1);         // linear, clamped
SamplerState smooth : register(s0);

// jewel_case.h's CaseSurface.
static const uint kPrint = 0;
static const uint kInlay = 1;
static const uint kTrayFront = 2;
static const uint kPlastic = 3;
static const uint kRibbed = 4;
static const uint kGap = 5;

// The visualizer's light's factor (what its light, white at its strength, adds at a pixel), kept over
// this range in an 8-bit buffer (lit_ps multiplies it back): the most a surface takes is about 1.7 (lit's
// 1.1 and coat's 1, at the strength 0.8).
static const float kFactorRange = 2.0;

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

// A box's faces, each its corners in order round it (bit 0 x, bit 1 y, bit 2 z): x = 0 and 1, y, z.
static const uint4 kFaces[6] = {uint4(0, 2, 6, 4), uint4(1, 3, 7, 5), uint4(0, 1, 5, 4),
                                uint4(2, 3, 7, 6), uint4(0, 1, 3, 2), uint4(4, 5, 7, 6)};

// One edge's part of a polygon's form factor seen from a point on a surface facing `normal` (unit
// `one` to `other`): its angle, by how squarely its plane with the point faces the normal.
float edge_share(float3 one, float3 other, float3 normal) {
  float3 across = cross(one, other);
  float size = length(across);
  return size > 1e-6 ? acos(clamp(dot(one, other), -1.0, 1.0)) * (dot(normal, across) / size) : 0.0;
}

// How much of the sky neighbor `which` hides from `here` on a surface facing `normal`: its broad face
// toward `here`, if wholly over the surface, a polygon's form factor (case_view.h broad_occlusion, the
// twin: of its two broad faces only the one on this side can face it).
float near_occlusion(uint which, float3 here, float3 normal) {
  uint first = which * 8;
  float3 middle = (near_corners[first].xyz + near_corners[first + 7].xyz) * 0.5;
  float3 depth = near_corners[first + 4].xyz - near_corners[first].xyz;
  uint4 face = dot(here - middle, depth) > 0.0 ? kFaces[5] : kFaces[4];
  float3 c0 = near_corners[first + face.x].xyz;
  float3 c1 = near_corners[first + face.y].xyz;
  float3 c2 = near_corners[first + face.z].xyz;
  float3 c3 = near_corners[first + face.w].xyz;
  float3 centre = (c0 + c1 + c2 + c3) * 0.25;
  bool over = dot(c0 - here, normal) > 0.0 && dot(c1 - here, normal) > 0.0 && dot(c2 - here, normal) > 0.0 &&
              dot(c3 - here, normal) > 0.0;
  float hidden = 0.0;
  [branch] if (over && dot(centre - middle, here - centre) > 0.0) {
    float3 a0 = normalize(c0 - here);
    float3 a1 = normalize(c1 - here);
    float3 a2 = normalize(c2 - here);
    float3 a3 = normalize(c3 - here);
    hidden = saturate(abs(edge_share(a0, a1, normal) + edge_share(a1, a2, normal) + edge_share(a2, a3, normal) +
                          edge_share(a3, a0, normal)) / 6.2831853);
  }
  return hidden;
}

// How much of the light reaches `here` past neighbor `which` (case_view.h light_past, the twin): its
// silhouette's shadow, its edge soft by the light's spread times how far the light goes from the box.
float near_light(uint which, float3 here) {
  uint count = (uint)(which == 0 ? light_plane[0].w : light_plane[1].w);
  if (count < 3) {
    return 1.0;
  }
  float along = dot(here, light.xyz);
  uint row = which * 4;
  if (along >= near_box[row].w) {
    return 1.0;  // (nearer the light than all of it)
  }
  float2 at = float2(dot(here, light_plane[0].xyz), dot(here, light_plane[1].xyz));
  uint first = which * 8;
  float nearest = 1e30;
  float edge_along = 0.0;
  bool inside = false;
  uint before = count - 1;
  [loop] for (uint corner = 0; corner < count; ++corner) {
    float3 vertex = near_outline[first + corner].xyz;
    float3 other = near_outline[first + before].xyz;
    float2 edge = other.xy - vertex.xy;
    float2 from = at - vertex.xy;
    float share = saturate(dot(from, edge) / max(dot(edge, edge), 1e-12));
    float2 off = from - (edge * share);
    float distance = dot(off, off);
    if (distance < nearest) {
      nearest = distance;
      edge_along = lerp(vertex.z, other.z, share);
    }
    if ((vertex.y > at.y) != (other.y > at.y) && at.x < vertex.x + ((at.y - vertex.y) * edge.x / edge.y)) {
      inside = !inside;
    }
    before = corner;
  }
  float travel = edge_along - along;
  if (inside) {
    // Where the line from here along the light meets the box: each pair of faces a slab.
    float3 from_middle = here - near_box[row].xyz;
    float enter = -1e30;
    float leave = 1e30;
    [unroll] for (uint axis = 0; axis < 3; ++axis) {
      float4 edge = near_box[row + 1 + axis];
      float at_axis = dot(from_middle, edge.xyz);
      float pace = dot(light.xyz, edge.xyz);
      if (abs(pace) < 1e-6) {
        if (abs(at_axis) > edge.w) {
          return 1.0;
        }
      } else {
        float one = (-edge.w - at_axis) / pace;
        float other = (edge.w - at_axis) / pace;
        enter = max(enter, min(one, other));
        leave = min(leave, max(one, other));
      }
    }
    if (enter > leave || leave < 0.0) {
      return 1.0;
    }
    travel = max(enter, 0.0);
  } else if (!(travel > 0.0)) {
    return 1.0;
  }
  float soft = max(neighbors.y * travel, 1e-3);
  return smoothstep(-soft, soft, (inside ? -1.0 : 1.0) * sqrt(nearest));
}

// The light that reaches `here` (at `pixel` of the tile) past the neighbors (x; with `lit`: only where
// their shadows can fall), and the sky they leave it (y; with `sky`).
float2 from_neighbors(float3 here, float3 normal, float2 pixel, bool lit, bool sky) {
  float2 left = float2(1.0, 1.0);
  [loop] for (uint which = 0; which < (uint)neighbors.x; ++which) {
    float4 reach = near_reach[which];
    [branch] if (lit && all(pixel >= reach.xy) && all(pixel <= reach.zw)) {
      left.x *= near_light(which, here);
    }
    [branch] if (sky) {
      left.y -= near_occlusion(which, here, normal);
    }
  }
  return saturate(left);
}

static const float kFacingSharp = 16.0;  // how soon a different facing counts for nothing (1/16 apart, squared)
static const float kFacingLeast = 0.25;  // less of the four facing so than this: worked out here
static const float kFacingSame = 1.0 / 1024.0;  // the four stretched as one this near its facing (squared): one face

// The neighbors' light and sky at `pixel` of the tile, on a surface facing `normal` at `here`: the
// half-size buffer's four nearest - stretched smoothly as one where they all lie on its face (one
// fetch: most of it), else weighted as the stretch would weight them and by how nearly each faces as it
// does - or worked out here where too few do (a face too thin to show at half size: the gaps between
// cases, the edges).
float2 from_half(float2 pixel, float3 here, float3 normal, bool lit, bool sky) {
  if (!(neighbors.x > 0.5)) {
    return float2(1.0, 1.0);
  }
  float2 left = float2(1.0, 1.0);
  bool done = false;
  float2 sum = float2(0.0, 0.0);
  float total = 0.0;
  [branch] if (neighbors.z > 0.0) {
    float4 stretched = near_half.SampleLevel(stretch, pixel * 0.5 * neighbors.zw, 0.0);
    float2 off = ((stretched.zw * 2.0) - 1.0) - normal.xy;
    [branch] if (dot(off, off) < kFacingSame) {
      left = stretched.xy;
      done = true;
    } else {
      float2 at = (pixel * 0.5) - 0.5;
      float2 part = at - floor(at);
      int2 corner = int2(floor(at));
      [unroll] for (uint which = 0; which < 4; ++which) {
        int2 step = int2(which & 1, which >> 1);
        float4 texel = near_half.Load(int3(corner + step, 0));
        float2 apart = ((texel.zw * 2.0) - 1.0) - normal.xy;
        float2 share = lerp(1.0 - part, part, float2(step));
        float weight = share.x * share.y * saturate(1.0 - (dot(apart, apart) * kFacingSharp));
        sum += texel.xy * weight;
        total += weight;
      }
    }
  }
  [branch] if (!done) {
    [branch] if (total < kFacingLeast) {
      left = from_neighbors(here, normal, pixel, lit, sky);
    } else {
      left = sum / total;
    }
  }
  return left;
}

// The cases drawn over this one: their outlines (moved in) into the tile's depth at its very front,
// so that nothing of this one under them is worked out. Each fanned from its first point into six
// triangles at most; those past its points come to nothing.
static const uint kCoverVertices = 18;
float4 cover_vs(uint id : SV_VertexID) : SV_Position {
  uint which = id / kCoverVertices;
  uint fan = (id % kCoverVertices) / 3;
  uint corner = id % 3;
  uint points = (uint)(which == 0 ? over_by.x : over_by.y);
  if (fan + 2 >= points) {
    return float4(0.0, 0.0, 0.0, 1.0);
  }
  uint index = corner == 0 ? 0 : fan + corner;
  float4 row = over_outline[(which * 4) + (index >> 1)];
  float2 pixel = (index & 1) == 0 ? row.xy : row.zw;
  return float4(((pixel.x / over_by.z) * 2.0) - 1.0, 1.0 - ((pixel.y / over_by.w) * 2.0), 0.0, 1.0);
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

// The backdrop's light toward `normal`: its color above and below, between by how far up it faces
// (y down: up is -y).
float3 surround(float3 normal) {
  return lerp(below.rgb, above.rgb, saturate(0.5 - (normal.y * 0.5)));
}

// The visualizer's light at `pixel` of the tile: the color of the strip of it across from it, at its
// strength (none: black).
float3 visual_color(float2 pixel) {
  float3 color = glow.SampleLevel(smooth, float2((pixel.x + visual.x) * visual.y, 0.5), 0.0).rgb;
  return visual.z > 0.0 ? color * visual.z : float3(0.0, 0.0, 0.0);
}

// The way to the visualizer: on the wall behind, above the band (or below): up and back, half each.
float3 toward_visual() {
  return normalize(float3(0.0, visual.w, 1.0));
}

static const float kVisualBounce = 0.1;  // what it lights round the room: a little on every face
static const float kOutside = 1.3;  // mm out from inside the case to past its lid (1.2 mm)
static const float kShows = 0.02;   // a highlight too faint to show the neighbors' shadow in it
static const float kSlant = 1.5;    // a sheen this much its straight-on (past 60 degrees): the sky shows in it
// The plastic's coat over whatever lies under it: the light's highlight, the sky's sheen and the
// visualizer's (`left`: the light and the sky the neighbors leave it; `shown`: visual_color).
float3 coat(float3 normal, float3 to_eye, float gloss, float2 left, float3 shown) {
  float3 halfway = normalize(light.xyz + to_eye);
  float highlight = pow(saturate(dot(normal, halfway)), finish.y) * gloss * left.x;
  float3 reflected = reflect(-to_eye, normal);
  float3 mirrored = (sky(reflected) * surround(reflected) * left.y) + (shown * saturate(dot(reflected, toward_visual())));
  return highlight.xxx + (sheen(dot(normal, to_eye), gloss) * mirrored);
}

float3 lit(float3 base, float3 normal, float2 left, float3 shown) {
  return base * ((light.w * left.y * surround(normal)) + ((1.0 - light.w) * saturate(dot(normal, light.xyz)) * left.x) +
                 (shown * (saturate(dot(normal, toward_visual())) + kVisualBounce)));
}

// The neighbors' light and sky at half the tile's size, with the facing of the surface they were
// worked out on (its normal's x and y, -1 to 1 as 0 to 1; cleared: 0, which no surface faces).
float4 near_ps(CaseOut input) : SV_Target {
  float3 unbent = normalize(mul(float4(normalize(input.normal), 0.0), to_view).xyz);
  float2 left = from_neighbors(input.view, unbent, input.position.xy * 2.0, dot(unbent, light.xyz) > 0.0, true);
  return float4(left, (unbent.xy * 0.5) + 0.5);
}

// What a surface of the case shows with `shown` (the visualizer's light on it: it comes in through lit and
// coat alone, in each by a sum, so that the colour is linear in it).
float3 case_colour(uint surface, float3 printed, float3 inlaid, float3 plastic, float3 seen, float3 to_eye,
                   float2 left, float3 shown) {
  float gloss = finish.x;
  if (surface == kPrint) {
    float3 paper = look.y > 0.5 ? printed : blank.rgb;
    return lit(paper, seen, left, shown);
  }
  if (surface == kInlay || surface == kTrayFront) {
    float3 paper = look.z > 0.5 ? inlaid : blank.aaa;
    if (surface == kTrayFront) {
      return lit(lerp(min(tray.rgb, tint.rgb * 0.2), paper, tray_seen.x), seen, left, shown);  // the tray, behind the lid's clear strip
    }
    return lit(paper, seen, left, shown) + (coat(seen, to_eye, gloss, left, shown) * 0.6);  // behind the tray's clear wall
  }
  if (surface == kGap) {
    return lit(lerp(tray.rgb, tint.rgb, 0.3) * 0.35, seen, left, shown);
  }
  // The plastic, ribbed or plain: the lid's clear edge in front, the tray seen through the sides behind.
  return lit(plastic, seen, left, shown) + coat(seen, to_eye, gloss, left, shown);
}

// What the visualizer's light adds (`added`, white at its strength) to a colour `dark` without it, as
// kept (kFactorRange). Lit again, the sum is cut at white (lit_ps): as drawn, for a case not dimmed. A
// dimmed one is cut before its dimming, so its light stops where its colour reaches white - exactly so
// for the light at its brightest, a little short of it for a fainter light near white, never past it.
float3 factor_of(float3 added, float3 dark) {
  float3 room = look.x > 0.0 ? min(added, max(1.0 - dark, 0.0)) : added;
  return room * (1.0 - look.x) / kFactorRange;
}

float4 case_ps(CaseOut input) : SV_Target {
  // (Everything with a rate of change first: outside any branch.)
  float footprint = fwidth(input.model.x);
  float3 printed = cover.Sample(smooth, print_crop.xy + (input.uv * print_crop.zw)).rgb;
  float3 inlaid = inlay.Sample(smooth, input.uv).rgb;
  float3 normal = normalize(input.normal);
  float3 unbent = normalize(mul(float4(normal, 0.0), to_view).xyz);
  // (What lies inside the case - the print, the inlay, the gap - is enclosed by it: the neighbors as
  // seen from just outside its lid, where it is worked out here.)
  bool inside = input.surface == kPrint || input.surface == kInlay || input.surface == kTrayFront || input.surface == kGap;
  float3 at = inside ? input.view + (unbent * kOutside) : input.view;
  // (The neighbors' shadow only on what faces the light.)
  float2 left = from_half(input.position.xy, at, unbent, dot(unbent, light.xyz) > 0.0, true);
  if (input.surface == kRibbed) {
    // The edges' ribs: ridges across x, bent into the normal; finer than a few pixels, gone.
    normal = rib_normal(input.model.x, finish.z, finish.w, footprint, normal, float3(1.0, 0.0, 0.0));
  }
  float3 seen = normalize(mul(float4(normal, 0.0), to_view).xyz);
  float3 to_eye = normalize(-input.view);
  float3 plastic = input.model.z < tray.a ? tint.rgb : tray.rgb;
  if (look.w > 0.5) {
    // The visualizer's light's factor alone: what its light, white at its strength, adds here.
    float3 dark = case_colour(input.surface, printed, inlaid, plastic, seen, to_eye, left, float3(0.0, 0.0, 0.0));
    float3 added = case_colour(input.surface, printed, inlaid, plastic, seen, to_eye, left, visual.zzz) - dark;
    return float4(factor_of(added, dark), 1.0);
  }
  float3 shown = visual_color(input.position.xy);
  float3 colour = case_colour(input.surface, printed, inlaid, plastic, seen, to_eye, left, shown);
  return float4(saturate(colour) * (1.0 - look.x), 1.0);
}

// The clear lid: its own faint tint, the highlight and the sheen - over what lies under it
// (premultiplied: the colour already scaled by its cover). How much it covers: its tint and the
// light's and the sky's shine; the visualizer's shine is added over that (a reflection adds light,
// it does not hide what lies under it - and so the colour is linear in the visualizer's light).
float4 lid_ps(CaseOut input) : SV_Target {
  float3 seen = normalize(mul(float4(normalize(input.normal), 0.0), to_view).xyz);
  float3 to_eye = normalize(-input.view);
  // (The neighbors' shadow only where its highlight shows, the sky they hide only where its sheen does:
  // seen at a slant - the edges, the gaps between cases.)
  float3 halfway = normalize(light.xyz + to_eye);
  bool glinting = pow(saturate(dot(seen, halfway)), finish.y) * finish.x > kShows;
  bool sheening = sheen(dot(seen, to_eye), finish.x) > kSlant * kStraightOn * finish.x;
  float2 left = float2(1.0, 1.0);
  [branch] if (glinting || sheening) {
    left = from_half(input.position.xy, input.view, seen, glinting, sheening);
  }
  float3 shine = coat(seen, to_eye, finish.x, left, float3(0.0, 0.0, 0.0));
  float cover_share = saturate(tint.a + max(shine.r, max(shine.g, shine.b)));
  float3 shown = look.w > 0.5 ? visual.zzz : visual_color(input.position.xy);
  float3 visual_shine = coat(seen, to_eye, finish.x, left, shown) - shine;
  if (look.w > 0.5) {
    return float4(factor_of(visual_shine, (tint.rgb * tint.a) + shine), cover_share);  // (its factor alone)
  }
  float3 colour = (tint.rgb * tint.a) + shine + visual_shine;
  return float4(saturate(colour) * (1.0 - look.x), cover_share);
}

// ---------------------------------------------------------------- the tile, into the picture

cbuffer Place : register(b1) {
  float4 rect;        // where the quad goes on the picture (pixels): left, top, right, bottom
  float4 target;      // xy: the picture's size (pixels); zw: the tile's corner on the picture
  float4 shade;       // x: the least softness (pixels: a buffer pixel); y: the shadow's strength (0-1); z: how
                      // far inside its outline its edge lies (pixels); w: the outline's points
  float4 outline[4];  // the shadow's outline (pixels): the case carried along the light to the wall; two
                      // points a row
  float4 softness[2];  // how soft its edge is at each point (pixels): the further the light went, the softer
  float4 grid;        // x: the picture's pixels to one of the shadows' buffer's; yz: its corner on the picture
  float4 corners[8];  // xyz: the case's corners about its middle (millimetres; bit 0 x, bit 1 y, bit 2 z)
  float4 wall;        // xy: the wall's point behind the case's middle, seen (pixels); z: its depth past
                      // the middle (mm);
                      // w: the picture's pixels a millimetre on the wall
  float4 footprint;   // the corners seen straight back on the wall (pixels): left, top, right, bottom
  float4 occlusion;   // x: its strength (the sky's share of the wall's light); y: the floor (less shows
                      // nothing); z: how far past the footprint it is drawn (pixels)
  float4 covered[4];  // the case's own outline as seen (pixels; two points a row): nothing of it shows under it
  float4 covered_by;  // x: its points; y: its turn (1 or -1); z: how far in from its edge shading stops (pixels)
  float4 source;      // the visualizer's light: its strip in its picture (0 to 1: left, top, right, bottom)
  float4 glow_at;     // its light on the kept band (lit_ps): x: its place's left (pixels); y: one over its width
};

Texture2DMS<float4, 4> tile4 : register(t0);
Texture2D<float4> tile1 : register(t0);
Texture2D<float> shades : register(t0);
Texture2D<float4> picture : register(t0);  // the visualizer's
Texture2D<float4> kept_band : register(t0);  // the still band without the visualizer's light
Texture2D<float4> factor : register(t1);     // what its light adds at each pixel of it, over kFactorRange
SamplerState even : register(s1);

float4 place_vs(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2(id & 1, id >> 1);
  float2 pixel = lerp(rect.xy, rect.zw, corner);
  return float4((pixel / target.xy * float2(2.0, -2.0)) + float2(-1.0, 1.0), 0.0, 1.0);
}

// The still band lit by the visualizer (case_style.cpp's kept_band): what it holds, plus the light's
// colour across from each pixel times the factor kept there - as the cases drawn with it would be.
float4 lit_ps(float4 position : SV_Position) : SV_Target {
  int2 at = int2(position.xy - target.zw);
  float4 kept = kept_band.Load(int3(at, 0));
  float3 added = factor.Load(int3(at, 0)).rgb * kFactorRange;
  float3 shown = glow.SampleLevel(smooth, float2((position.x - glow_at.x) * glow_at.y, 0.5), 0.0).rgb;
  return float4(saturate(kept.rgb + (shown * added)), kept.a);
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

float softness_at(uint at) {
  float4 row = softness[at >> 2];
  uint place = at & 3;
  return dot(row, float4(place == 0, place == 1, place == 2, place == 3));
}

// How far a pixel is from the outline (pixels; less than 0 inside), the sign by how many of its edges a
// line from it crosses; and how soft the outline is at its nearest point (between its two ends').
float2 outline_edge(float2 at) {
  uint count = (uint)shade.w;
  float nearest = 1e30;
  float soft = 0.0;
  float inside = 1.0;
  uint before = count - 1;
  [loop] for (uint corner = 0; corner < count; ++corner) {
    float2 here = outline_point(corner);
    float2 edge = outline_point(before) - here;
    float2 from = at - here;
    float along = saturate(dot(from, edge) / dot(edge, edge));
    float2 off = from - (edge * along);
    float distance = dot(off, off);
    if (distance < nearest) {
      nearest = distance;
      soft = lerp(softness_at(corner), softness_at(before), along);
    }
    bool3 crossing = bool3(at.y >= here.y, at.y < here.y + edge.y, edge.x * from.y > edge.y * from.x);
    if (all(crossing) || all(!crossing)) {
      inside = -inside;
    }
    before = corner;
  }
  return float2(inside * sqrt(nearest), soft);
}

// How much of the sky the case hides from the wall at `at` (picture pixels): the cosine-weighted
// share of the half sphere over it the box covers - each face it sees, a polygon's form factor
// (core/video/layout/case_view.h box_occlusion: the processor's twin, tested there).
float wall_occlusion(float2 at) {
  float3 here = float3((at - wall.xy) / wall.w, wall.z);
  float total = 0.0;
  [unroll] for (uint face = 0; face < 6; ++face) {
    float3 c0 = corners[kFaces[face].x].xyz;
    float3 c1 = corners[kFaces[face].y].xyz;
    float3 c2 = corners[kFaces[face].z].xyz;
    float3 c3 = corners[kFaces[face].w].xyz;
    float3 centre = (c0 + c1 + c2 + c3) * 0.25;
    // (The box's middle is the origin: from it through the face's middle is outward.)
    if (dot(centre, here - centre) > 0.0) {
      float3 a0 = normalize(c0 - here);
      float3 a1 = normalize(c1 - here);
      float3 a2 = normalize(c2 - here);
      float3 a3 = normalize(c3 - here);
      float3 facing = float3(0.0, 0.0, -1.0);
      total += abs(edge_share(a0, a1, facing) + edge_share(a1, a2, facing) + edge_share(a2, a3, facing) +
                   edge_share(a3, a0, facing));
    }
  }
  return saturate(total / 6.2831853);
}

// The case's shade, into the shadows' buffer (one channel: how much the wall darkens): the case carried
// along the light to the wall, sharp where its light went a little way, soft where it went far, taking
// the light's share of the wall's light; and the sky it hides from the wall near it taking the sky's,
// less a floor, fading out over the last third of how far it is drawn - it turns, tips and moves with
// the case. A buffer pixel stands for grid.x of the picture's each way: its middle's is the one taken.
float4 shadow_ps(float4 position : SV_Position) : SV_Target {
  float2 at = (position.xy * grid.x) + grid.yz;
  // Under the case itself (deeper in than covered_by.z), none of it shows: nothing worked out.
  uint points = (uint)covered_by.x;
  float deepest = 1e30;
  [loop] for (uint corner = 0; corner < points; ++corner) {
    uint after = (corner + 1) % points;
    float4 row = covered[corner >> 1];
    float4 next_row = covered[after >> 1];
    float2 here = (corner & 1) == 0 ? row.xy : row.zw;
    float2 next = (after & 1) == 0 ? next_row.xy : next_row.zw;
    float2 edge = next - here;
    float2 from = at - here;
    deepest = min(deepest, covered_by.y * ((edge.x * from.y) - (edge.y * from.x)) / max(length(edge), 1e-6));
  }
  if (points >= 3 && deepest > covered_by.z) {
    return float4(0.0, 0.0, 0.0, 0.0);
  }
  float shadow = 0.0;
  if (shade.w >= 3.0) {
    float2 edge = outline_edge(at);
    float soft = max(edge.y, shade.x);
    shadow = 1.0 - smoothstep(-soft, soft, edge.x + shade.z);
  }
  float2 off = max(max(footprint.xy - at, at - footprint.zw), 0.0);
  float shown = saturate(3.0 * (occlusion.z - length(off)) / occlusion.z);
  float hidden = 0.0;
  if (shown > 0.0) {
    hidden = shown * saturate((wall_occlusion(at) - occlusion.y) / (1.0 - occlusion.y));
  }
  return saturate((shade.y * shadow) + (occlusion.x * hidden)).xxxx;
}

// The shadows' buffer over the band (premultiplied black), stretched back to the picture's pixels;
// fading out toward the band's top and bottom (shade.xy) over shade.z, so that a long one reaching
// past them ends softly, not cut off by the band's edge; as strong as the ground they fall on is there
// (shade.w).
float4 shades_ps(float4 position : SV_Position) : SV_Target {
  uint width;
  uint height;
  shades.GetDimensions(width, height);
  float2 texel = (position.xy - grid.yz) / grid.x;
  float alpha = shades.SampleLevel(even, texel / float2(width, height), 0.0);
  alpha *= saturate((position.y - shade.x) / shade.z) * saturate((shade.y - position.y) / shade.z);
  return float4(0.0, 0.0, 0.0, alpha * shade.w);
}

// ---------------------------------------------------------------- the visualizer's light

float3 linear_of(float3 encoded) {
  return encoded <= 0.04045 ? encoded / 12.92 : pow(max((encoded + 0.055) / 1.055, 0.0), 2.4);
}

float3 encoded_of(float3 light_level) {
  return light_level <= 0.0031308 ? light_level * 12.92 : (1.055 * pow(max(light_level, 0.0), 1.0 / 2.4)) - 0.055;
}

// One of the colors across the band: its column of the strip of the visualizer's picture (source),
// averaged in linear light - 16 across and 8 down, each a filtered 2 by 2.
float4 glow_ps(float4 position : SV_Position) : SV_Target {
  float column = floor(position.x);
  float2 from = float2(lerp(source.x, source.z, column / target.x), source.y);
  float2 to = float2(lerp(source.x, source.z, (column + 1.0) / target.x), source.w);
  float3 sum = float3(0.0, 0.0, 0.0);
  [unroll] for (uint down = 0; down < 8; ++down) {
    [unroll] for (uint across = 0; across < 16; ++across) {
      float2 at = lerp(from, to, (float2(across, down) + 0.5) / float2(16.0, 8.0));
      sum += linear_of(picture.SampleLevel(even, at, 0.0).rgb);
    }
  }
  return float4(encoded_of(sum / 128.0), 1.0);
}
