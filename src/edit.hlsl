// The editor's shaders, with the arithmetic of Chrono 1's src/lib/editRender.ts step by step: the
// same photo and the same edit give the same pixels. The build turns each entry point into a header
// (CMakeLists.txt), and edit_render.cpp runs them.

cbuffer Constants : register(b0) {
  float4 mapX, mapY;  // from a full pixel (x, y, 1) to each of the source's 0-to-1 coordinates
  // Where the target's pixels sit in the edited photo, at full size: its top left and how many
  // target pixels make one full pixel.
  float2 offset;
  float2 full;
  float2 size;  // the target's
  float scale;
  float sharpSigma;
  // Luz y color, -1 to 1.
  float brightness, contrast, highlights, shadows;
  float temperature, saturation;
  // The blur.
  float2 stepUv;
  float sigma;
  int taps;
  // The effects, 0 to 1.
  float sharpen, soft;
  float glow, bw, sepia, warm;
  float cool, vignette, grain;
  float premultiply;  // 1 on screen, where Direct2D wants premultiplied alpha
};

Texture2D image : register(t0);
Texture2D blurredImage : register(t1);
SamplerState smooth : register(s0);

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

float2 fullPixel(float2 px) { return offset + px / scale; }

// Between passes a color goes premultiplied by its alpha, so mixing it with one that does not show (the
// black or the white kept under a transparent part) leaves it as it is. This gives the color back.
float3 straight(float4 px) { return px.rgb / max(px.a, 1e-5); }

float4 vertex(uint id : SV_VertexID) : SV_Position {
  return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);  // one triangle over the whole target
}

float3 toLinear(float3 c) { return lerp(c / 12.92, pow(abs(c + 0.055) / 1.055, 2.4), step(0.04045, c)); }
float3 toGamma(float3 c) { return lerp(c * 12.92, 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055, step(0.0031308, c)); }

// Contrast bends the tones around the middle without clipping either end.
float curve(float x, float k) {
  return x < 0.5 ? 0.5 * pow(abs(2.0 * x), k) : 1.0 - 0.5 * pow(abs(2.0 - 2.0 * x), k);
}

// The photo's own pixels premultiplied, one to one, for a photo with transparency.
float4 premultiplied(float4 pos : SV_Position) : SV_Target {
  const float4 px = image.Load(int3(pos.xy, 0));
  return float4(px.rgb * px.a, px.a);
}

// The photo turned, straightened and cropped, then Luz y color.
float4 base(float4 pos : SV_Position) : SV_Target {
  // Past the photo's edge (the tiles' margins) the edge pixel repeats, as a texture does.
  const float2 at = clamp(fullPixel(pos.xy), 0.5, full - 0.5);
  const float4 px = image.Sample(smooth, float2(dot(mapX.xyz, float3(at, 1.0)), dot(mapY.xyz, float3(at, 1.0))));
  // Brillo is exposure, 1.2 stops at 100; Temperatura shifts the white balance, keeping the
  // luminance.
  float3 lin = toLinear(straight(px)) * exp2(brightness * 1.2);
  const float y0 = dot(lin, kLuma);
  lin *= float3(1.0 + 0.25 * temperature, 1.0, 1.0 - 0.25 * temperature);
  lin *= y0 / max(dot(lin, kLuma), 1e-6);
  float3 c = toGamma(clamp(lin, 0.0, 1.0));
  // Luces and Sombras move the bright and the dark tones; black and white stay where they are.
  const float l = dot(c, kLuma);
  const float d =
      (shadows * (1.0 - smoothstep(0.0, 0.55, l)) + highlights * smoothstep(0.45, 1.0, l)) * 1.8 * l * (1.0 - l);
  const float l2 = clamp(l + d, 0.0, 1.0);
  c = clamp(l > 0.0001 ? c * (l2 / l) : c + d, 0.0, 1.0);
  const float k = exp2(contrast * 1.3);
  c = float3(curve(c.r, k), curve(c.g, k), curve(c.b, k));
  c = clamp(lerp(dot(c, kLuma).xxx, c, 1.0 + saturation), 0.0, 1.0);
  return float4(c * px.a, px.a);
}

