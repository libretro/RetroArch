#!/usr/bin/env python3
"""Type-check the Metal driver's shader library where no Metal compiler is.

The driver starts only with the library Shaders.metal makes, and one
mistake anywhere in it is no library at all. clang++ reads the file here
as C++, on declarations of what it uses of the Metal standard library:
vectors with their swizzles, matrices, textures and samplers. Metal's
keywords are kept keywords, so that no variable takes one as its name, as
one in a header shared with the other drivers' GLSL and HLSL did.

What passes may still be refused by Apple's compiler; what fails would be.

  metal_shaders_check.py [file.metal]
  metal_shaders_check.py --self-test"""
import itertools
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "gfx/drivers/metal_shaders/Shaders.metal"

PRELUDE = r"""
typedef unsigned char uchar; typedef unsigned short ushort; typedef unsigned int uint;
typedef _Float16 half;
namespace metal {
typedef int int32_t; typedef unsigned uint32_t; typedef unsigned long size_t;
template<bool B, class T = void> struct on {}; template<class T> struct on<true, T> { typedef T t; };
template<class T> struct num { enum { v = 0 }; };
#define NUM(T) template<> struct num<T> { enum { v = 1 }; };
NUM(bool) NUM(char) NUM(uchar) NUM(short) NUM(ushort) NUM(int) NUM(uint) NUM(half) NUM(float) NUM(long) NUM(unsigned long)
template<class T, int N> struct vec;
template<class V> struct count { enum { n = 1 }; };
template<class T, int N> struct count<vec<T, N>> { enum { n = N }; };
/* some of the components of a vector; one named twice is not written */
template<class T, int S, class V, bool W> struct swz
{
   T d[S];
   operator V() const;
   template<bool X = W, class = typename on<X>::t> swz &operator=(V);
#define SET(op) template<bool X = W, class = typename on<X>::t> swz &operator op(V);
   SET(+=) SET(-=) SET(*=) SET(/=)
#undef SET
};
template<class T, int S, class V, bool W> struct count<swz<T, S, V, W>> { enum { n = V::size }; };
#define VEC_BODY(N) \
   enum { size = N }; \
   vec(); vec(const vec &) = default; vec &operator=(const vec &) = default; \
   template<class S, class = typename on<num<S>::v>::t> vec(S); \
   template<class U> explicit vec(vec<U, N>); \
   template<class A, class B, class... R, class = typename on<(int(count<A>::n) + int(count<B>::n) + (0 + ... + int(count<R>::n))) == N>::t> \
      vec(A, B, R...); \
   T &operator[](int); T operator[](int) const; vec operator-() const; vec operator+() const; vec<bool, N> operator!() const; vec operator~() const; \
   vec &operator+=(vec); vec &operator-=(vec); vec &operator*=(vec); vec &operator/=(vec); \
   friend vec operator+(vec, vec) { return vec(); } friend vec operator-(vec, vec) { return vec(); } \
   friend vec operator*(vec, vec) { return vec(); } friend vec operator/(vec, vec) { return vec(); } \
   friend vec operator%(vec, vec) { return vec(); } friend vec operator&(vec, vec) { return vec(); } \
   friend vec operator|(vec, vec) { return vec(); } friend vec operator^(vec, vec) { return vec(); } \
   friend vec operator<<(vec, vec) { return vec(); } friend vec operator>>(vec, vec) { return vec(); } \
   friend vec<bool, N> operator<(vec, vec) { return 0; } friend vec<bool, N> operator>(vec, vec) { return 0; } \
   friend vec<bool, N> operator<=(vec, vec) { return 0; } friend vec<bool, N> operator>=(vec, vec) { return 0; } \
   friend vec<bool, N> operator==(vec, vec) { return 0; } friend vec<bool, N> operator!=(vec, vec) { return 0; } \
   friend vec<bool, N> operator&&(vec, vec) { return 0; } friend vec<bool, N> operator||(vec, vec) { return 0; }
VECTORS
#define TYPES(T) typedef vec<T, 2> T##2; typedef vec<T, 3> T##3; typedef vec<T, 4> T##4;
TYPES(bool) TYPES(uchar) TYPES(short) TYPES(ushort) TYPES(int) TYPES(uint) TYPES(half) TYPES(float)
template<int C, int R> struct mat
{
   vec<float, R> c[C];
   mat(); explicit mat(float);
   template<class A, class B, class... X, class = typename on<
      (int(count<A>::n) + int(count<B>::n) + (0 + ... + int(count<X>::n))) == C * R>::t> mat(A, B, X...);
   vec<float, R> &operator[](int); vec<float, R> operator[](int) const;
   friend vec<float, R> operator*(mat, vec<float, C>) { return 0; }
   friend vec<float, C> operator*(vec<float, R>, mat) { return 0; }
   friend mat operator*(mat, float) { return mat(); } friend mat operator*(float, mat) { return mat(); }
};
template<int N> mat<N, N> operator*(mat<N, N>, mat<N, N>);
template<int C, int R> mat<R, C> transpose(mat<C, R>);
typedef mat<2, 2> float2x2; typedef mat<3, 3> float3x3; typedef mat<4, 4> float4x4;

/* each function once for a scalar and once for each vector, as Metal has
 * them: a scalar beside a vector is made one */
#define EACH(M, T) M(T) M(T##2) M(T##3) M(T##4)
#define FLOATS(M) EACH(M, half) EACH(M, float)
#define ALL(M) FLOATS(M) EACH(M, int) EACH(M, uint)
#define DEF(T) T sin(T); T cos(T); T tan(T); T asin(T); T acos(T); T atan(T); T exp(T); T exp2(T); T log(T); T log2(T); T sqrt(T); \
   T rsqrt(T); T floor(T); T ceil(T); T round(T); T trunc(T); T fract(T); T sign(T); T saturate(T); T fwidth(T); T dfdx(T); T dfdy(T); \
   T pow(T, T); T powr(T, T); T fmod(T, T); T atan2(T, T); T step(T, T); T mix(T, T, T); T smoothstep(T, T, T); T fma(T, T, T); T fabs(T); T fmin(T, T); T fmax(T, T);
FLOATS(DEF)
#define DEF_ALL(T) T min(T, T); T max(T, T); T clamp(T, T, T); T abs(T);
ALL(DEF_ALL)
#define DEF_INT(T) T extract_bits(T, uint, uint); T popcount(T); T clz(T); T ctz(T);
EACH(DEF_INT, int) EACH(DEF_INT, uint) EACH(DEF_INT, ushort)
#define DEF_SEL(T, B) T select(T, T, B);
#define SEL(T) DEF_SEL(T, bool) DEF_SEL(T##2, bool2) DEF_SEL(T##3, bool3) DEF_SEL(T##4, bool4)
SEL(half) SEL(float) SEL(int) SEL(uint)
#define DEF_GEO(T, V) T dot(V, V); T length(V); T distance(V, V); V normalize(V); V reflect(V, V);
DEF_GEO(half, half2) DEF_GEO(half, half3) DEF_GEO(half, half4) DEF_GEO(float, float2) DEF_GEO(float, float3) DEF_GEO(float, float4)
float3 cross(float3, float3);
bool any(bool2); bool any(bool3); bool any(bool4); bool all(bool2); bool all(bool3); bool all(bool4);
bool isnan(float); bool isinf(float);
template<class T, class U> T as_type(U);
void discard_fragment();

enum class coord { normalized, pixel }; enum class filter { nearest, linear };
enum class address { clamp_to_edge, clamp_to_zero, repeat, mirrored_repeat };
enum class mag_filter { nearest, linear }; enum class min_filter { nearest, linear };
enum class mip_filter { none, nearest, linear };
enum class access { sample, read, write, read_write };
struct sampler { sampler() = default; template<class A, class... R> constexpr sampler(A, R...) {} };
struct level { explicit level(float); }; struct bias { explicit bias(float); };
template<class T, access A = access::sample> struct texture2d
{
   template<class... O> vec<T, 4> sample(sampler, float2, O...) const;
   vec<T, 4> read(uint2, uint = 0) const; vec<T, 4> read(ushort2, ushort = 0) const;
   void write(vec<T, 4>, uint2, uint = 0) const; void write(vec<T, 4>, ushort2, ushort = 0) const;
   uint get_width(uint = 0) const; uint get_height(uint = 0) const; uint get_num_mip_levels() const;
};
}
typedef metal::float2 vector_float2; typedef metal::float3 vector_float3; typedef metal::float4 vector_float4;
typedef metal::uint2 vector_uint2; typedef metal::float4x4 matrix_float4x4;
/* keywords, not names */
#define vertex [[clang::annotate("vertex")]]
#define fragment [[clang::annotate("fragment")]]
#define kernel [[clang::annotate("kernel")]]
#define compute [[clang::annotate("compute")]]
#define constant const
/* these stand among a type's words too */
#define device __attribute__((annotate("device")))
#define thread __attribute__((annotate("thread")))
#define threadgroup __attribute__((annotate("threadgroup")))
"""


