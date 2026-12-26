# Built-in shaders

GLSL is grouped by the minimum desktop OpenGL generation: `gl2_glsl_shaders`
(GLSL 1.10/1.20), `gl3_glsl_shaders` (GLSL 1.30 and later draw shaders),
and `gl4_glsl_shaders` (OpenGL 4 specific programs). OpenGL 4 contexts reuse
GL2/GL3 draw programs where those suffice. GLES variants stay beside the
corresponding draw programs; `snow_gles2` identifies the GLES2 vertex path.
Cg programs live separately in `gl_cg_shaders`. Each family puts menu effects
in `effects/`. Vulkan and GX2 follow the same effects layout.

Metal's programs, the binary form presets' passes take there (AIR), and
the consoles' (Switch, Switch 2, Wii U, 3DS, PS Vita, PS3, Xbox 360) each
have a section below.

D3D programs are grouped by shader model, `d3d_sm2_shaders` through
`d3d_sm6_shaders`. Their `precompiled/` and `effects/precompiled/` directories
contain committed native bytecode: legacy token streams for SM2/SM3, DXBC
for SM4/SM5, and DXIL for SM6. Shared source headers avoid duplicating HLSL;
each model is compiled separately for its actual native target profile.

## Runtime and build

D3D10/11 built-ins use embedded DXBC. D3D12 uses DXIL on SM6 devices and DXBC
on older devices. d3d9_hlsl's built-ins, named `d3d9_*`, are embedded token
streams: shader model 3 where the device has it for both stages, otherwise
shader model 2, read in place with no blob around them. `RETROARCH_D3D9_SM=2`
keeps the shader model 2 set on a device that has 3, for testing. The Xbox 360
takes neither, and compiles the same sources with its own compiler; d3d9_cg
goes through the Cg runtime. Blob wrappers borrow immutable executable data; releasing
a wrapper never copies or frees shader bytes. Built-in paths select short program identifiers in the committed catalog;
HLSL source strings and source fingerprints are not embedded for lookup. A
missing identifier fails rather than invoking a shader compiler. User-supplied shader presets keep their runtime compilation path.

Ordinary builds only run Python to verify source and artifact hashes and
embed the committed bytes. FXC and DXC are maintainer tools, not build or
runtime dependencies for built-in D3D10/11/12 shaders. Hash checks normalize
CRLF in sources but never modify binary bytecode. The manifests record target
profiles, source fingerprints, artifact hashes, compiler binary hashes and
compiler options. SM4+ artifacts omit unused reflection and debug chunks;
input/output signatures remain intact. The embedder also verifies native
program profile tokens.

To regenerate on Windows, build `tools/d3d_shader_sources.c` as C with
`libretro-common/include` on the include path, then run:

```
python tools/d3d_shader_precompile.py --sources PATH/TO/sources.exe --fxc PATH/TO/fxc.exe --dxc PATH/TO/dxc.exe
python tools/d3d_shader_embed.py --check
```

Elsewhere build the sources for the host and add `--runner wine`: the same
compilers under Wine make the same bytes.

### Xbox 360

`d3d_sm3_shaders/xbox360/` holds `d3d9_hlsl`'s programs once more, as the
Xbox 360 SDK's `fxc` builds them: the console's Direct3D takes its own
container of Xenos microcode, not a PC's token stream. The console build
embeds these and nothing of a PC's, and draws with them from the start
instead of compiling at startup.

That compiler is not public, so the set is kept as committed unless it is
asked for:

```
python tools/d3d_shader_precompile.py --sources PATH/TO/sources.exe --fxc PATH/TO/fxc.exe --dxc PATH/TO/dxc.exe --xbox360-only --fxc360 PATH/TO/xbox360/fxc.exe
```

`--xbox360-only` leaves every other program alone. `--runner360` names what
runs that 32-bit compiler where `--runner` cannot. Changing one of these
programs without the console's compiler stops the script; `--xenos-shader`
with a built `tools/xenos_shader` of parallel-xbox360 then makes the
console's shader out of the PC's bytecode instead (correct, but longer than
the console compiler's: see that tool's README). The manifest says which
made each.

Commit the updated source and native blobs together. DXC uses the HLSL 2016
language rules required by the existing HDR expressions.

## Metal and AIR

