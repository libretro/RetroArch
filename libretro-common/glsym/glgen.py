#!/usr/bin/env python3

"""
   License statement applies to this file (glgen.py) only.

   Permission is hereby granted, free of charge,
   to any person obtaining a copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation the rights to
   use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
   and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
   INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
   IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
   WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
"""

import sys
import os
import re

banned_ext = [ 'AMD', 'APPLE', 'NV', 'NVX', 'ATI', '3DLABS', 'SUN', 'SGI', 'SGIX', 'SGIS', 'INTEL', '3DFX', 'IBM', 'MESA', 'GREMEDY', 'OML', 'PGI', 'I3D', 'INGL', 'MTX', 'QCOM', 'IMG', 'ANGLE', 'SUNX', 'INGR' ]

def noext(sym):
   for ext in banned_ext:
      if sym.endswith(ext):
         return False
   return True

def fix_multiline_functions(lines):
   fixed_lines = []
   temp_lines = []
   for line in lines:
      if line.count('(') > line.count(')'):
         temp_lines.append(line)
      else:
         if len(temp_lines) > 0:
            if line.count(')') > line.count('('):
               temp_lines.append(line)
               fixed_line = re.sub(' +',' ', ''.join(temp_lines).replace('\n','').replace('\t',''))
               fixed_lines.append(fixed_line)
               temp_lines = []
            else:
               temp_lines.append(line)
         else:
            fixed_lines.append(line)
   return fixed_lines

