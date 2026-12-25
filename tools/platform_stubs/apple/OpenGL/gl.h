/* Apple's OpenGL/gl.h for compile checks: the host's, without the names
 * for the calling convention that Apple's does not have. */
#ifndef STUB_APPLE_OPENGL_GL_H
#define STUB_APPLE_OPENGL_GL_H
#include <GL/gl.h>
#undef APIENTRY
#undef APIENTRYP
#undef GLAPIENTRY
#undef GLAPIENTRYP
#endif
