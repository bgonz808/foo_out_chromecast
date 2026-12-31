// A picture into NV12 (or P010, 10 bits) on the graphics card's 3D engine (gpu_nv12.cpp):
// drawn into the texture's two planes, with nv12.h's arithmetic - BT.709, limited range;
// brightness per pixel, colour per 2x2 block from the block's average.
//
// The picture may be a layout with the visualizer's picture set into it: `visual` read
// where it is at `origin` (not drawn into the layout first) - as it is when it is the
// place's size, scaled up into the place when the visualizer draws smaller (draw_scale.h:
// one that fell behind). An empty place (extent 0) is a plain conversion.
// Or the visualizer's picture is the whole picture and the layout a layer over it (`under`): the place
// is all of it, and each pixel the layout's (premultiplied) over the visualizer's by how much the
// layout covers there.
// Compiled when the component is built (the Windows SDK's fxc; see src/core/CMakeLists.txt).

Texture2D<float4> picture : register(t0);
Texture2D<float4> visual : register(t1);

SamplerState smooth : register(s0);  // bilinear, edges clamped

cbuffer Place : register(b0) {
  int2 origin;
  int2 extent;  // the place, in the picture's pixels
  int2 source;  // the visualizer's picture: the place's size, or smaller
  int under;    // not 0: the picture is a layer over the visualizer's, which fills the place
  int unused;
};

// The visualizer's picture at `inside` its place, scaled up: Catmull-Rom (sharper than
// bilinear, as the card's video processor scales) in five bilinear reads - the four
// corner taps of the sixteen, whose weights are smallest, left out and the rest weighed
// up to one.
float3 scaled(int2 inside) {
  float2 size = float2(source);
  float2 at = (float2(inside) + 0.5) * size / float2(extent);
  float2 centre = floor(at - 0.5) + 0.5;
  float2 f = at - centre;
  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 t0 = (centre - 1.0) / size;
  float2 t3 = (centre + 2.0) / size;
  float2 t12 = (centre + w2 / w12) / size;
  float3 sum = visual.SampleLevel(smooth, float2(t12.x, t0.y), 0).rgb * (w12.x * w0.y) +
               visual.SampleLevel(smooth, float2(t0.x, t12.y), 0).rgb * (w0.x * w12.y) +
               visual.SampleLevel(smooth, t12, 0).rgb * (w12.x * w12.y) +
               visual.SampleLevel(smooth, float2(t3.x, t12.y), 0).rgb * (w3.x * w12.y) +
               visual.SampleLevel(smooth, float2(t12.x, t3.y), 0).rgb * (w12.x * w3.y);
  float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
  return saturate(sum / weight);
}

// One triangle covering the whole target.
float4 cover(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2((id << 1) & 2, id & 2);
  return float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
}

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

// The picture's pixel at `at`: the visualizer's inside its place, the layout's elsewhere.
// `sharp`: a scaled visualizer read Catmull-Rom (the cast's picture), else bilinear (the
// preview's shrunk copy, which averages sixteen reads a pixel anyway).
float3 pixel(int2 at, bool sharp) {
  int2 inside = at - origin;
  float3 colour = float3(0, 0, 0);
  float4 over = float4(0, 0, 0, 0);
  [branch] if (under != 0) {
    over = picture.Load(int3(at, 0));
  }
  // (Where the layer covers the visualizer wholly, its picture is not read at all.)
  [branch] if (over.a >= 1.0 || any(inside < 0) || any(inside >= extent)) {
    colour = picture.Load(int3(at, 0)).rgb;
  } else if (all(source == extent)) {
    colour = visual.Load(int3(inside, 0)).rgb;
  } else if (sharp) {
    colour = scaled(inside);
  } else {
    colour = visual.SampleLevel(smooth, (float2(inside) + 0.5) / float2(extent), 0).rgb;
  }
  [flatten] if (under != 0 && over.a < 1.0) {
    colour = saturate(over.rgb + colour * (1.0 - over.a));
  }
  return colour;
}

