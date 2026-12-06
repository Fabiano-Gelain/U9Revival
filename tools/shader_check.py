"""Compiles the HLSL entry points of src/glide2x/shaders.h with d3dcompiler_47 (as the DLL does at
runtime), so syntax/type errors show up without starting the game.

Usage: python tools/shader_check.py [entry[:profile[:DEFINE]] ...]
Without arguments every known entry is compiled (pixel shaders also with POST_MS / PER_SAMPLE where
the DLL uses them).
"""
import ctypes
import os
import re
import sys

SRC = os.path.join(os.path.dirname(__file__), '..', 'src', 'glide2x', 'shaders.h')
DEFAULT = ['vs_main:vs_5_0', 'vs_res:vs_5_0', 'vs_res_mirror:vs_5_0', 'vs_water:vs_5_0', 'vs_shadow:vs_5_0', 'ps_main', 'ps_main::PER_SAMPLE', 'ps_main::FX_MASK', 'ps_main::FX_MASK+FX_MS', 'ps_main::OVER_WATER', 'ps_main::OVER_WATER+FX_MS',
           'ps_backdrop', 'ps_post_fog', 'ps_post_fog::POST_MS', 'ps_ssao_depth', 'ps_hbao_depth', 'ps_hbao_depth::POST_MS', 'ps_xegtao_depth', 'ps_xegtao_depth::POST_MS', 'ps_xegtao_resolve', 'ps_xegtao_accum', 'ps_ssao_depth::POST_MS', 'ps_ssao',
           'ps_gtao', 'ps_contact', 'ps_ssao_blur', 'ps_godrays', 'ps_uw_shafts', 'ps_bloom_bright', 'ps_bloom_bright::POST_MS', 'ps_bloom_down', 'ps_bloom_down13', 'ps_bloom_up', 'ps_bloom_blur',
           'ps_bloom_blur::BLOOM_V', 'ps_gi_color', 'ps_gi', 'ps_gi_blur', 'ps_gib_prep', 'ps_gib_prep::POST_MS', 'ps_gib', 'ps_gib_blur', 'ps_gib_accum', 'ps_shore', 'ps_shore::POST_MS', 'ps_ssr', 'ps_ssr::POST_MS', 'ps_taa', 'ps_taa::POST_MS']


def shader_source():
    src = open(SRC, encoding='utf-8').read()
    body = src[src.index('kShaderSource[]'):src.index('kPresentSource[]')]
    return ''.join(re.findall(r'R"hlsl\((.*?)\)hlsl"', body, re.S))


def blob_text(blob):
    vt = ctypes.cast(blob, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])(blob)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])(blob)
    return ctypes.string_at(ptr, size).decode(errors='replace')


def main():
    code = shader_source().encode()
    d3d = ctypes.WinDLL('d3dcompiler_47.dll')

    class Macro(ctypes.Structure):
        _fields_ = [('name', ctypes.c_char_p), ('definition', ctypes.c_char_p)]

    failed = 0
    for spec in sys.argv[1:] or DEFAULT:
        entry, profile, define = (spec.split(':') + ['', ''])[:3]
        profile = profile or ('vs_5_0' if entry.startswith('vs_') else 'ps_5_0')
        names = [d for d in define.split('+') if d]  # 'A+B': several defines.
        macros = (Macro * (len(names) + 1))(*[Macro(d.encode(), b'1') for d in names], Macro(None, None))
        blob, err = ctypes.c_void_p(), ctypes.c_void_p()
        hr = d3d.D3DCompile(code, len(code), b'u9r', macros, None, entry.encode(), profile.encode(), 1 << 15, 0,
                            ctypes.byref(blob), ctypes.byref(err))
        msg = blob_text(err).strip() if err.value else ''
        ok = hr == 0
        failed += not ok
        print(f"{'OK  ' if ok else 'FAIL'} {entry} {profile} {define}".rstrip() + (f"\n{msg}" if msg and not ok else ''))
    if not sys.argv[1:]:
        failed += check_xegtao(d3d, Macro)
        failed += check_present(d3d, Macro)
        failed += check_water_sim(d3d, Macro)
        failed += check_piece_sizes()
    sys.exit(1 if failed else 0)


