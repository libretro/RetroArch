#ifndef GFX_MUSIC_DEFORM_SHADER_H
#define GFX_MUSIC_DEFORM_SHADER_H
/* Integer predicates avoid host bool/true/false macros during stringification. */
#define MUSIC_DEFORM_0 \
struct MusicVertex { vec2 position; vec3 color; }; \
float music_turn(vec2 a, vec2 b, vec2 c) { return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x); } \
vec4 music_level(float age, float bin, float level M_PARAMS) { \
 if (age > M_FRAME.y || age < (M_VIEW.z > 0.5 ? 0.0 : 1.0)) return vec4(0.0,0.0,0.0,0.0); \
 float offset = level < 0.5 ? 0.0 : level < 1.5 ? 257.0 : level < 2.5 ? 386.0 : 451.0;

#define MUSIC_DEFORM_1 \
 float count = level < 0.5 ? 257.0 : level < 1.5 ? 129.0 : level < 2.5 ? 65.0 : 33.0; \
 float pos = clamp((bin+0.5)*exp2(-level)-0.5, 0.0, count-1.0); \
 vec2 uv = vec2((offset+pos+0.5)/484.0, (mod(M_FRAME.x+257.0-age,256.0)+0.5)/256.0); \
 vec4 h = M_SAMPLE(uv); \
 if (M_VIEW.w > 0.5) h = h.bgra; \
 return h*255.0; \
} \
vec4 music_sample(float age, float bin, float level M_PARAMS) { \
 vec4 a = music_level(age,bin,level M_PASS);

#define MUSIC_DEFORM_2 \
 if (M_FRAME.z > 0.0) a = mix(a,music_level(age-1.0,bin,level M_PASS),M_FRAME.z); \
 return a; \
} \
float music_colour(float h) { \
 float i = clamp(floor((h+40.0)*4.0+0.5),0.0,320.0); \
 return 255.0/(1.0+exp(-0.08*(i*0.25-40.0))); \
} \
MusicVertex music_point(float column, float row, float k M_PARAMS) { \
 MusicVertex p; \
 float z = row*2.0; \
 float lod = M_VIEW.y > 0.5 ? log2(z+1.0)-6.0 : 0.0; \
 lod = clamp(max(lod,k),0.0,3.0); \
 float level = floor(lod);

#define MUSIC_DEFORM_3 \
 float bin = abs(column-256.0); \
 float age = max(row,1.0); \
 vec4 h = music_sample(age,bin,level M_PASS); \
 if (lod > level) h = mix(h,music_sample(age,bin,level+1.0 M_PASS),lod-level); \
 float height = column > 256.0 ? h.x : column < 256.0 ? h.z : h.y; \
 height = mix(height,h.y,bin/256.0)*(80.0/255.0)-40.0; \
 float radius = (80.0-height)/(60.0+z); \
 float angle = (column-256.0)*(3.14159265358979323846/256.0);

#define MUSIC_DEFORM_4 \
 p.position = vec2(-radius*M_VIEW.x*sin(angle),-radius*cos(angle)); \
 float fog = row > 0.0 ? min(z/400.0,1.0) : 1.0; \
 vec3 c = vec3(music_colour(height),0.7*music_colour(h.y*(80.0/255.0)-40.0),0.7*music_colour(h.w*(80.0/255.0)-40.0)); \
 p.color = floor(mix(c,vec3(25.0,38.0,25.0),fog)+vec3(0.5,0.5,0.5))/255.0; \
 return p; \
} \
MusicVertex music_deform(vec3 cell, vec2 levels M_PARAMS) { \
 MusicVertex p[5];

#define MUSIC_DEFORM_5 \
 if (cell.y < 0.0) { p[0].position=cell.xz; p[0].color=vec3(25.0,38.0,25.0)/255.0; return p[0]; } \
 float nk = floor(levels.x*65535.0+0.5); float fk = floor(levels.y*65535.0+0.5); \
 float ns = exp2(nk); float fs = exp2(fk); \
 int n = nk == fk ? 4 : 5; \
 p[0] = music_point(cell.x,cell.y,nk M_PASS); \
 p[1] = music_point(cell.x+ns,cell.y,nk M_PASS); \
 p[2] = p[0]; p[3] = p[0]; p[4] = p[0]; \
 if (n == 5) p[2] = music_point(cell.x+ns*2.0,cell.y,nk M_PASS);

#define MUSIC_DEFORM_6 \
 p[n-2] = music_point(cell.x+fs,cell.y+1.0,fk M_PASS); \
 p[n-1] = music_point(cell.x,cell.y+1.0,fk M_PASS); \
 int fan_ok = 1; \
 for (int j=0; j<5; j++) { \
  if (j < n) { int b=j+1; int c=j+2; if(b>=n)b-=n; if(c>=n)c-=n; \
   if (music_turn(p[j].position,p[b].position,p[c].position) >= 0.0) fan_ok=0; \
  } \
 } \
 int tag=int(cell.z+0.5); int tri=tag/3; int vertex=tag-tri*3; \
 int a=0; int b=tri+1; int c=tri+2; \
 if (fan_ok == 0) {

#define MUSIC_DEFORM_7 \
  if (n==4) { a=tri==0 ? 0:1; b=tri==0 ? 1:2; c=3; } \
  else if (tri==0) { a=0; b=1; c=4; } \
  else if (tri==1) { a=1; b=3; c=4; } \
  else { a=1; b=2; c=3; } \
 } \
 if (music_turn(p[a].position,p[b].position,p[c].position) >= 0.0) { \
  p[0].position=vec2(0.0,0.0); p[0].color=vec3(0.0,0.0,0.0); return p[0]; \
 } \
 return p[vertex==0 ? a : vertex==1 ? b : c]; \
}

#endif