# GL1-era core entry points called directly by the desktop gl2/gl3
# drivers. glext.h carries no PFN typedefs for them (they are plain
# prototypes in gl.h), so the parser below cannot see them. Resolving
# them through the context proc address (instead of direct libGL
# dispatch) is required on non-GLVND EGL stacks, where libGL dispatch
# has no vendor for the EGL context and silently returns NULL/no-ops.
# Keep in sync with the entries appended to glsym_gl.h/.c.
extra_typedefs = [
    'typedef void (APIENTRYP RGLSYMGLBINDTEXTUREPROC) (GLenum target, GLuint texture);',
    'typedef void (APIENTRYP RGLSYMGLBLENDFUNCPROC) (GLenum sfactor, GLenum dfactor);',
    'typedef void (APIENTRYP RGLSYMGLCLEARPROC) (GLbitfield mask);',
    'typedef void (APIENTRYP RGLSYMGLCLEARCOLORPROC) (GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);',
    'typedef void (APIENTRYP RGLSYMGLCOLORMASKPROC) (GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);',
    'typedef void (APIENTRYP RGLSYMGLCOPYTEXSUBIMAGE2DPROC) (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);',
    'typedef void (APIENTRYP RGLSYMGLDELETETEXTURESPROC) (GLsizei n, const GLuint *textures);',
    'typedef void (APIENTRYP RGLSYMGLDISABLEPROC) (GLenum cap);',
    'typedef void (APIENTRYP RGLSYMGLDRAWARRAYSPROC) (GLenum mode, GLint first, GLsizei count);',
    'typedef void (APIENTRYP RGLSYMGLDRAWELEMENTSPROC) (GLenum mode, GLsizei count, GLenum type, const void *indices);',
    'typedef void (APIENTRYP RGLSYMGLENABLEPROC) (GLenum cap);',
    'typedef void (APIENTRYP RGLSYMGLFINISHPROC) (void);',
    'typedef void (APIENTRYP RGLSYMGLFLUSHPROC) (void);',
    'typedef void (APIENTRYP RGLSYMGLGENTEXTURESPROC) (GLsizei n, GLuint *textures);',
    'typedef GLenum (APIENTRYP RGLSYMGLGETERRORPROC) (void);',
    'typedef void (APIENTRYP RGLSYMGLGETINTEGERVPROC) (GLenum pname, GLint *data);',
    'typedef const GLubyte * (APIENTRYP RGLSYMGLGETSTRINGPROC) (GLenum name);',
    'typedef void (APIENTRYP RGLSYMGLGETTEXIMAGEPROC) (GLenum target, GLint level, GLenum format, GLenum type, void *pixels);',
    'typedef void (APIENTRYP RGLSYMGLGETTEXLEVELPARAMETERIVPROC) (GLenum target, GLint level, GLenum pname, GLint *params);',
    'typedef GLboolean (APIENTRYP RGLSYMGLISENABLEDPROC) (GLenum cap);',
    'typedef void (APIENTRYP RGLSYMGLPIXELSTOREIPROC) (GLenum pname, GLint param);',
    'typedef void (APIENTRYP RGLSYMGLREADBUFFERPROC) (GLenum mode);',
    'typedef void (APIENTRYP RGLSYMGLREADPIXELSPROC) (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels);',
    'typedef void (APIENTRYP RGLSYMGLSCISSORPROC) (GLint x, GLint y, GLsizei width, GLsizei height);',
    'typedef void (APIENTRYP RGLSYMGLTEXIMAGE2DPROC) (GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels);',
    'typedef void (APIENTRYP RGLSYMGLTEXPARAMETERIPROC) (GLenum target, GLenum pname, GLint param);',
    'typedef void (APIENTRYP RGLSYMGLTEXSUBIMAGE2DPROC) (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels);',
    'typedef void (APIENTRYP RGLSYMGLVIEWPORTPROC) (GLint x, GLint y, GLsizei width, GLsizei height);',
    'typedef void (APIENTRYP RGLSYMGLBINDFRAMEBUFFEREXTPROC) (GLenum target, GLuint framebuffer);',
    'typedef GLenum (APIENTRYP RGLSYMGLCHECKFRAMEBUFFERSTATUSEXTPROC) (GLenum target);',
    'typedef void (APIENTRYP RGLSYMGLDELETEFRAMEBUFFERSEXTPROC) (GLsizei n, const GLuint *framebuffers);',
    'typedef void (APIENTRYP RGLSYMGLFRAMEBUFFERTEXTURE2DEXTPROC) (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);',
    'typedef void (APIENTRYP RGLSYMGLGENFRAMEBUFFERSEXTPROC) (GLsizei n, GLuint *framebuffers);',
    'typedef void (APIENTRYP RGLSYMGLBINDFRAMEBUFFEROESPROC) (GLenum target, GLuint framebuffer);',
    'typedef GLenum (APIENTRYP RGLSYMGLCHECKFRAMEBUFFERSTATUSOESPROC) (GLenum target);',
    'typedef void (APIENTRYP RGLSYMGLDELETEFRAMEBUFFERSOESPROC) (GLsizei n, const GLuint *framebuffers);',
    'typedef void (APIENTRYP RGLSYMGLFRAMEBUFFERTEXTURE2DOESPROC) (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);',
    'typedef void (APIENTRYP RGLSYMGLGENFRAMEBUFFERSOESPROC) (GLsizei n, GLuint *framebuffers);',
    'typedef void (APIENTRYP RGLSYMGLTEXSTORAGE2DEXTPROC) (GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height);',
    'typedef void (APIENTRYP RGLSYMGLEGLIMAGETARGETTEXTURE2DOESPROC) (GLenum target, GLeglImageOES image);',
]

extra_syms = [
    'glBindTexture',
    'glBlendFunc',
    'glClear',
    'glClearColor',
    'glColorMask',
    'glCopyTexSubImage2D',
    'glDeleteTextures',
    'glDisable',
    'glDrawArrays',
    'glDrawElements',
    'glEnable',
    'glFinish',
    'glFlush',
    'glGenTextures',
    'glGetError',
    'glGetIntegerv',
    'glGetString',
    'glGetTexImage',
    'glGetTexLevelParameteriv',
    'glIsEnabled',
    'glPixelStorei',
    'glReadBuffer',
    'glReadPixels',
    'glScissor',
    'glTexImage2D',
    'glTexParameteri',
    'glTexSubImage2D',
    'glViewport',
    'glBindFramebufferEXT',
    'glCheckFramebufferStatusEXT',
    'glDeleteFramebuffersEXT',
    'glFramebufferTexture2DEXT',
    'glGenFramebuffersEXT',
    'glBindFramebufferOES',
    'glCheckFramebufferStatusOES',
    'glDeleteFramebuffersOES',
    'glFramebufferTexture2DOES',
    'glGenFramebuffersOES',
    'glTexStorage2DEXT',
    'glEGLImageTargetTexture2DOES',
]