`metal_shaders/Shaders.metal` is every program the Metal driver draws with
itself: the stock and sprite programs, the menu effects, bloom, the views
and the HDR passes. The build compiles it with Apple's `metal` into
`default.metallib` (Xcode does it for the app; the Makefile runs
`xcrun -sdk macosx metal` and puts the library beside the binary). Nothing
of it is committed compiled, so a build needs Apple's compiler.

A preset's passes are another matter, and AIR is how they skip that
compiler at run time. AIR, the Apple Intermediate Representation, is what
a `.metallib` holds: LLVM bitcode that calls Apple's functions and says in
metadata what its parameters are. `libretro-common/gfx/shaders/rslc_air.c`
writes a pass's vertex and fragment stage straight into that form, for
Metal 2.0 (macOS 10.13, iOS 11), so Metal loads a binary instead of
compiling source, which is most of what loading a pass costs. Apple does
not document AIR; the writer follows what Apple's own compiler made of
RetroArch's shaders.

- A stage the writer has no form for is refused, never approximated, and
  goes to Metal as source. So does every pass after the first library or
  pipeline Metal turns down, for the rest of the session.
- `RETROARCH_METAL_AIR=0` has every pass be source, to tell a fault of the
  binary's from one of the preset's.
- The simulator and Mac Catalyst builds, and Metal below 2.0, take source.
- Checked by `libretro-common/samples/gfx/rslc_air` (the writer),
  `samples/gfx/metal_air` (the driver's pass builder on a stand-in for
  Metal) and `samples/gfx/metal_air_corpus` (on a Mac: every pass of a
  shader collection drawn from the binary and from source, and the two
  pictures compared).

The recording kernels are binaries in the tree: the GPU capture's
(`record/shaders/capture_metal_air.h`, of `capture_metal.comp`, by
`generate_metal.py`) and PyroWave's (`*.metallib` among its precompiled
shaders, by `tools/air_kernels.py`). The same rslc backend makes them, with a
C compiler and no Mac. The capture falls back to `capture_metal.metal` where
the binary is not taken. `samples/gfx/metal_air_kernels` runs the shipped
bytes on the CPU, with LLVM, and compares every pixel.

## Consoles

Each console's driver draws with programs in the form its GPU takes,
committed compiled so that an ordinary build needs no shader compiler.

