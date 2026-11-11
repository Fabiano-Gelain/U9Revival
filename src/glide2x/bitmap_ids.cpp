#include "glide2x/bitmap_ids.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/log.h"

namespace u9r::bitmap_ids {
namespace {

// The bitmap manager (0x6bf74-byte objects allocated at 0x4961e3/0x49621e/0x496262, [0x84f7f4] the
// 16-bit one) keeps 1024 "in-memory" texture ids 8000..9023 for bitmaps built at run time; the map
// builds one per terrain cell (0x573800 → 0x41de40), so more than ~1000 loaded cells run out and the
// game draws its magenta "default" bitmap (docs/RE_NOTES.md "Geometry pop-in"). Layout: headers
// +0x36c + 0x30*id (all ids), deferred free list +0x69f6c (count +0x6af6c), pointer table +0x6af70
// (by index; +0x63270 + 4*id by id; last entry a -1 sentinel), allocator index +0x6bf70. Every
// reference (51 instructions, all in 0x41d1a1..0x41dfe7 plus the 3 allocation sizes) is rewritten
// for 4096 ids (8000..12095): the headers grow in place and the tables move past them.
struct Site {
  uint32_t addr;
  const char* bytes;  // Original instruction.
  int offset;         // Of the 32-bit value inside it.
  uint32_t from, to;
};

const Site kSites[] = {
    {0x0041d1a1, "8dbe70af0600", 2, 0x6af70, 0x91f70},  // lea edi, [esi + 0x6af70]
    {0x0041d1a7, "b9ff030000", 1, 0x3ff, 0xfff},  // mov ecx, 0x3ff
    {0x0041d1b8, "c7866cbf0600ffffffff", 2, 0x6bf6c, 0x95f6c},  // mov dword ptr [esi + 0x6bf6c], 0xffffffff
    {0x0041d1c2, "899e70bf0600", 2, 0x6bf70, 0x95f70},  // mov dword ptr [esi + 0x6bf70], ebx
    {0x0041d1ce, "899e6caf0600", 2, 0x6af6c, 0x91f6c},  // mov dword ptr [esi + 0x6af6c], ebx
    {0x0041d207, "b900a70100", 1, 0x1a700, 0x23700},  // mov ecx, 0x1a700
    {0x0041d303, "b900a70100", 1, 0x1a700, 0x23700},  // mov ecx, 0x1a700
    {0x0041d37b, "81fd40230000", 2, 0x2340, 0x2f40},  // cmp ebp, 0x2340
    {0x0041d383, "8bb4ae70320600", 3, 0x63270, 0x8a270},  // mov esi, dword ptr [esi + ebp*4 + 0x63270]
    {0x0041d684, "81ff40230000", 2, 0x2340, 0x2f40},  // cmp edi, 0x2340
    {0x0041d68c, "8bbcbe70320600", 3, 0x63270, 0x8a270},  // mov edi, dword ptr [esi + edi*4 + 0x63270]
    {0x0041d804, "81ff40230000", 2, 0x2340, 0x2f40},  // cmp edi, 0x2340
    {0x0041d80c, "8bb4be70320600", 3, 0x63270, 0x8a270},  // mov esi, dword ptr [esi + edi*4 + 0x63270]
    {0x0041d943, "3d40230000", 1, 0x2340, 0x2f40},  // cmp eax, 0x2340
    {0x0041d94e, "8bac8170320600", 3, 0x63270, 0x8a270},  // mov ebp, dword ptr [ecx + eax*4 + 0x63270]
    {0x0041d9f9, "81fe40230000", 2, 0x2340, 0x2f40},  // cmp esi, 0x2340
    {0x0041da05, "8bacb370af0600", 3, 0x6af70, 0x91f70},  // mov ebp, dword ptr [ebx + esi*4 + 0x6af70]
    {0x0041dc4b, "3d40230000", 1, 0x2340, 0x2f40},  // cmp eax, 0x2340
    {0x0041dc52, "8b848170320600", 3, 0x63270, 0x8a270},  // mov eax, dword ptr [ecx + eax*4 + 0x63270]
    {0x0041dce4, "3d40230000", 1, 0x2340, 0x2f40},  // cmp eax, 0x2340
    {0x0041dd33, "81ff40230000", 2, 0x2340, 0x2f40},  // cmp edi, 0x2340
    {0x0041dd3b, "8bbcbe70320600", 3, 0x63270, 0x8a270},  // mov edi, dword ptr [esi + edi*4 + 0x63270]
    {0x0041de13, "b9ff030000", 1, 0x3ff, 0xfff},  // mov ecx, 0x3ff
    {0x0041de1a, "8dba70af0600", 2, 0x6af70, 0x91f70},  // lea edi, [edx + 0x6af70]
    {0x0041de22, "c7826cbf0600ffffffff", 2, 0x6bf6c, 0x95f6c},  // mov dword ptr [edx + 0x6bf6c], 0xffffffff
    {0x0041de2c, "898270bf0600", 2, 0x6bf70, 0x95f70},  // mov dword ptr [edx + 0x6bf70], eax
    {0x0041de45, "899170bf0600", 2, 0x6bf70, 0x95f70},  // mov dword ptr [ecx + 0x6bf70], edx
    {0x0041de4b, "8b8170af0600", 2, 0x6af70, 0x91f70},  // mov eax, dword ptr [ecx + 0x6af70]
    {0x0041de59, "8b8170bf0600", 2, 0x6bf70, 0x95f70},  // mov eax, dword ptr [ecx + 0x6bf70]
    {0x0041de63, "898170bf0600", 2, 0x6bf70, 0x95f70},  // mov dword ptr [ecx + 0x6bf70], eax
    {0x0041de6b, "39948170af0600", 3, 0x6af70, 0x91f70},  // cmp dword ptr [ecx + eax*4 + 0x6af70], edx
    {0x0041de85, "8b8970bf0600", 2, 0x6bf70, 0x95f70},  // mov ecx, dword ptr [ecx + 0x6bf70]
    {0x0041decb, "3d40230000", 1, 0x2340, 0x2f40},  // cmp eax, 0x2340
    {0x0041ded2, "c7848170320600ffffffff", 3, 0x63270, 0x8a270},  // mov dword ptr [ecx + eax*4 + 0x63270], 0xffffffff
    {0x0041dedd, "8b916caf0600", 2, 0x6af6c, 0x91f6c},  // mov edx, dword ptr [ecx + 0x6af6c]
    {0x0041dee3, "8984916c9f0600", 3, 0x69f6c, 0x8df6c},  // mov dword ptr [ecx + edx*4 + 0x69f6c], eax
    {0x0041deea, "8b816caf0600", 2, 0x6af6c, 0x91f6c},  // mov eax, dword ptr [ecx + 0x6af6c]
    {0x0041def1, "89816caf0600", 2, 0x6af6c, 0x91f6c},  // mov dword ptr [ecx + 0x6af6c], eax
    {0x0041df0c, "81fa40230000", 2, 0x2340, 0x2f40},  // cmp edx, 0x2340
    {0x0041df1c, "89849170320600", 3, 0x63270, 0x8a270},  // mov dword ptr [ecx + edx*4 + 0x63270], eax
    {0x0041df50, "8b816caf0600", 2, 0x6af6c, 0x91f6c},  // mov eax, dword ptr [ecx + 0x6af6c]
    {0x0041df5e, "8d816c9f0600", 2, 0x69f6c, 0x8df6c},  // lea eax, [ecx + 0x69f6c]
    {0x0041df66, "8b816caf0600", 2, 0x6af6c, 0x91f6c},  // mov eax, dword ptr [ecx + 0x6af6c]
    {0x0041df96, "8b826caf0600", 2, 0x6af6c, 0x91f6c},  // mov eax, dword ptr [edx + 0x6af6c]
    {0x0041dfa4, "8db26c9f0600", 2, 0x69f6c, 0x8df6c},  // lea esi, [edx + 0x69f6c]
    {0x0041dfb4, "89ac8270320600", 3, 0x63270, 0x8a270},  // mov dword ptr [edx + eax*4 + 0x63270], ebp
    {0x0041dfdb, "8b826caf0600", 2, 0x6af6c, 0x91f6c},  // mov eax, dword ptr [edx + 0x6af6c]
    {0x0041dfe7, "89aa6caf0600", 2, 0x6af6c, 0x91f6c},  // mov dword ptr [edx + 0x6af6c], ebp
    {0x004961e3, "6874bf0600", 1, 0x6bf74, 0x95f74},  // push 0x6bf74
    {0x0049621e, "6874bf0600", 1, 0x6bf74, 0x95f74},  // push 0x6bf74
    {0x00496262, "6874bf0600", 1, 0x6bf74, 0x95f74},  // push 0x6bf74
};

// Terrain cell textures (0x574a81 → 0x543b70 incs, destructor 0x543aa0 decs and frees the bitmap at
// 0) keep a static per-id byte reference count [0xae5508 + id], i.e. 1024 bytes at 0xae7448 for ids
// 8000..9023 (cleared by 0x543b50, called from 0x49d9b8). The text dictionary's CRC32 table 0xae7848
// and its pointers 0xae7c48..0xae7c54 follow it, so ids past 9023 broke every dialog lookup (voices
// lost). The array moves into g_refs; `adjust` is the id bias each displacement has.
uint8_t g_refs[8000 + 4096];
struct RefSite {
  uint32_t addr;
  const char* bytes;
  int offset;
  uint32_t adjust;  // Value written = &g_refs + adjust.
};
const RefSite kRefSites[] = {
    {0x00543ac8, "8a880855ae00", 2, 0},     // mov cl, byte ptr [eax + 0xae5508]
    {0x00543ad0, "88880855ae00", 2, 0},     // mov byte ptr [eax + 0xae5508], cl
    {0x00543b8b, "8a880855ae00", 2, 0},     // mov cl, byte ptr [eax + 0xae5508]
    {0x00543b98, "88884874ae00", 2, 8000},  // mov byte ptr [eax + 0xae7448], cl (eax = id - 8000)
    {0x00543b58, "bf4874ae00", 1, 8000},    // mov edi, 0xae7448
};
const uint8_t kRefClearOld[] = {0xb9, 0x00, 0x01, 0x00, 0x00};  // 0x543b51 mov ecx, 0x100 (dwords)
const uint8_t kRefClearNew[] = {0xb9, 0x00, 0x04, 0x00, 0x00};

bool g_active = false;

int parse(const char* hex, uint8_t* out) {
  int n = 0;
  for (; hex[0] && hex[1]; hex += 2) {
    auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
    out[n++] = uint8_t(nib(hex[0]) << 4 | nib(hex[1]));
  }
  return n;
}

}  // namespace

void install() {
  // The managers live in [0x84f7f4]/[0x84f7f8]/[0x84f7fc] (0x495c40); patching after one exists
  // would make the code read past an old-size object.
  static const uintptr_t kManagers[] = {0x84f7f4, 0x84f7f8, 0x84f7fc};
  for (uintptr_t g : kManagers) {
    if (*reinterpret_cast<void* const*>(g)) {
      U9R_LOG("bitmap ids: managers already allocated, in-memory texture ids stay at 1024");
      return;
    }
  }
  uint8_t code[16];
  for (const Site& s : kSites) {
    const int n = parse(s.bytes, code);
    if (std::memcmp(reinterpret_cast<const void*>(uintptr_t(s.addr)), code, n) != 0) {
      U9R_LOG("bitmap ids: unexpected code at %08x, in-memory texture ids stay at 1024", s.addr);
      return;
    }
  }
  for (const RefSite& s : kRefSites) {
    const int n = parse(s.bytes, code);
    if (std::memcmp(reinterpret_cast<const void*>(uintptr_t(s.addr)), code, n) != 0) {
      U9R_LOG("bitmap ids: unexpected code at %08x, in-memory texture ids stay at 1024", s.addr);
      return;
    }
  }
  if (std::memcmp(reinterpret_cast<const void*>(uintptr_t(0x543b51)), kRefClearOld, sizeof kRefClearOld) != 0) {
    U9R_LOG("bitmap ids: unexpected code at 00543b51, in-memory texture ids stay at 1024");
    return;
  }
  for (const Site& s : kSites) hook::write(s.addr + s.offset, &s.to, 4);
  for (const RefSite& s : kRefSites) {
    const uint32_t v = uint32_t(reinterpret_cast<uintptr_t>(g_refs)) + s.adjust;
    hook::write(s.addr + s.offset, &v, 4);
  }
  hook::write(0x543b51, kRefClearNew, sizeof kRefClearNew);
  g_active = true;
  U9R_LOG("bitmap ids: %d in-memory texture ids (%zu sites patched)", capacity(), sizeof(kSites) / sizeof(kSites[0]));
}

int capacity() { return g_active ? 4096 : 1024; }
uint32_t pointer_table() { return g_active ? 0x91f70 : 0x6af70; }

}  // namespace u9r::bitmap_ids