def vectors():
    """vec<T, 2> to vec<T, 4>, every swizzle a member of each"""
    out = []
    for n in (2, 3, 4):
        out.append("template<class T> struct vec<T, %d>\n{\n   union\n   {\n      T d[%d];" % (n, n))
        for names in ("xyzw", "rgba"):
            out.append("      struct { T %s; };" % ", ".join(names[:n]))
            for k in (2, 3, 4):
                out += ["      swz<T, %d, vec<T, %d>, %s> %s;" % (n, k, "true" if len(set(s)) == k else "false", "".join(s))
                        for s in itertools.product(names[:n], repeat=k)]
        out.append("   };\n   VEC_BODY(%d)\n};" % n)
    return "\n".join(out)


def check(path, text=None):
    """What clang++ has against the file, empty when nothing"""
    clang = os.environ.get("CLANGXX", "clang++")
    with tempfile.TemporaryDirectory() as name:
        tmp = Path(name)
        for empty in ("metal_stdlib", "simd/simd.h"):
            (tmp / empty).parent.mkdir(exist_ok=True)
            (tmp / empty).write_text("", encoding="utf-8")
        args = [clang, "-x", "c++", "-std=c++17", "-Wno-everything", "-I" + str(tmp)]
        if text is not None:
            source = tmp / "test.metal"
            source.write_text(text, encoding="utf-8")
            args.append("-I" + str(path.parent))
        else:
            source = path
        done = subprocess.run(args + ["-E", "-D__METAL_VERSION__=200", str(source)], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True)
        if done.returncode:
            return done.stderr
        # a number is a float in Metal, and 1.0h a half
        number = r"(?<![\w.])((?:\d+\.\d*|\.\d+)(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+)"
        body = "".join(line if line.startswith("#") else re.sub(number + r"(?![\w.])", r"\1f", re.sub(number + "h", r"half(\1f)", line))
                       for line in done.stdout.splitlines(keepends=True))
        # its value comes with the pipeline
        body = re.sub(r"\[\[\s*function_constant\([^)]*\)\s*\]\]", "= {}", body)
        unit = tmp / "unit.cpp"
        unit.write_text('# 1 "prelude"\n' + PRELUDE.replace("VECTORS", vectors(), 1) + body, encoding="utf-8")
        done = subprocess.run(args + ["-fsyntax-only", "-ferror-limit=20", str(unit)], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True)
        return done.stdout if done.returncode else ""