| Directory | Console | Source | Committed form | Regenerate with |
| --- | --- | --- | --- | --- |
| `deko3d_shaders` | Switch (deko3d) | GLSL here, and the Vulkan driver's for the music visualizer and the menu effects | DKSH in `menu_dksh.h`, `menu_effects_dksh.h` | `tools/gen_deko3d_shaders.sh` (devkitPro's `uam`) |
| `drako3d_shaders` | Switch 2 (drako3d) | the same GLSL | DKSH in headers of the same names | `tools/gen_deko3d_shaders.sh drako3d` (`uam2`) |
| `deko3d_shaders/*_sm86.h` | Switch 2, the `switch_nx` driver | the same GLSL | SM 8.6 code (the T239), each program after a 128-byte header | `tools/gen_nak_shaders.sh` (Mesa's NAK) |
| `gx2_shaders` | Wii U (GX2) | the `.vert`/`.frag` beside each program, as its reference | Latte microcode written by hand with the macros of `os/wiiu/gx2_shader_inl.h`, in `.c` | by hand |
| `ctr_shaders` | 3DS | `ctr_sprite.vsh`, `ctr_sprite.gsh` (picasso assembly) | SHBIN in `ctr_sprite_shbin.S` | `make -f Makefile.ctr ctr-shaders` (devkitPro's `picasso`, `bin2s`) |
| `vita_shaders` | PS Vita (GXM) | the `.cg` beside each program, from vita2d (MIT, see `LICENSE`) | GXP in `*_gxp.c` | Sony's or a compatible Cg compiler for GXM, then `bin2c` |
| `rsx_shaders` | PS3 (PSL1GHT) | `modern_*.vcg`, `modern_*.fcg` | `.vpo`/`.fpo` in `precompiled/`, with a manifest | see `rsx_shaders/precompiled/README.md`; `tools/rsx_shaders.py --check` |
| `d3d_sm3_shaders/xbox360` | Xbox 360 | `d3d9_hlsl`'s HLSL | the console's shader container | see Xbox 360 above |

What differs between them:

- The Switch headers are generated whole; change the GLSL, run the script
  and commit the header. The two Switch 2 forms are for two drivers:
  drako3d takes DKSH from `uam2`, and `switch_nx` takes the code NAK
  compiles, with the resources where the Switch's DKSH has them.
- The Wii U's are not compiled from the GLSL beside them: that GLSL says
  what each program computes, and the microcode is written to match. A
  preset's passes there are GFD files (`.gsh`) made beforehand and loaded
  from beside the preset.
- The 3DS build uses the committed `ctr_sprite_shbin.S` when `picasso` or
  `bin2s` is missing, and says so.
- `samples/gfx/deko3d` runs the Switch driver, for both consoles, on a
  model of the device.

## Lower shader model fallbacks

SM2/SM3 provide native raster variants for textured quads, meshes, expanded
sprites, stereo views, bloom, ribbon, snow, bokeh, snowflake, SDR tonemapping,
pixel downsampling and stacked planar YUV conversion. SM4 also provides
pixel downsampling and planar conversion alternatives to compute. The
fallback entry points are `VSMain`/`PSMain`, with alpha and stereo entries
where applicable. Effects use simpler math to fit native instruction limits.

d3d9_hlsl's own programs are another matter: each is the source the driver
has always drawn with, compiled for both models. Four menu effects' pixel
shaders are past ps_2_0's 64 instructions (snow, simple snow, bokeh and
snowflake), so `d3d_sm2_shaders/effects/d3d9_*_sm2.hlsl` draw them with fewer
layers, lights or flakes and move what depends on time alone into the vertex
shader. The plastic text shader takes derivatives, which shader model 2 lacks:
text is drawn plain there. The views' pixel shaders are shader model 2 on
every device, as their vertices are pretransformed.

Geometry/compute stages are not available in SM2/SM3, and SM4 has no SM5
compute kernels. These fallbacks require CPU-expanded sprite geometry or
raster passes; they do not emulate unsupported stages. HDR transfer functions
in lower-model fallback assets are SDR approximations, not an HDR swapchain
implementation. Existing D3D9 effect paths remain intact; the additional
fallback assets remain in the repository and full maintainer test catalog.
Production builds exclude them until a frontend path uses them, along with
backend-specific compute variants that the enabled drivers cannot use. This
is not a claim that every D3D9 device gains every frontend feature.

`make -C samples/gfx/d3d_builtin RUNNER=wine check` checks all native stages,
source keys, COM lifetime and shared byte storage, and creates all SM4/SM5
stages through a D3D11 device. It can run natively on Windows without RUNNER.
Native SM6 execution is covered by D3D12 frontend tests. The low-model token
streams are compiled by FXC; old SM2 hardware and Wii U/macOS still require
native platform validation.

## SPIR-V optimization

The Vulkan shader Makefile runs `tools/spirv_optimize.py` after compilation.
This is an explicit maintainer regeneration step, not an ordinary frontend
build requirement. The shared modules use an explicit size pass list that
retains reflected names, interface variables, bindings, specialization
constants and unused buffer members. Removing unused members can change
GL buffer flattening/upload contracts even when Vulkan validation succeeds.
`tools/spirv_optimize_test.py` verifies reflected resource layouts and the
frontend's ribbon upload block in CI. Every module is validated before and
after optimization.

PyroWave's Vulkan-only exports use the size pipeline with debug names
stripped. GLSL and Metal are still generated from the original named IR;
their committed assets do not change when Vulkan modules are optimized.

## Embedded GLSL text

The generated GL-core fallback strings and embedded PyroWave GLSL/GLES
compute strings pass through `tools/glsl_minify.py`. Readable shader sources
and committed compute source artifacts remain unchanged. The minifier only
removes comments and unnecessary whitespace, verifies that the GLSL token
stream is identical, and preserves identifiers and preprocessor directives.
Line-sensitive source and escaped line continuations are retained verbatim.
It does not rewrite arithmetic, rename uniforms or add runtime processing.
The C-stringified GL2/GL3 shader headers already remove comments and collapse
whitespace through the C preprocessor; they do not use this generation step.

CI checks tricky token boundaries and directive handling, and verifies that
all six PyroWave GLSL/GLES variants compile to byte-identical OpenGL SPIR-V
before and after minification with the reference compiler. Actual GL driver
rendering and codec tests cover the embedded strings. This establishes
unchanged operations rather than making an unmeasured FPS claim for every
vendor driver.
