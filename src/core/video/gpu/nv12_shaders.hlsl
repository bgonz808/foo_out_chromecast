// A picture into NV12 on the graphics card's 3D engine (gpu_nv12.cpp): drawn into the
// NV12 texture's two planes, with nv12.h's arithmetic - BT.709, limited range;
// brightness per pixel, colour per 2x2 block from the block's average.
// Compiled when the component is built (the Windows SDK's fxc; see src/core/CMakeLists.txt).

Texture2D<float4> picture : register(t0);

// One triangle covering the whole target.
float4 cover(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2((id << 1) & 2, id & 2);
  return float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
}

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

// The brightness plane (8 bits a pixel), at the picture's size.
float brightness(float4 position : SV_Position) : SV_Target {
  float3 colour = picture.Load(int3(position.xy, 0)).rgb;
  return (16.0 + 219.0 * dot(colour, kLuma)) / 255.0;
}

// The colour plane (blue difference, red difference), at half the size each way.
float2 colour(float4 position : SV_Position) : SV_Target {
  int2 at = int2(position.xy) * 2;
  float3 block = (picture.Load(int3(at, 0)).rgb + picture.Load(int3(at + int2(1, 0), 0)).rgb +
                  picture.Load(int3(at + int2(0, 1), 0)).rgb + picture.Load(int3(at + int2(1, 1), 0)).rgb) *
                 0.25;
  float luma = dot(block, kLuma);
  return float2((128.0 + 224.0 * (block.b - luma) / 1.8556) / 255.0,
                (128.0 + 224.0 * (block.r - luma) / 1.5748) / 255.0);
}
