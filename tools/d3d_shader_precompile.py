#!/usr/bin/env python3
"""Maintainer-only compilation of the native built-in shader model matrix."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DRIVERS = ROOT / 'gfx/drivers'
MODERN = ['opaque', 'mesh', 'music_mesh', 'sprite', 'views', 'hdr', 'mipmapgen',
          'planar11', 'planar11_array', 'planar12', 'nv12', 'ribbon', 'ribbon_simple',
          'simple_snow', 'snow', 'bokeh', 'snowflake', 'bloom_vs', 'bloom_ps']
EFFECTS = {'ribbon', 'ribbon_simple', 'simple_snow', 'snow', 'bokeh', 'snowflake', 'bloom', 'bloom_vs', 'bloom_ps'}
LEGACY = ['opaque', 'mesh', 'sprite', 'views', 'hdr', 'mipmapgen', 'planar',
          'ribbon', 'ribbon_simple', 'simple_snow', 'snow', 'bokeh', 'snowflake', 'bloom']
# d3d9_hlsl's own programs, and the entries of those that are not a
# main_vertex and a main_fragment. Each is its shader model 3 source
# again at shader model 2, but for the four with a d3d9_*_sm2.hlsl,
# whose pixel shaders are past its 64 instructions; the views' are
# shader model 2 alone, and text's plastic takes derivatives.
D3D9 = {'d3d9_stock': None, 'd3d9_plastic': ['main'], 'd3d9_font_plastic': ['main'],
        'd3d9_views_ps_rect': ['main_fragment'], 'd3d9_views_ps_blend': ['main_fragment'],
        'd3d9_views_ps_layer': ['main_fragment'], 'd3d9_bloom': ['main_fragment'],
        'd3d9_ribbon': None, 'd3d9_ribbon_simple': None, 'd3d9_simple_snow': None,
        'd3d9_snow': None, 'd3d9_bokeh': None, 'd3d9_snowflake': None}
D3D9_MODELS = {'d3d9_font_plastic': (3,), 'd3d9_views_ps_rect': (2,),
               'd3d9_views_ps_blend': (2,), 'd3d9_views_ps_layer': (2,)}
EFFECTS |= {'d3d9_bloom', 'd3d9_ribbon', 'd3d9_ribbon_simple', 'd3d9_simple_snow',
            'd3d9_snow', 'd3d9_bokeh', 'd3d9_snowflake'}

def fingerprint(data):
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return '%016x' % value

def stage(entry):
    return 'vs' if entry.startswith('VS') or entry == 'main_vertex' else 'gs' if entry.startswith('GS') else 'cs' if entry in ('CSMain', 'main') else 'ps'

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--sources', type=Path, required=True, help='Native executable built from d3d_shader_sources.c')
    p.add_argument('--fxc', required=True)
    p.add_argument('--dxc', required=True)
    p.add_argument('--runner', help='What runs the compilers where they are not native, as wine')
    p.add_argument('--xbox360-only', action='store_true', help="Only the Xbox 360's set; every other program stays as committed")
    p.add_argument('--fxc360', help="The Xbox 360 SDK's fxc: builds the console's set again. Without it that set is kept as it is")
    p.add_argument('--runner360', help='What runs --fxc360, a 32-bit program, where --runner cannot')
    p.add_argument('--xenos-shader', help="parallel-xbox360's tools/xenos_shader, built: makes a console shader out of the PC's where its source changed and there is no --fxc360")
    a = p.parse_args()
    # Under a runner the compilers take a path that starts with a slash for an option
    native = (lambda path: 'Z:' + str(path).replace('/', '\\')) if a.runner else str
    inputs = {}
    for path in [ROOT/'tools/d3d_shader_sources.c', ROOT/'gfx/common/xmb_plastic.h', ROOT/'gfx/drivers/xmb_plastic.h', ROOT/'gfx/common/music_visualizer_shader.h', ROOT/'gfx/drivers/music_visualizer_shader.h', ROOT/'gfx/common/menu_ribbon_shader.h', ROOT/'gfx/drivers/menu_ribbon_shader.h', ROOT/'gfx/drivers_shader/video_hdr.inc'] + [p for directory in DRIVERS.glob('d3d_sm*_shaders') for p in directory.rglob('*') if p.suffix in ('.h','.hlsl')]:
        inputs[path.relative_to(ROOT).as_posix()] = hashlib.sha256(path.read_bytes().replace(b'\r\n',b'\n')).hexdigest()
    compilers = {name: hashlib.sha256(Path(path).read_bytes()).hexdigest()
                 for name, path in [('fxc', a.fxc), ('dxc', a.dxc)]}
    sources = {name: subprocess.check_output([str(a.sources.resolve()), name]).replace(b'\r\n', b'\n') for name in MODERN + list(D3D9)}
    for model in (2,3,4,5,6):
        directory = DRIVERS / ('d3d_sm%d_shaders' % model)
        if a.xbox360_only and model != 3: continue
        records = [r for r in json.loads((directory/'manifest.json').read_text())['shaders'] if not r.get('xbox360')] if a.xbox360_only else []
        programs = [] if a.xbox360_only else LEGACY + [n for n in D3D9 if model in D3D9_MODELS.get(n, (2, 3))] if model < 4 else MODERN + (['planar', 'mipmapgen_pixel', 'mask_array'] if model==4 else [])
        with tempfile.TemporaryDirectory(prefix='d3d-native-shaders-') as temporary:
            temp = Path(temporary)
            for name in programs:
                d3d9 = name in D3D9
                d3d9_raw = directory / 'effects' / ('%s_sm%d.hlsl' % (name, model))
                raw = (model < 4 and not d3d9) or name in ('planar', 'mipmapgen_pixel', 'mask_array')
                if model==4 and name in ('mipmapgen','planar11','planar11_array','planar12','nv12'): continue
                if d3d9 and d3d9_raw.is_file():
                    raw = True
                    source = d3d9_raw
                    data = source.read_bytes().replace(b'\r\n',b'\n')
                    entries = ['main_vertex', 'main_fragment']
                elif d3d9:
                    data = sources[name]
                    source = temp / (name+'.hlsl')
                    source.write_bytes(data)
                    entries = D3D9[name] or ['main_vertex', 'main_fragment']
                elif raw:
                    key = 'mipmapgen' if name=='mipmapgen_pixel' else name
                    source = directory / ('effects' if name in EFFECTS else '') / ('%s_sm%d.hlsl' % (key,model))
                    data = source.read_bytes().replace(b'\r\n',b'\n')
                    entries = ['VSMain','PSMain']
                    if name=='sprite':entries+=['PSMainA8']
                    if name=='mask_array':entries=['PSMain']
                else:
                    data = sources[name]
                    source = temp / (name+'.hlsl')
                    # DXC requires the explicit native sampler type.
                    source.write_bytes((b'#define sampler SamplerState\n' if model==6 else b'') + data)
                    entries = sorted(set(re.findall(rb'\b((?:VS|PS|GS|CS)Main\w*)\s*\(',data)))
                    entries = [entry.decode() for entry in entries]
                    if name in ('planar11','planar11_array','planar12','nv12'):entries=['main']
                if name=='views':entries=['VSMain','PSRect','PSLayer','PSAnaglyph','PSInterlaced']+(['PSCompose'] if model>=4 else [])
                for entry in entries:
                    profile = ('ps' if d3d9 and entry == 'main' else stage(entry))+'_%d_0'%model
                    suffix = '.dxil' if model==6 else '.dxbc' if model>=4 else '.cso'
                    target = directory / ('effects' if name in EFFECTS else '') / 'precompiled' / (name+'.'+entry+suffix)
                    target.parent.mkdir(parents=True,exist_ok=True)
                    command = ([a.dxc,'-T',profile,'-E',entry,'-HV','2016','-O3','-Qstrip_reflect','-Qstrip_debug','-Fo',native(target),native(source)] if model==6 else
                               [a.fxc,'/nologo','/T',profile,'/E',entry,'/O3'] + (['/Qstrip_reflect','/Qstrip_debug'] if model >= 4 else []) + ['/Fo',native(target),native(source)])
                    result = subprocess.run(([a.runner] if a.runner else []) + command,capture_output=True,text=True)
                    if result.returncode:
                        raise SystemExit('%s %s %s\n%s%s'%(model,name,entry,result.stdout,result.stderr))
                    blob=target.read_bytes()
                    records.append({'program':name,'entry':entry,'profile':profile,
                        'file':target.relative_to(directory).as_posix(),'bytes':len(blob),
                        'sha256':hashlib.sha256(blob).hexdigest(), 'source_fingerprint':fingerprint(data),
                        'source_bytes':len(data),'source_sha256':hashlib.sha256(data).hexdigest(), 'raster_fallback':raw})
                    if d3d9: records[-1]['d3d9'] = True
            # The Xbox 360's set: every d3d9_hlsl program once, as the console's own compiler builds it
            made = dict(compilers)
            before = json.loads((directory/'manifest.json').read_text()) if model == 3 and (directory/'manifest.json').is_file() else {'shaders': [], 'compilers': {}}
            if before['compilers'].get('fxc360'): made['fxc360'] = before['compilers']['fxc360']
            if a.fxc360 and model == 3: made['fxc360'] = hashlib.sha256(Path(a.fxc360).read_bytes()).hexdigest()
            for name in (D3D9 if model == 3 else ()):
                data = sources[name]
                for entry in D3D9[name] or ['main_vertex', 'main_fragment']:
                    vertex = entry == 'main_vertex'
                    target = directory / 'xbox360' / (name+'.'+entry+('.xvu' if vertex else '.xpu'))
                    target.parent.mkdir(parents=True,exist_ok=True)
                    prior = [r for r in before['shaders'] if r.get('xbox360') and r['program'] == name and r['entry'] == entry]
                    by = prior[0]['made_by'] if prior else None
                    if a.fxc360:
                        source = temp / (name+'.x360.hlsl')
                        source.write_bytes(data)
                        runner = a.runner360 or a.runner
                        result = subprocess.run(([runner] if runner else []) + [a.fxc360,'/nologo','/T',('vs' if vertex else 'ps')+'_3_0','/E',entry,'/Fo',native(target),native(source)],capture_output=True,text=True)
                        if result.returncode: raise SystemExit('Xbox 360 %s %s\n%s%s'%(name,entry,result.stdout,result.stderr))
                        by = 'fxc360'
                    elif prior and prior[0]['source_sha256'] == hashlib.sha256(data).hexdigest() and target.is_file():
                        pass
                    elif a.xenos_shader:
                        pc = [directory/r['file'] for r in records if r['program'] == name and r['entry'] == entry] or [DRIVERS/'d3d_sm2_shaders'/'precompiled'/(name+'.'+entry+'.cso')]
                        result = subprocess.run([a.xenos_shader, str(pc[0]), str(target)],capture_output=True,text=True)
                        if result.returncode: raise SystemExit('Xbox 360 %s %s\n%s%s'%(name,entry,result.stdout,result.stderr))
                        by = 'xenos_shader'
                    else:
                        raise SystemExit("%s has changed and the Xbox 360's %s of it has not: pass --fxc360, or --xenos-shader"%(name,entry))
                    blob=target.read_bytes()
                    records.append({'program':name,'entry':entry,'profile':'xvs_3_0' if vertex else 'xps_3_0',
                        'file':target.relative_to(directory).as_posix(),'bytes':len(blob),
                        'sha256':hashlib.sha256(blob).hexdigest(), 'source_fingerprint':fingerprint(data),
                        'source_bytes':len(data),'source_sha256':hashlib.sha256(data).hexdigest(), 'raster_fallback':False,
                        'd3d9':True,'xbox360':True,'made_by':by})
            # The inputs in the order the manifest has them, new ones after: a directory lists differently on each system
            manifest = directory/'manifest.json'
            known = json.loads(manifest.read_text())['inputs'] if manifest.is_file() else {}
            ordered = {name: inputs[name] for name in known if name in inputs}
            ordered.update({name: inputs[name] for name in sorted(inputs) if name not in ordered})
            manifest.write_text(json.dumps({'version':1,'model':model,'compilers':made,'optimization':'O3; strip reflection/debug for SM4+; DXC HV2016','inputs':ordered,'shaders':records},indent=2)+'\n',encoding='utf-8')
        print('SM%d: %d native shader stages compiled'%(model,len(records)),flush=True)

if __name__=='__main__': main()
