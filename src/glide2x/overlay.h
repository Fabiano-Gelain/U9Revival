#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

#include <vector>

namespace u9r::glide {

// Frame-time overlay drawn straight into the back buffer (screen pixels, not game pixels):
// a bar graph of recent frame intervals with 16.7/33.3 ms guides and an FPS / avg / max readout.
class Overlay {
 public:
  bool init(ID3D11Device* device);
  void add_frame(float ms);
  // stamp >= 0 also draws that number at the bottom left as text and as a 24-bit barcode
  // (tools/pops.py decodes it from video frames).
  // extra: a third text line under the frame stats (graphics preset), nullptr for none.
  void draw(ID3D11DeviceContext* ctx, UINT screen_w, UINT screen_h, bool graph, int64_t stamp,
            const char* extra = nullptr);

 private:
  struct Vertex {
    float x, y;
    float rgba[4];
  };
  void rect(float x, float y, float w, float h, const float rgba[4]);
  void text(float x, float y, float px, const char* s, const float rgba[4]);
  void graph();
  void stamp(uint32_t n);
  char extra_[48] = {};

  static constexpr int kSamples = 240;
  float samples_[kSamples] = {};
  int next_ = 0;
  int count_ = 0;

  std::vector<Vertex> verts_;
  UINT screen_w_ = 1, screen_h_ = 1;
  Microsoft::WRL::ComPtr<ID3D11Buffer> vb_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
  Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
};

}  // namespace u9r::glide