def self_test():
    head = "#include <metal_stdlib>\nusing namespace metal;\n"
    good = """
struct Out { float4 position [[position]]; float2 uv; };
vertex Out v(uint id [[vertex_id]], constant float4x4 &m [[buffer(0)]])
{ Out o; o.uv = float2(id & 1, id >> 1); o.position = m * float4(o.uv * 2.0 - 1.0, 0, 1); return o; }
constant float gain [[ function_constant(0) ]];
fragment half4 f(Out in [[stage_in]], texture2d<half> t [[texture(0)]])
{
   constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);
   half4 c = t.sample(s, in.uv.yx, level(0.0)) / 15.0h;
   c.rgb = max(pow(c.bgr, 2.2h), 0.0h) * half(gain); c.xy += c.zw;
   return select(c, half4(float4(1.0, in.uv, 1.0)), c <= half4(0.5h));
}
"""
    bad = {
        "a keyword for a name": "float f(float a) { float vertex = a; return vertex; }",
        "another": "float f(float a) { int kernel = 1; return a * kernel; }",
        "a half vector made a float one unasked": "float4 f(half4 a) { return a; }",
        "too few components": "float3 f(float2 a) { return float3(a); }",
        "a component that is not there": "float f(float2 a) { return a.z; }",
        "a swizzle written twice": "float2 f(float2 a) { a.xx = float2(1, 2); return a; }",
        "a function there is none of": "float f(float a) { return inversesqrt(a); }",
        "a name twice": "struct S { float a; }; struct S { float b; };",
    }
    failed = 0
    said = check(SHADERS, head + good)
    if said:
        print("FAIL: sound source is refused\n" + said)
        failed += 1
    for name, text in bad.items():
        if not check(SHADERS, head + text + "\n"):
            print("FAIL: passed: " + name)
            failed += 1
    print("metal_shaders_check: self-test " + ("FAILED" if failed else "ok"))
    return failed


def main():
    if sys.argv[1:] == ["--self-test"]:
        return 1 if self_test() else 0
    path = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else SHADERS
    said = check(path)
    print(said + "metal_shaders_check: %s does not compile" % path.name if said else "metal_shaders_check: ok")
    return 1 if said else 0


if __name__ == "__main__":
    sys.exit(main())
