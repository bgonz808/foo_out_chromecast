// A picture into NV12 on the graphics card's 3D engine (gpu_nv12.cpp): drawn into the
// NV12 texture's two planes, with nv12.h's arithmetic - BT.709, limited range;
// brightness per pixel, colour per 2x2 block from the block's average.
//
// The picture may be a layout with the visualizer's picture set into it: `visual`, its
// own size, read where it is at `origin` (not drawn into the layout first). An empty
// place (extent 0) is a plain conversion.
// Compiled when the component is built (the Windows SDK's fxc; see src/core/CMakeLists.txt).

Texture2D<float4> picture : register(t0);
Texture2D<float4> visual : register(t1);

cbuffer Place : register(b0) {
  int2 origin;
  int2 extent;
};

// One triangle covering the whole target.
float4 cover(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2((id << 1) & 2, id & 2);
  return float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
}

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

// The picture's pixel at `at`: the visualizer's inside its place, the layout's elsewhere.
float3 texel(int2 at) {
  int2 inside = at - origin;
  [branch] if (all(inside >= 0) && all(inside < extent)) {
    return visual.Load(int3(inside, 0)).rgb;
  }
  return picture.Load(int3(at, 0)).rgb;
}

// The brightness plane (8 bits a pixel), at the picture's size.
float brightness(float4 position : SV_Position) : SV_Target {
  return (16.0 + 219.0 * dot(texel(int2(position.xy)), kLuma)) / 255.0;
}

// The colour plane (blue difference, red difference), at half the size each way.
float2 colour(float4 position : SV_Position) : SV_Target {
  int2 at = int2(position.xy) * 2;
  float3 block = (texel(at) + texel(at + int2(1, 0)) + texel(at + int2(0, 1)) + texel(at + int2(1, 1))) * 0.25;
  float luma = dot(block, kLuma);
  return float2((128.0 + 224.0 * (block.b - luma) / 1.8556) / 255.0,
                (128.0 + 224.0 * (block.r - luma) / 1.5748) / 255.0);
}

// A shrunk copy of an area of the picture (the visualizer's place in the layout), for the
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
      sum += texel(int2(corner + (float2(x, y) + 0.5) * scale * 0.25));
    }
  }
  return float4(sum / 16.0, 1.0);
}
