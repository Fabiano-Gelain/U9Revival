#include "glide2x/journal_live.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <intrin.h>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/camera_patch.h"
#include "glide2x/renderer.h"

// Camera render 0x561d90 has two branches on camera +0x13c (set by the journal's frame render
// 0x561f40 after it captured the screen): the world (sky 0x5bb470, DrawObjects over the world list
// +0x11c, effects +0x10, 0x432810 x 8, flush of the sorted translucent lists via rasterizer +0x8c(0xf))
// or the journal (backdrop = UI layer 0, DrawObjects over the book list +0x128, UI layer 1). The
// journal is a modal gump ([0x1325a58]), so logic runs with dt 0 and the world list and the camera
// stay as they were; the lighting object [0x78a978] is the book's own while open (the world's is the
// static 0x8515f0). RE_NOTES "Journal pauses the world" / "Journal live world".
namespace u9r::journal_live {
namespace {

constexpr uintptr_t kJournalBranch = 0x561dc8;  // mov ecx, [0x83d268]: first instruction of the journal branch.
constexpr uintptr_t kLighting = 0x78a978;
constexpr uintptr_t kWorldLighting = 0x8515f0;
constexpr uintptr_t kSkyOn = 0x850220;
constexpr uintptr_t kSky = 0x13206d8;
constexpr uintptr_t kSkyDraw = 0x5bb470;
constexpr uintptr_t kEffectLayer = 0x432810;

using Thiscall0 = void(__fastcall*)(void* self, void* edx);
using Thiscall1 = void(__fastcall*)(void* self, void* edx, uintptr_t arg);

void* vfn(void* obj, int offset) { return (*static_cast<void***>(obj))[offset / 4]; }

// Camera UI layers (0x508ed0: cached gump surfaces drawn as sprites at 1/w 0.0407). Frame dump of an
// open journal (2026-11-29): layer 0 = HUD bars and backpack (alpha-tested, no depth write, so they
// went into the scene: water over them, blur from the ground behind them), then the 3D book, then
// layer 1 = the journal pages (one 638x478 sprite) and the cursor. Layer 0 goes to the blurred
// background UI layer; layer 1 stays sharp.
constexpr uintptr_t kLayerDraw = 0x508ed0;

using LayerFn = void(__fastcall*)(void* self, void* edx, void* cam, int layer);
// The belt is the exception: spell icons are dragged from the spellbook onto it (user 2026-12-02:
// a blurred belt gives no drop target), so its node stays sharp (layer_node).
bool g_journal_layer0 = false;
int g_belt_nodes = 0;
int g_since_open = 0;

void __fastcall layer_draw(void* self, void* edx, void* cam, int layer) {
  auto& r = glide::renderer();
  if (r.dump_active()) r.dump_note("journal UI layer %d", layer);
  g_journal_layer0 = layer == 0 && r.journal_live();
  r.set_ui_background(g_journal_layer0);
  reinterpret_cast<LayerFn>(kLayerDraw)(self, edx, cam, layer);
  g_journal_layer0 = false;
  r.set_ui_background(false);
  r.set_ui_sharp(false);
}

// World map (normal camera branch, layer calls 0x561e9f / 0x561ead): the node holding the map's own
// sprite stays sharp; every other layer 0 node (HUD bars, ankh, heart, still in the layer lists) goes
// to the blurred background layer, like the HUD behind a book. Layer 1 (cursor) stays sharp. The
// node loop of 0x508ed0 is marked at 0x508f6a (ebx = node). Nodes are 0x51c-byte list entries made
// by 0x508d50 holding the sprite at +8; the gump's sprite is its cache (+0x50) field +0x10, i.e.
// *(modal + 0x60) (map frame dump 2026-11-30: the map tiles came from the last node, not from a
// node equal to that sprite).
bool g_map_layer0 = false;

void __fastcall world_layer_draw(void* self, void* edx, void* cam, int layer) {
  auto& r = glide::renderer();
  g_map_layer0 = layer == 0 && glide::map_open();
  if (r.dump_active()) r.dump_note("world UI layer %d (map %d)", layer, glide::map_open() ? 1 : 0);
  reinterpret_cast<LayerFn>(kLayerDraw)(self, edx, cam, layer);
  g_map_layer0 = false;
  r.set_ui_background(false);
}

void __cdecl layer_node(const uint8_t* node) {
  if (g_journal_layer0) {
    const auto* belt = static_cast<const uint8_t*>(camera::belt_gump());
    const void* belt_sprite = belt ? *reinterpret_cast<void* const*>(belt + 0x60) : nullptr;
    const bool is_belt = belt_sprite && *reinterpret_cast<void* const*>(node + 8) == belt_sprite;
    g_belt_nodes += is_belt;
    // Layer 0 sprites have no depth write, so without set_ui_sharp the belt would fall back into the
    // scene and still be blurred (user 2026-12-02: no change with set_ui_background(false) alone).
    glide::renderer().set_ui_background(!is_belt);
    glide::renderer().set_ui_sharp(is_belt);
    return;
  }
  if (!g_map_layer0) return;
  const auto* modal = *reinterpret_cast<const uint8_t* const*>(uintptr_t(0x1325a58));
  const void* map_node = modal ? *reinterpret_cast<void* const*>(modal + 0x60) : nullptr;
  auto& r = glide::renderer();
  if (r.dump_active()) {
    const auto* c = modal ? reinterpret_cast<const uint32_t*>(modal + 0x50) : nullptr;
    r.dump_note("layer 0 node %p sprite %p flags %x (modal %p +0x50: %x %x %x %x, +0x60 %p)", node,
                *reinterpret_cast<void* const*>(node + 8), *reinterpret_cast<const uint32_t*>(node + 0x510), modal,
                c ? c[0] : 0, c ? c[1] : 0, c ? c[2] : 0, c ? c[3] : 0, map_node);
  }
  r.set_ui_background(*reinterpret_cast<void* const*>(node + 8) != map_node);
}

__declspec(naked) void node_stub() {
  __asm {
    pushad
    push ebx  // sprite node
    call layer_node
    add esp, 4
    popad
    mov eax, dword ptr [ebx + 0x510]
    ret
  }
}

// Cursor / mouse-look mode ([[0x850228]+0xc8]+8: 1 = cursor; set by 0x51c0e0 thiscall(value) ret 4):
// every change is logged with its callers, to find what leaves cursor mode after a book closes from it
// (RE_NOTES "Camera after closing a book").
using SetModeFn = int(__fastcall*)(void* self, void* edx, int value);
SetModeFn orig_set_mode;
int __fastcall set_mode(void* self, void* edx, int value) {
  const auto* game = *reinterpret_cast<const uint8_t* const*>(uintptr_t(0x850228));
  const bool input_mode = game && self == *reinterpret_cast<void* const*>(game + 0xc8);
  const int old = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(self) + 8);
  if (input_mode && old != value) {
    uintptr_t chain[4] = {};
    auto* sp = static_cast<const uintptr_t*>(_AddressOfReturnAddress());
    for (int i = 0, n = 0; i < 200 && n < 4; ++i)
      if (sp[i] > 0x401000 && sp[i] < 0x730000) chain[n++] = sp[i];
    U9R_LOG("input mode: %d -> %d at frame %u (modal gump %p) from %x %x %x %x", old, value,
            glide::renderer().frame_index(), *reinterpret_cast<void* const*>(uintptr_t(0x1325a58)), chain[0], chain[1],
            chain[2], chain[3]);
  }
  return orig_set_mode(self, edx, value);
}

uint32_t g_last_frame = 0;
uint64_t g_frames = 0, g_skipped = 0;

void __cdecl journal_world(uint8_t* cam) {
  auto& r = glide::renderer();
  const uint32_t frame = r.frame_index();
  const bool opened = frame != g_last_frame + 1;
  g_last_frame = frame;
  void* rast = *reinterpret_cast<void**>(cam + 4);
  const auto world_list = *reinterpret_cast<const uint8_t* const*>(cam + 0x11c);
  if (opened) {
    int n = 0;
    for (const uint8_t* o = world_list; o && n < 100000; o = *reinterpret_cast<const uint8_t* const*>(o + 4)) ++n;
    const float* pos = reinterpret_cast<const float*>(cam + 0xc4);
    U9R_LOG("journal live: opened, world list %d objects, camera (%.0f %.0f %.0f), live %d (%llu frames, %llu "
            "skipped so far)",
            n, pos[0], pos[1], pos[2], r.journal_world_begin() ? 1 : 0, g_frames, g_skipped);
    g_belt_nodes = 0;
    g_since_open = 0;
  }
  if (!rast || !world_list || !r.journal_world_begin()) {
    ++g_skipped;
    return;
  }
  ++g_frames;
  if (++g_since_open == 30) {
    const auto* belt = static_cast<const uint8_t*>(camera::belt_gump());
    U9R_LOG("journal live: belt %p sprite %p, sharp belt nodes in 30 frames %d", belt,
            belt ? *reinterpret_cast<void* const*>(belt + 0x60) : nullptr, g_belt_nodes);
  }
  if (r.dump_active()) r.dump_note("journal live: world begin");
  const uint8_t mode = cam[0x13c];
  void* const book_lighting = *reinterpret_cast<void**>(kLighting);
  cam[0x13c] = 0;
  *reinterpret_cast<uintptr_t*>(kLighting) = kWorldLighting;
  if (*reinterpret_cast<const int*>(kSkyOn)) reinterpret_cast<Thiscall0>(kSkyDraw)(reinterpret_cast<void*>(kSky), nullptr);
  reinterpret_cast<Thiscall0>(vfn(cam, 0xc))(cam, nullptr);   // DrawObjects (world list now)
  reinterpret_cast<Thiscall0>(vfn(cam, 0x10))(cam, nullptr);  // effects list +0x134
  auto* layers = *reinterpret_cast<uint8_t**>(cam + 0x100);
  for (int off = 0; layers && off < 0x9a0; off += 0x134)
    reinterpret_cast<Thiscall1>(kEffectLayer)(layers + off, nullptr, reinterpret_cast<uintptr_t>(rast));
  reinterpret_cast<Thiscall1>(vfn(rast, 0x8c))(rast, nullptr, 0xf);  // flush the sorted translucent lists
  *reinterpret_cast<void**>(kLighting) = book_lighting;
  cam[0x13c] = mode;
  r.journal_world_end();
  if (r.dump_active()) r.dump_note("journal live: world end (depth copied and cleared, NO_FX on)");
}

__declspec(naked) void branch_stub() {
  __asm {
    pushad
    push esi  // camera
    call journal_world
    add esp, 4
    popad
    mov ecx, dword ptr ds:[0x83d268]
    ret
  }
}

}  // namespace