def find_gl_symbols(lines):
   typedefs = []
   syms = []
   for line in lines:
      m = re.search(r'^typedef.+PFN(\S+)PROC.+$', line)
      g = re.search(r'^.+(gl\S+)\W*\(.+\).*$', line)
      if m and noext(m.group(1)):
         typedefs.append(m.group(0).replace('PFN', 'RGLSYM').replace('GLDEBUGPROC', 'RGLGENGLDEBUGPROC'))
      if g and noext(g.group(1)):
         syms.append(g.group(1))
   return (typedefs, syms)

def generate_defines(gl_syms):
   res = []
   for line in gl_syms:
      res.append('#define {} __rglgen_{}'.format(line, line))
   return res

def generate_declarations(gl_syms):
   return ['RGLSYM' + x.upper() + 'PROC ' + '__rglgen_' + x + ';' for x in gl_syms]

def generate_macros(gl_syms):
   return ['    SYM(' + x.replace('gl', '') + '),' for x in gl_syms]

def dump(f, lines):
   f.write('\n'.join(lines))
   f.write('\n\n')

if __name__ == '__main__':

   if len(sys.argv) > 4:
      for banned in sys.argv[4:]:
         banned_ext.append(banned)

   with open(sys.argv[1], 'r') as f:
      lines = fix_multiline_functions(f.readlines())
      typedefs, syms = find_gl_symbols(lines)
      for _extra_typedef in extra_typedefs:
         if _extra_typedef not in typedefs:
            typedefs.append(_extra_typedef)
      for _extra_sym in extra_syms:
         if _extra_sym not in syms:
            syms.append(_extra_sym)

      overrides = generate_defines(syms)
      declarations = generate_declarations(syms)
      externs = ['extern ' + x for x in declarations]

      macros = generate_macros(syms)

   with open(sys.argv[2], 'w') as f:
      f.write('#ifndef RGLGEN_DECL_H__\n')
      f.write('#define RGLGEN_DECL_H__\n')

      f.write('#ifdef __cplusplus\n')
      f.write('extern "C" {\n')
      f.write('#endif\n')

      f.write('#ifdef GL_APIENTRY\n')
      f.write('typedef void (GL_APIENTRY *RGLGENGLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar*, GLvoid*);\n')
      f.write('typedef void (GL_APIENTRY *RGLGENGLDEBUGPROCKHR)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar*, GLvoid*);\n')
      f.write('#else\n')
      f.write('#ifndef APIENTRY\n')
      f.write('#define APIENTRY\n')
      f.write('#endif\n')
      f.write('#ifndef APIENTRYP\n')
      f.write('#define APIENTRYP APIENTRY *\n')
      f.write('#endif\n')
      f.write('typedef void (APIENTRY *RGLGENGLDEBUGPROCARB)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar*, GLvoid*);\n')
      f.write('typedef void (APIENTRY *RGLGENGLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar*, GLvoid*);\n')
      f.write('#endif\n')

      f.write('#ifndef GL_OES_EGL_image\n')
      f.write('typedef void *GLeglImageOES;\n')
      f.write('#endif\n')

      f.write('#if !defined(GL_OES_fixed_point) && !defined(HAVE_OPENGLES2)\n')
      f.write('typedef GLint GLfixed;\n')
      f.write('#endif\n')

      f.write('#if defined(OSX) && !defined(MAC_OS_X_VERSION_10_7)\n')
      f.write('typedef long long int GLint64;\n')
      f.write('typedef unsigned long long int GLuint64;\n')
      f.write('typedef unsigned long long int GLuint64EXT;\n')
      f.write('typedef struct __GLsync *GLsync;\n')
      f.write('#endif\n')

      dump(f, typedefs)
      dump(f, overrides)
      dump(f, externs)

      f.write('struct rglgen_sym_map { const char *sym; void *ptr; };\n')
      f.write('extern const struct rglgen_sym_map rglgen_symbol_map[];\n')

      f.write('#ifdef __cplusplus\n')
      f.write('}\n')
      f.write('#endif\n')

      f.write('#endif\n')

   with open(sys.argv[3], 'w') as f:
      f.write('#include "glsym/glsym.h"\n')
      f.write('#include <stddef.h>\n')
      f.write('#define SYM(x) { "gl" #x, &(gl##x) }\n')
      f.write('const struct rglgen_sym_map rglgen_symbol_map[] = {\n')
      dump(f, macros)
      f.write('    { NULL, NULL },\n')
      f.write('};\n')
      dump(f, declarations)