float3 texel(int2 at) {
  return pixel(at, true);
}

// The average of the 2 x 2 pixels from `at`: inside a scaled place one bilinear read at
// the block's middle (the colour plane is half the size each way: its detail is the
// scaled picture's at most), elsewhere the four.
float3 block(int2 at) {
  int2 inside = at - origin;
  float3 average = float3(0, 0, 0);
  [branch] if (under != 0 && any(source != extent)) {
    // The layer's four over the scaled picture's one read: as the place alone is averaged below.
    float4 over = (picture.Load(int3(at, 0)) + picture.Load(int3(at + int2(1, 0), 0)) +
                   picture.Load(int3(at + int2(0, 1), 0)) + picture.Load(int3(at + int2(1, 1), 0))) * 0.25;
    float3 below = visual.SampleLevel(smooth, (float2(inside) + 1.0) / float2(extent), 0).rgb;
    average = saturate(over.rgb + below * (1.0 - over.a));
  } else if (any(source != extent) && all(inside >= 0) && all(inside + 1 < extent)) {
    average = visual.SampleLevel(smooth, (float2(inside) + 1.0) / float2(extent), 0).rgb;
  } else {
    average = (texel(at) + texel(at + int2(1, 0)) + texel(at + int2(0, 1)) + texel(at + int2(1, 1))) * 0.25;
  }
  return average;
}

// The brightness plane (8 bits a pixel), at the picture's size.
float brightness(float4 position : SV_Position) : SV_Target {
  return (16.0 + 219.0 * dot(texel(int2(position.xy)), kLuma)) / 255.0;
}

// The colour plane (blue difference, red difference), at half the size each way.
float2 colour(float4 position : SV_Position) : SV_Target {
  float3 average = block(int2(position.xy) * 2);
  float luma = dot(average, kLuma);
  return float2((128.0 + 224.0 * (average.b - luma) / 1.8556) / 255.0,
                (128.0 + 224.0 * (average.r - luma) / 1.5748) / 255.0);
}

// The same for P010 (10 bits, in the high bits of each 16-bit word: the planes' targets
// are 16-bit): the 10-bit codes - black 64, white 940, no colour 512 - rounded, then
// placed as P010 holds them (code x 64, the low 6 bits 0). From 8-bit pictures the codes
// fall between the 8-bit steps: no shade of the picture merges with its neighbour.
static const float kTenBits = 64.0 / 65535.0;

float brightness10(float4 position : SV_Position) : SV_Target {
  return round(64.0 + 876.0 * dot(texel(int2(position.xy)), kLuma)) * kTenBits;
}

float2 colour10(float4 position : SV_Position) : SV_Target {
  float3 average = block(int2(position.xy) * 2);
  float luma = dot(average, kLuma);
  return float2(round(512.0 + 896.0 * (average.b - luma) / 1.8556),
                round(512.0 + 896.0 * (average.r - luma) / 1.5748)) * kTenBits;
}

// A shrunk copy of an area of the picture (all of it, or the visualizer's place), for the
// preview that shows the cast's own pictures: each pixel the average of 4 x 4 points
// spread over the area it stands for. The picture as converted: the layout with `visual`
// in its place, or the layout alone.
cbuffer Shrink : register(b1) {
  float2 from;   // the area's corner, in the picture's pixels
  float2 scale;  // the picture's pixels one shrunk pixel stands for, each way
};

float4 shrunk(float4 position : SV_Position) : SV_Target {
  float2 corner = from + floor(position.xy) * scale;
  float3 sum = 0;
  [unroll] for (int y = 0; y < 4; ++y) {
    [unroll] for (int x = 0; x < 4; ++x) {
      sum += pixel(int2(corner + (float2(x, y) + 0.5) * scale * 0.25), false);
    }
  }
  return float4(sum / 16.0, 1.0);
}