void install() {
  static const uint8_t k_orig[] = {0x8b, 0x0d, 0x68, 0xd2, 0x83, 0x00};
  uint8_t call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&branch_stub) - (kJournalBranch + 5));
  std::memcpy(call + 1, &rel, 4);
  if (!hook::patch(kJournalBranch, k_orig, call, "journal branch of the camera render (0x561dc8, journal live)")) return;
  const auto call_to = [](uintptr_t at, const void* fn, const uint8_t (&orig)[5], const char* name) {
    uint8_t c[5] = {0xe8};
    const int32_t r = int32_t(reinterpret_cast<uintptr_t>(fn) - (at + 5));
    std::memcpy(c + 1, &r, 4);
    return hook::patch(at, orig, c, name);
  };
  static const uint8_t k_layer0[] = {0xe8, 0xcd, 0x70, 0xfa, 0xff}, k_layer1[] = {0xe8, 0x75, 0x70, 0xfa, 0xff};
  call_to(0x561dfe, reinterpret_cast<const void*>(&layer_draw), k_layer0, "journal UI layer 0 (0x561dfe, journal live)");
  call_to(0x561e56, reinterpret_cast<const void*>(&layer_draw), k_layer1, "journal UI layer 1 (0x561e56, journal live)");
  static const uint8_t k_wlayer0[] = {0xe8, 0x2c, 0x70, 0xfa, 0xff}, k_wlayer1[] = {0xe8, 0x1e, 0x70, 0xfa, 0xff};
  if (call_to(0x561e9f, reinterpret_cast<const void*>(&world_layer_draw), k_wlayer0, "world UI layer 0 (0x561e9f, map blur)") &&
      call_to(0x561ead, reinterpret_cast<const void*>(&world_layer_draw), k_wlayer1, "world UI layer 1 (0x561ead, map blur)")) {
    static const uint8_t k_node[] = {0x8b, 0x83, 0x10, 0x05, 0x00, 0x00};
    uint8_t c[6] = {0xe8, 0, 0, 0, 0, 0x90};
    const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&node_stub) - (0x508f6a + 5));
    std::memcpy(c + 1, &rel, 4);
    hook::patch(0x508f6a, k_node, c, "UI layer sprite node (0x508f6a, map blur)");
  }
  static const uint8_t k_set_mode[] = {0x8b, 0x54, 0x24, 0x04, 0x8b, 0x41, 0x08};
  hook::install(0x51c0e0, k_set_mode, &set_mode, &orig_set_mode, "input mode setter (0x51c0e0, mode log)");
  U9R_LOG("journal live: hook on, JournalLive %d (blur %.1f px at 1080p, dim %.2f)", config().journal_live ? 1 : 0,
            config().journal_blur, config().journal_dim);
}

}  // namespace u9r::journal_live
