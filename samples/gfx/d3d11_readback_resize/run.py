#!/usr/bin/env python3
from pathlib import Path
import argparse,os,shlex,subprocess,tempfile
here=Path(__file__).resolve().parent
root=here.parents[2]
p=argparse.ArgumentParser()
p.add_argument("--source",type=Path,default=root/"gfx/drivers/d3d11.c")
p.add_argument("--kind",choices=("all","sdr","hdr","pq"),default="all")
a=p.parse_args()
def function(text,name):
 start=text.index(name);brace=text.index('{',start);depth=1;end=brace+1
 while depth:
  depth+=(text[end]=='{')-(text[end]=='}');end+=1
 return text[start:end]
with tempfile.TemporaryDirectory(prefix='d3d11-readback-') as tmp:
 tmp=Path(tmp)
 source=a.source.read_text()
 common=(root/'gfx/common/dxgi_common.c').read_text()
 body='\n'.join(function(source,'static bool '+name+'(') for name in
     ('d3d11_record_fetch','d3d11_read_viewport','d3d11_gfx_read_viewport',
      'd3d11_gfx_read_viewport_bgrx','d3d11_record_read'))
 pixels=function(common,'bool dxgi_readback_pixels(')
 clamp=function((root/'gfx/common/dxgi_common.h').read_text(),'static INLINE void dxgi_readback_clamp_window(')
 (tmp/'readback.inc').write_text(clamp+'\n'+pixels+'\n'+body)
 hdr=function(a.source.read_text(),'static bool d3d11_gfx_read_viewport_hdr(')
 prefix=hdr[hdr.index('   if (!d3d11)'):hdr.index('   BackBuffer->lpVtbl->GetDesc')]
 (tmp/'hdr_prefix.inc').write_text(prefix)
 pq=common[common.index('static INLINE float dxgi_st2084_to_linear('):common.index('void dxgi_hdr_meta_fill(')]
 (tmp/'pq.inc').write_text(pq)
 for kind,filename in [('sdr','test.c'),('hdr','hdr_test.c'),('pq','pq_test.c')]:
  if a.kind not in ('all',kind):continue
  exe=tmp/(kind+('.exe' if os.name=='nt' else ''))
  # The PQ converter uses a 4 KiB per-call lookup table.
  standard,limit=('c99','8192') if kind=='pq' else ('c89','4096')
  cmd=shlex.split(os.environ.get('CC','cc'))+['-std='+standard,'-pedantic','-Wall','-Wextra','-Werror','-Wframe-larger-than='+limit,'-I'+str(root/'libretro-common/include'),'-I'+str(root/'gfx/common'),'-I'+str(tmp),str(here/filename),'-o',str(exe)]
  if kind=='pq':
   cmd.append('-lm')
  if kind=='sdr':
   obj=tmp/'pixconv.o'
   subprocess.run(shlex.split(os.environ.get('CC','cc'))+['-I'+str(root/'libretro-common/include'),
       '-c',str(root/'libretro-common/gfx/scaler/pixconv.c'),'-o',str(obj)],check=True)
   cmd.append(str(obj))
  subprocess.run(cmd,stdin=subprocess.DEVNULL,check=True)
  runner=shlex.split(os.environ.get('RUNNER',''))
  if os.name=='nt' and not runner:runner=['gdb','--batch','-return-child-result','-ex','run','-ex','thread apply all bt','--args']
  subprocess.run(runner+[str(exe)],stdin=subprocess.DEVNULL,check=True)
