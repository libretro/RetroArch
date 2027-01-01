#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../gfx/drivers_shader/glsl_planar.h"
const char gl_planar_sample_source[] = GL_PLANAR_SAMPLE_SOURCE;
static unsigned failures;
#define CHECK(x) do { if(!(x)){fprintf(stderr,"planar FAIL %d: %s\n",__LINE__,#x);failures++;} } while(0)
static const char *names[]={"Texture","OrigTexture"};
static void valid(const char *s,bool changed)
{
   bool c=false;char *out=glsl_planar_rewrite(s,names,2,&c);
   CHECK(out && c==changed);
   if(out && changed)CHECK(strstr(out,"RARCH_P_read(") && strstr(out,"RARCH_P_sample"));
   free(out);
}
static void invalid(const char *s)
{
   bool c=true;char *out=glsl_planar_rewrite(s,names,2,&c);
   CHECK(!out && !c);free(out);
}
static void reads(const char *s,unsigned want)
{
   unsigned got=glsl_planar_reads(s,names,2);
   if(got!=want){fprintf(stderr,"planar FAIL: %u reads, not %u: %s\n",got,want,s);failures++;}
}
int main(void)
{
   #define F "uniform sampler2D Texture;uniform sampler2D OrigTexture;uniform sampler2D Lut;"
   reads(F "void main(){vec4 c=texture2D(Texture,vec2(.5));}",1);
   reads(F "void main(){vec4 c=texture2D(Lut,vec2(.5));}",0);
   reads(F "void main(){vec4 c=texture2D(Texture,texture2D(OrigTexture,vec2(.5)).xy);}",2);
   reads(F "vec4 f(vec2 p){return texture2D(Texture,p);}void main(){vec4 c=f(vec2(.1))+f(vec2(.2))+f(vec2(.3));}",3);
   reads(F "vec4 f(sampler2D s,vec2 p){return texture2D(s,p)+texture2D(s,p*2.);}void main(){vec4 c=f(Texture,vec2(.1));}",2);
   reads("#define TEX(p) texture2D(Texture,(p))\n#define FOUR(p) TEX(p)+TEX(p*2.)+TEX(p*3.)+TEX(p*4.)\n" F "void main(){vec4 c=FOUR(vec2(.1))+TEX(vec2(.9));}",5);
   reads("#define COMPAT_TEXTURE texture2D\n#define Source Texture\n" F "void main(){vec4 c=COMPAT_TEXTURE(Source,vec2(.1));}",1);
   reads(F "void main(){vec4 c;for(int i=0;i<4;i++){c+=texture2D(Texture,vec2(.1));}c+=texture2D(Texture,vec2(.1));}",9);
   reads(F "void main(){vec4 c;for(int i=0;i<4;i++)c+=texture2D(Texture,vec2(.1));c+=texture2D(Texture,vec2(.1));}",9);
   reads(F "vec4 unused(vec2 p){return texture2D(Texture,p);}void main(){}",0);
   reads("#ifdef VERTEX\nvoid main(){gl_Position=vec4(0.);}\n#else\n" F "void main(){vec4 c=texture2D(Texture,vec2(.5));}\n#endif\n",1);
   reads("#define A(p) B(p)\n#define B(p) A(p)\n" F "void main(){vec4 c=A(vec2(.1));}",0);
   reads(F "vec4 a(vec2 p){return texture2D(Texture,p)+texture2D(Texture,p)+texture2D(Texture,p)+texture2D(Texture,p);}"
         "vec4 b(vec2 p){return a(p)+a(p)+a(p)+a(p)+a(p)+a(p)+a(p)+a(p);}vec4 d(vec2 p){return b(p)+b(p)+b(p)+b(p)+b(p)+b(p)+b(p)+b(p);}"
         "void main(){vec4 c=d(vec2(.1));}",GLSL_PLANAR_READS_MAX);
   reads("int nothing;",GLSL_PLANAR_READS_MAX);
   reads(NULL,GLSL_PLANAR_READS_MAX);
   valid("#version 130\nuniform sampler2D Texture;void main(){vec4 c=texture(Texture,vec2(.5));}",true);
   valid("uniform sampler2D Texture;uniform sampler2D OrigTexture;void main(){vec4 c=texture2D(Texture,texture2D(OrigTexture,vec2(.5)).xy);}",true);
   valid("uniform sampler2D Texture;vec4 f(sampler2D s,vec2 uv){return texture2D(s,uv);}void main(){vec4 v=f(Texture,vec2(.5));}",true);
   valid("#define FETCH texture2D\n#define FRAME Texture\nuniform sampler2D Texture;void main(){vec4 v=FETCH(FRAME,vec2(.5));}",true);
   {
      bool changed=false;
      char *out=glsl_planar_rewrite("uniform sampler2D Texture,LutA,LutB;void main(){vec4 v=texture2D(Texture,vec2(.5))*texture2D(LutA,vec2(.3))*texture2D(LutB,vec2(.8));}",names,2,&changed);
      CHECK(out && changed);
      if(out)CHECK(strstr(out,"texture2D(LutA,") && strstr(out,"texture2D(LutB,"));
      free(out);
   }
   valid("void main(){vec4 v=vec4(1.);}",false);
   invalid("uniform sampler2D Texture;void main(){vec4 v=texture2D(Texture,vec2(.5),1.);}");
   invalid("uniform sampler2D Texture;void main(){ivec2 s=textureSize(Texture,0);}");
   invalid("uniform sampler2D Texture;void main(){vec4 v=texelFetch(Texture,ivec2(0),0);}");
   invalid("uniform sampler2D Texture;void main(){vec4 v=textureGrad(Texture,vec2(.5),vec2(1),vec2(1));}");
   invalid("uniform sampler2D Texture,Lut;vec4 f(sampler2D s,vec2 uv){return texture2D(s,uv);}void main(){vec4 v=f(Texture,vec2(.5))+f(Lut,vec2(.5));}");
   invalid("uniform sampler2D Texture;uniform float RARCH_P_bad;void main(){vec4 v=texture2D(Texture,vec2(.5));}");
   invalid("uniform sampler2D Texture;void main(){vec4 v=texture2D(Texture[0],vec2(.5));}");
   invalid("uniform sampler2D Texture;uniform samplerCube cube;void main(){vec4 v=texture2D(Texture,vec2(.5));}");
   invalid("vec4 texture2D(sampler2D s,vec2 uv){return vec4(1.);}uniform sampler2D Texture;void main(){vec4 v=texture2D(Texture,vec2(.5));}");
   if(failures)return 1;
   puts("PASS: conservative planar GLSL sampling rewrite and unsupported-read fallbacks");return 0;
}