// Copies a texture to a target of another size (the blur works on a smaller copy).
float4 copy(float4 pos : SV_Position) : SV_Target { return image.SampleLevel(smooth, pos.xy / size, 0); }

// One direction of a Gaussian blur.
float4 blur(float4 pos : SV_Position) : SV_Target {
  const float2 uv = pos.xy / size;
  float4 sum = image.SampleLevel(smooth, uv, 0);
  float total = 1.0;
  for (int i = 1; i <= taps; i++) {
    const float w = exp(-float(i * i) / (2.0 * sigma * sigma));
    sum += w * (image.SampleLevel(smooth, uv + stepUv * float(i), 0) +
                image.SampleLevel(smooth, uv - stepUv * float(i), 0));
    total += 2.0 * w;
  }
  return sum / total;
}

float hash(float2 p) {
  const uint2 q = uint2(int2(p) + 65536);
  uint h = q.x * 1597334677u ^ q.y * 3812015801u;
  h = h * 1664525u + 1013904223u;
  h ^= h >> 16;
  h *= 2246822519u;
  h ^= h >> 13;
  return float(h) / 4294967295.0;
}

// The effects, in a fixed order: detail (Nitidez, Suave, Resplandor), color (Blanco y negro, Sepia,
// Cálido, Frío), then the frame's finish (Viñeta, Grano).
float4 finish(float4 pos : SV_Position) : SV_Target {
  const float2 uv = pos.xy / size;
  const float4 px = image.SampleLevel(smooth, uv, 0);
  float3 c = straight(px);
  const float2 at = fullPixel(pos.xy);
  // From the middle (0) to a corner (1).
  const float edge = length(at / full - 0.5) * 1.41421356;
  if (sharpen > 0.0) {
    const int r = int(min(ceil(2.0 * sharpSigma), 4.0));
    float4 sum = 0;
    for (int dy = -r; dy <= r; dy++)
      for (int dx = -r; dx <= r; dx++) {
        const float w = exp(-float(dx * dx + dy * dy) / (2.0 * sharpSigma * sharpSigma));
        sum += w * image.SampleLevel(smooth, uv + float2(dx, dy) / size, 0);
      }
    c = clamp(c + (c - straight(sum)) * sharpen * 1.5, 0.0, 1.0);
  }
  const float3 blurred = straight(blurredImage.SampleLevel(smooth, uv, 0));
  // Suave: sharp in the middle, softer toward the edges, as Picasa's.
  c = lerp(c, blurred, soft * smoothstep(0.15, 0.9, edge));
  // Resplandor: the blurred light added over the photo, as a screen blend.
  c = 1.0 - (1.0 - c) * (1.0 - blurred * glow * 0.6);
  c = lerp(c, dot(c, kLuma).xxx, bw);
  const float3 brown = float3(dot(c, float3(0.393, 0.769, 0.189)), dot(c, float3(0.349, 0.686, 0.168)),
                              dot(c, float3(0.272, 0.534, 0.131)));
  c = lerp(c, clamp(brown, 0.0, 1.0), sepia);
  c = lerp(c, clamp(c * float3(1.1, 1.0, 0.85) + float3(0.02, 0.01, 0.0), 0.0, 1.0), warm);
  c = lerp(c, clamp(c * float3(0.88, 1.0, 1.1), 0.0, 1.0), cool);
  c *= 1.0 - vignette * 0.75 * smoothstep(0.35, 1.0, edge);
  // Grain in cells of the full photo, so it looks the same on screen and saved.
  const float cell = max(1.0, length(full) / 1200.0);
  c = clamp(c + (hash(floor(at / cell)) - 0.5) * 0.16 * grain, 0.0, 1.0);
  return float4(premultiply > 0 ? c * px.a : c, px.a);
}