def check_present(d3d, Macro):
    # The present pass (kPresentSource, compiled by renderer.cpp): copy, SSAA resolve, sharpen, RenderScale upscale.
    src = open(SRC, encoding='utf-8').read()
    body = src[src.index('kPresentSource[]'):]
    code = re.search(r'R"hlsl\((.*?)\)hlsl"', body, re.S).group(1).encode()
    failed = 0
    for entry in ('vs_present', 'ps_present', 'ps_lfb', 'ps_downsample', 'ps_copy', 'ps_sharpen', 'ps_upscale', 'ps_lfb_pick'):
        profile = b'vs_5_0' if entry.startswith('vs_') else b'ps_5_0'
        blob, err = ctypes.c_void_p(), ctypes.c_void_p()
        hr = d3d.D3DCompile(code, len(code), b'present', None, None, entry.encode(), profile, 1 << 15, 0,
                            ctypes.byref(blob), ctypes.byref(err))
        msg = blob_text(err).strip() if err.value else ''
        failed += hr != 0
        print(f"{'OK  ' if hr == 0 else 'FAIL'} {entry} (present)" + (f"\n{msg}" if msg and hr else ''))
    return failed


def check_piece_sizes():
    # MSVC caps one string literal at 16380 bytes (C2026): each R"hlsl(...)" piece must stay below it.
    src = open(SRC, encoding='utf-8').read()
    big = [len(p) for p in re.findall(r'R"hlsl\((.*?)\)hlsl"', src, re.S) if len(p) > 16000]
    print(f"{'OK  ' if not big else 'FAIL'} raw string pieces <= 16000 chars" + (f": {big}" if big else ''))
    return 1 if big else 0


def check_xegtao(d3d, Macro):
    # XeGTAO's compute shaders (xegtao_source.h, compiled by xegtao.cpp) at High (3x3) and Ultra (9x3).
    src = open(os.path.join(os.path.dirname(SRC), 'xegtao_source.h'), encoding='utf-8').read()
    code = ''.join(re.findall(r'R"xg\((.*?)\)xg"', src, re.S)).encode()
    failed = 0
    for slices, steps in (('3', '3'), ('9', '3')):
        macros = (Macro * 3)(Macro(b'XG_SLICES', slices.encode()), Macro(b'XG_STEPS', steps.encode()), Macro(None, None))
        for entry in ('CSPrefilterDepths16x16', 'CSGTAOMain', 'CSDenoisePass', 'CSDenoiseLastPass'):
            blob, err = ctypes.c_void_p(), ctypes.c_void_p()
            hr = d3d.D3DCompile(code, len(code), b'xegtao', macros, None, entry.encode(), b'cs_5_0', 1 << 15, 0,
                                ctypes.byref(blob), ctypes.byref(err))
            msg = blob_text(err).strip() if err.value else ''
            failed += hr != 0
            print(f"{'OK  ' if hr == 0 else 'FAIL'} {entry} cs_5_0 XG_SLICES={slices}" + (f"\n{msg}" if msg and hr else ''))
    return failed


def check_water_sim(d3d, Macro):
    # The interaction sim's compute shaders (water_sim_source.h, compiled by water_sim.cpp).
    src = open(os.path.join(os.path.dirname(SRC), 'water_sim_source.h'), encoding='utf-8').read()
    code = ''.join(re.findall(r'R"hlsl\((.*?)\)hlsl"', src, re.S)).encode()
    failed = 0
    for entry, defs in (('cs_ws_source', []), ('cs_caustics', []), ('cs_ws_evolve', []), ('cs_ws_fft', [b'FFT_ROWS']), ('cs_ws_fft', []),
                        ('cs_ws_fft', [b'FFT_ROWS', b'FFT_INVERSE']), ('cs_ws_fft', [b'FFT_INVERSE'])):
        macros = (Macro * 3)(*[Macro(d, b'1') for d in defs], *[Macro(None, None)] * (3 - len(defs)))
        blob, err = ctypes.c_void_p(), ctypes.c_void_p()
        hr = d3d.D3DCompile(code, len(code), b'water_sim', macros, None, entry.encode(), b'cs_5_0', 1 << 15, 0,
                            ctypes.byref(blob), ctypes.byref(err))
        msg = blob_text(err).strip() if err.value else ''
        failed += hr != 0
        names = ' '.join(d.decode() for d in defs)
        print(f"{'OK  ' if hr == 0 else 'FAIL'} {entry} cs_5_0 {names}".rstrip() + (f"\n{msg}" if msg and hr else ''))
    return failed


if __name__ == '__main__':
    main()
