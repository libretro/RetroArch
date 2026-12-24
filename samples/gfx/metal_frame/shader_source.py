"""The Metal driver's shaders for a test: its movie kernel, compiled at run
time from the section of Shaders.metal the driver's library has it from."""
import json


def section(root, name):
    """@name's part of Shaders.metal, as a source of its own."""
    text = (root / "gfx/drivers/metal_shaders/Shaders.metal").read_text(encoding="utf-8")
    text = text.split("/* " + name + "_BEGIN */", 1)[1].split("/* " + name + "_END */", 1)[0]
    return "#include <metal_stdlib>\nusing namespace metal;\n" + text


def movie_pipeline(root):
    """Objective-C (ARC) for movie_pipeline_new, after the shipping factory."""
    source = "\n".join('      @' + json.dumps(line + "\n") for line in section(root, "FRAME_SDR").splitlines())
    source = source.replace("\n      @", "\n      ")
    return ("""
static void *movie_pipeline_new(void *device)
{
   static NSString *source =
""" + source + """;
   id<MTLLibrary> library = [(__bridge id<MTLDevice>)device
      newLibraryWithSource:source options:nil error:NULL];
   return metal_frame_sdr_pipeline_create(device, (__bridge void *)library);
}
""")
