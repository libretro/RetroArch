#!/usr/bin/env python3
"""Build phoenix's debug APKs with the Android SDK tools alone.

No Gradle and no Maven: ndk-build, aapt2, javac, d8, zipalign and
apksigner from $ANDROID_HOME do what the Android Gradle Plugin does for
assembleDebug. Everything is read from the project's own files -
build.gradle for the flavors, source sets, SDK and NDK versions, the
manifests the flavors and build type overlay - so this script needs no
change when they do. Flavors with Maven dependencies (the Play Store
ones) are left to Gradle and skipped here.

    build_apk.py [flavor ...]      default: every flavor without Maven deps

APKs land where Gradle puts them:
    build/outputs/apk/<flavor>/debug/phoenix-<flavor>-debug.apk
"""

import json
import os
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "build")
BUILD_TYPE = "debug"

ANDROID = "http://schemas.android.com/apk/res/android"
TOOLS = "http://schemas.android.com/tools"
ET.register_namespace("android", ANDROID)
ET.register_namespace("tools", TOOLS)
A = "{%s}" % ANDROID
T = "{%s}" % TOOLS


def die(msg):
    sys.stderr.write("build_apk: %s\n" % msg)
    sys.exit(1)


def run(cmd, **kw):
    print("+ " + " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


# ---------------------------------------------------------------- gradle


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"(?m)(^|[^:])//.*$", r"\1", text)


def block(text, name):
    """Body of the first `name { ... }` block in text, or None."""
    m = re.search(r"(?<![\w.])%s\s*\{" % re.escape(name), text)
    if not m:
        return None
    depth, i = 1, m.end()
    while depth and i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[m.end():i - 1]


def children(text):
    """(name, body) of each top-level `name { ... }` block in text."""
    out, i = [], 0
    for m in re.finditer(r"(\w+)\s*\{", text):
        if m.start() < i:
            continue
        depth, j = 1, m.end()
        while depth and j < len(text):
            if text[j] == "{":
                depth += 1
            elif text[j] == "}":
                depth -= 1
            j += 1
        out.append((m.group(1), text[m.end():j - 1]))
        i = j
    return out


def top_level(text):
    """text with every nested block removed."""
    out, depth = [], 0
    for c in text:
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
        elif depth == 0:
            out.append(c)
    return "".join(out)


def strings(text):
    return re.findall(r"""["']([^"']*)["']""", text)


def setting(text, name):
    m = re.search(r"(?<![\w.])%s\s*=?\s*([^\n]+)" % re.escape(name), top_level(text))
    if not m:
        return None
    s = strings(m.group(1))
    return s[0] if s else m.group(1).strip()


def flavor_config(body):
    """The parts of a defaultConfig or product flavor this build uses."""
    top = top_level(body)
    cfg = {"resValues": [], "buildConfigFields": []}
    for line in top.splitlines():
        line = line.strip()
        if line.startswith("resValue"):
            cfg["resValues"].append(tuple(strings(line)))
        elif line.startswith("buildConfigField"):
            cfg["buildConfigFields"].append(tuple(strings(line)))
    for key in ("applicationIdSuffix", "minSdkVersion", "targetSdkVersion"):
        v = setting(body, key)
        if v is not None:
            cfg[key] = v
    ndk = block(body, "ndk")
    if ndk:
        m = re.search(r"abiFilters([^\n]*)", ndk)
        if m:
            cfg["abiFilters"] = strings(m.group(1))
    nb = block(body, "ndkBuild")
    if nb:
        m = re.search(r"arguments([^\n]*)", nb)
        if m:
            cfg["ndkArgs"] = [a for a in strings(m.group(1))
                              if not a.startswith("-j")]
    return cfg


def source_dirs(body, key):
    """('=' or '+=', [dirs]) for `key.srcDirs = [...]` in a source set."""
    m = re.search(r"%s\.srcDirs?\s*(\+?=)?\s*(\[[^\]]*\]|['\"][^'\"]*['\"])"
                  % re.escape(key), body)
    if not m:
        return None
    return (m.group(1) or "=", strings(m.group(2)))


def read_gradle():
    text = strip_comments(open(os.path.join(HERE, "build.gradle")).read())
    android = block(text, "android")
    if android is None:
        die("no android block in build.gradle")
    g = {
        "namespace": setting(android, "namespace"),
        "compileSdk": setting(android, "compileSdkVersion"),
        "buildTools": setting(android, "buildToolsVersion"),
        "ndkVersion": setting(android, "ndkVersion"),
        "default": flavor_config(block(android, "defaultConfig") or ""),
        "flavors": {},
        "sourceSets": {},
    }
    for name, body in children(block(android, "productFlavors") or ""):
        g["flavors"][name] = flavor_config(body)
    for name, body in children(block(android, "sourceSets") or ""):
        g["sourceSets"][name] = body
    top = dict(children(android))
    nb = block(top.get("externalNativeBuild", ""), "ndkBuild")
    g["ndkBuildPath"] = setting(nb or "", "path")
    # Flavors that take Maven artifacts cannot be built without Maven.
    g["maven"] = set(re.findall(r"(\w+?)Implementation\b", text))
    for key in ("namespace", "compileSdk", "buildTools", "ndkVersion",
                "ndkBuildPath"):
        if not g[key]:
            die("build.gradle: could not read %s" % key)
    if not g["flavors"]:
        die("build.gradle: no product flavors found")
    return g


def manifest_attr(path, attr):
    m = re.search(r'android:%s="([^"]+)"' % attr, open(path).read())
    return m.group(1) if m else "1"


# -------------------------------------------------------------- manifest


def key(el):
    if el.tag == "intent-filter":
        parts = sorted("%s=%s" % (c.tag, c.get(A + "name")) for c in el)
        return ("intent-filter", tuple(parts))
    if el.tag in ("application", "queries", "uses-sdk", "supports-screens"):
        return (el.tag,)  # one per manifest, whatever it is named
    name = el.get(A + "name") or el.get(A + "glEsVersion")
    if name is not None:
        return (el.tag, name)
    return None  # never matched: always added


def merge(low, high):
    """Merge element high (the overlay) into low, AGP style."""
    for attr, value in high.attrib.items():
        if attr.startswith(T):
            continue
        low.set(attr, value)
    for child in list(high):
        if not isinstance(child.tag, str):
            continue
        k, node = key(child), child.get(T + "node")
        match = None
        if k is not None:
            match = next((c for c in low if isinstance(c.tag, str)
                          and key(c) == k), None)
        if node == "remove":
            if match is not None:
                low.remove(match)
            continue
        if match is None or node == "replace":
            if match is not None:
                low.remove(match)
            low.append(child)
            continue
        merge(match, child)


def strip_tools(el):
    for attr in [a for a in el.attrib if a.startswith(T)]:
        del el.attrib[attr]
    for c in list(el):
        if not isinstance(c.tag, str):
            el.remove(c)
        else:
            strip_tools(c)


def merged_manifest(paths, package, application_id, out):
    root = ET.parse(paths[0]).getroot()
    for path in paths[1:]:
        merge(root, ET.parse(path).getroot())
    strip_tools(root)
    root.set("package", package)
    text = ET.tostring(root, encoding="unicode")
    text = text.replace("${applicationId}", application_id)
    if "${" in text:
        die("unresolved placeholder in merged manifest: %s"
            % re.search(r"\$\{[^}]*\}", text).group(0))
    with open(out, "w") as f:
        f.write('<?xml version="1.0" encoding="utf-8"?>\n' + text + "\n")


# ----------------------------------------------------------------- build


def jobs_for(cpus, mem):
    """As native-build-jobs.gradle: a job per 4 GiB beyond 1.5 GiB."""
    gib = 1 << 30
    reserve = gib + (gib >> 1)
    by_mem = (mem - reserve) // (4 * gib) if mem > reserve else 1
    return max(1, min(max(1, cpus), by_mem))


def native_jobs():
    gib = 1 << 30
    for cpus, mem, want in ((32, 4 * gib, 1), (32, 8 * gib, 1),
                            (32, 16 * gib, 3), (32, 64 * gib, 15),
                            (2, 64 * gib, 2), (32, 0, 1), (0, gib, 1)):
        if jobs_for(cpus, mem) != want:
            die("jobs_for(%d, %d) is not %d" % (cpus, mem, want))
    mem = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
    for path in ("/sys/fs/cgroup/memory.max",
                 "/sys/fs/cgroup/memory/memory.limit_in_bytes"):
        try:
            v = open(path).read().strip()
            if v != "max" and 0 < int(v) < (1 << 60):
                mem = min(mem, int(v))
        except (OSError, ValueError):
            pass
    return jobs_for(os.cpu_count() or 1, mem)


def sdk_paths(g):
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    if not sdk:
        die("set ANDROID_HOME to the Android SDK")
    bt = os.path.join(sdk, "build-tools", g["buildTools"])
    jar = os.path.join(sdk, "platforms", "android-%s" % g["compileSdk"],
                       "android.jar")
    ndk = os.path.join(sdk, "ndk", g["ndkVersion"])
    for p in (bt, jar, ndk):
        if not os.path.exists(p):
            die("missing %s" % p)
    return sdk, bt, jar, ndk


def debug_keystore():
    ks = os.path.join(os.path.expanduser("~"), ".android", "debug.keystore")
    if not os.path.exists(ks):
        os.makedirs(os.path.dirname(ks), exist_ok=True)
        run(["keytool", "-genkeypair", "-keystore", ks, "-storepass", "android",
             "-alias", "androiddebugkey", "-keypass", "android",
             "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000",
             "-dname", "CN=Android Debug,O=Android,C=US"])
    return ks


def files_under(dirs, suffix):
    out = []
    for d in dirs:
        for root, _, names in os.walk(d):
            out += [os.path.join(root, n) for n in names if n.endswith(suffix)]
    return sorted(out)


def flavor_sources(g, flavor):
    """java dirs, res dirs and manifests for a flavor, lowest priority first."""
    def resolve(dirs):
        return [os.path.normpath(os.path.join(HERE, d)) for d in dirs]

    def srcset(name):
        return g["sourceSets"].get(name, "")

    main = srcset("main")
    java = resolve((source_dirs(main, "java") or ("=", ["src/main/java"]))[1])
    res = resolve((source_dirs(main, "res") or ("=", ["src/main/res"]))[1])
    flavor_res = []
    for name in (flavor, BUILD_TYPE):
        body = srcset(name)
        j = source_dirs(body, "java")
        if j:
            java = (java if j[0] == "+=" else []) + resolve(j[1])
        r = source_dirs(body, "res")
        if r:
            flavor_res += [d for d in resolve(r[1]) if d not in res]
    manifests = []
    for name in ("main", flavor, BUILD_TYPE):
        m = re.search(r"manifest\.srcFile\s*['\"]([^'\"]+)", srcset(name))
        path = os.path.join(HERE, m.group(1) if m
                            else "src/%s/AndroidManifest.xml" % name)
        if os.path.exists(path):
            manifests.append(path)
    jni_libs = []
    m = re.search(r"jniLibs\.srcDirs?\s*=?\s*(\[[^\]]*\]|['\"][^'\"]*['\"])", main)
    if m:
        jni_libs = [d for d in resolve(strings(m.group(1))) if os.path.isdir(d)]
    return ([d for d in java if os.path.isdir(d)],
            [d for d in res if os.path.isdir(d)],
            [d for d in flavor_res if os.path.isdir(d)],
            manifests, jni_libs)


def build_native(g, ndk, cfg, abi, jobs, cache):
    """ndk-build one ABI as AGP does; identical builds are shared."""
    args = ["APP_ABI=%s" % abi, "NDK_ALL_ABIS=%s" % abi, "NDK_DEBUG=1",
            "APP_PLATFORM=android-%s" % cfg["minSdkVersion"]] + cfg.get("ndkArgs", [])
    ident = "|".join(args)
    if ident in cache:
        return cache[ident]
    out = os.path.join(BUILD, "native", "%d" % len(cache))
    script = os.path.normpath(os.path.join(HERE, g["ndkBuildPath"]))
    app_mk = os.path.join(os.path.dirname(script), "Application.mk")
    cmd = [os.path.join(ndk, "ndk-build"), "-j%d" % jobs,
           "NDK_PROJECT_PATH=null", "APP_BUILD_SCRIPT=%s" % script,
           "NDK_OUT=%s" % os.path.join(out, "obj"),
           "NDK_LIBS_OUT=%s" % os.path.join(out, "lib")] + args
    if os.path.exists(app_mk):
        cmd.insert(3, "NDK_APPLICATION_MK=%s" % app_mk)
    run(cmd)
    libs = os.path.join(out, "lib", abi)
    cache[ident] = libs
    return libs


def build_config(g, cfg, flavor, application_id, version_code, version_name, out):
    pkg = g["namespace"]
    d = os.path.join(out, *pkg.split("."))
    os.makedirs(d, exist_ok=True)
    fields = [
        ("boolean", "DEBUG", 'Boolean.parseBoolean("true")'),
        ("String", "APPLICATION_ID", '"%s"' % application_id),
        ("String", "BUILD_TYPE", '"%s"' % BUILD_TYPE),
        ("String", "FLAVOR", '"%s"' % flavor),
        ("int", "VERSION_CODE", str(version_code)),
        ("String", "VERSION_NAME", '"%s"' % version_name),
    ]
    custom = {}
    for f in g["default"]["buildConfigFields"] + cfg["buildConfigFields"]:
        custom[f[1]] = f  # the flavor's own value wins
    fields += list(custom.values())
    with open(os.path.join(d, "BuildConfig.java"), "w") as f:
        f.write("/* Generated by build_apk.py */\npackage %s;\n\n" % pkg)
        f.write("public final class BuildConfig {\n")
        for t, n, v in fields:
            f.write("  public static final %s %s = %s;\n" % (t, n, v))
        f.write("}\n")


def add_gamepad_profiles(apk, work):
    """Use the same Java source launcher and profile precedence as Gradle."""
    source = os.path.join(HERE, "assets", "autoconfig", "android")
    if not os.path.isdir(source):
        source = os.path.join(HERE, "../../../media/autoconfig/android")
    if not os.path.isdir(source):
        return
    output = os.path.join(work, "gamepadResources")
    run(["java", os.path.join(HERE, "PackGamepadProfiles.java"), source, output])
    for name in sorted(os.listdir(output)):
        apk.write(os.path.join(output, name), name)


def build_flavor(g, flavor, sdk, bt, jar, ndk, jobs, native_cache):
    cfg = dict(g["default"])
    own = g["flavors"][flavor]
    for k, v in own.items():
        if k in ("resValues", "buildConfigFields"):
            continue
        cfg[k] = v
    cfg["resValues"] = g["default"]["resValues"] + own["resValues"]
    cfg["buildConfigFields"] = own["buildConfigFields"]
    application_id = g["namespace"] + cfg.get("applicationIdSuffix", "")
    manifest = os.path.join(HERE, "AndroidManifest.xml")
    version_code = int(time.time())
    version_name = manifest_attr(manifest, "versionName") + "_GIT"
    work = os.path.join(BUILD, "work", flavor)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)

    java, res, flavor_res, manifests, jni_libs = flavor_sources(g, flavor)

    # Native libraries, every ABI the flavor takes
    abis = cfg.get("abiFilters")
    if not abis:  # the ABIs the NDK builds by default, as AGP takes them
        meta = json.load(open(os.path.join(ndk, "meta", "abis.json")))
        abis = [a for a in sorted(meta) if meta[a].get("default")
                and not meta[a].get("deprecated")]
    libs = {abi: build_native(g, ndk, cfg, abi, jobs, native_cache) for abi in abis}

    # Manifest: main, the flavor's and the build type's, merged
    merged = os.path.join(work, "AndroidManifest.xml")
    merged_manifest(manifests, g["namespace"], application_id, merged)

    # Resources: generated values lowest, then main, then the flavor's
    gen_res = os.path.join(work, "generated-res", "values")
    os.makedirs(gen_res)
    with open(os.path.join(gen_res, "gradleResValues.xml"), "w") as f:
        f.write('<?xml version="1.0" encoding="utf-8"?>\n<resources>\n')
        seen = {}
        for t, n, v in cfg["resValues"]:
            seen[(t, n)] = v
        for (t, n), v in seen.items():
            f.write('    <%s name="%s">%s</%s>\n' % (t, n, v, t))
        f.write("</resources>\n")
    flats = []
    for i, d in enumerate([os.path.dirname(gen_res)] + res + flavor_res):
        z = os.path.join(work, "res%d.zip" % i)
        run([os.path.join(bt, "aapt2"), "compile", "--dir", d, "-o", z])
        flats.append(z)
    gen = os.path.join(work, "gen")
    res_apk = os.path.join(work, "resources.ap_")
    link = [os.path.join(bt, "aapt2"), "link", "-I", jar,
            "--manifest", merged, "-o", res_apk, "--java", gen,
            "--custom-package", g["namespace"],
            "--rename-manifest-package", application_id,
            "--min-sdk-version", cfg["minSdkVersion"],
            "--target-sdk-version", cfg["targetSdkVersion"],
            "--version-code", str(version_code),
            "--version-name", version_name, "--replace-version",
            "--debug-mode", "--auto-add-overlay", flats[0]]
    for z in flats[1:]:
        link += ["-R", z]
    run(link)

    # Java: the flavor's sources, R and BuildConfig, against android.jar
    build_config(g, cfg, flavor, application_id, version_code, version_name, gen)
    classes = os.path.join(work, "classes")
    os.makedirs(classes)
    sources = files_under(java + [gen], ".java")
    argfile = os.path.join(work, "sources.txt")
    with open(argfile, "w") as f:
        f.write("\n".join('"%s"' % s for s in sources))
    run(["javac", "-source", "8", "-target", "8", "-Xlint:-options",
         "-encoding", "UTF-8", "-nowarn", "-bootclasspath", jar,
         "-d", classes, "@" + argfile])
    dex = os.path.join(work, "dex")
    os.makedirs(dex)
    run([os.path.join(bt, "d8"), "--debug", "--min-api", cfg["minSdkVersion"],
         "--lib", jar, "--output", dex] + files_under([classes], ".class"))

    # Package: resources, dex, stripped native libraries
    unsigned = os.path.join(work, "unaligned.apk")
    shutil.copy(res_apk, unsigned)
    strip = os.path.join(ndk, "toolchains", "llvm", "prebuilt",
                         "linux-x86_64", "bin", "llvm-strip")
    with zipfile.ZipFile(unsigned, "a", zipfile.ZIP_DEFLATED) as z:
        add_gamepad_profiles(z, work)
        for name in sorted(os.listdir(dex)):
            z.write(os.path.join(dex, name), name)
        for abi in abis:
            dirs = [libs[abi]] + [os.path.join(d, abi) for d in jni_libs]
            for lib in files_under([d for d in dirs if os.path.isdir(d)], ".so"):
                stripped = os.path.join(work, "strip", abi, os.path.basename(lib))
                os.makedirs(os.path.dirname(stripped), exist_ok=True)
                run([strip, "--strip-unneeded", "-o", stripped, lib])
                z.write(stripped, "lib/%s/%s" % (abi, os.path.basename(lib)))
    aligned = os.path.join(work, "aligned.apk")
    run([os.path.join(bt, "zipalign"), "-f", "-P", "16", "4", unsigned, aligned])
    out_dir = os.path.join(BUILD, "outputs", "apk", flavor, BUILD_TYPE)
    os.makedirs(out_dir, exist_ok=True)
    apk = os.path.join(out_dir, "phoenix-%s-%s.apk" % (flavor, BUILD_TYPE))
    ks = debug_keystore()
    run([os.path.join(bt, "apksigner"), "sign", "--ks", ks,
         "--ks-pass", "pass:android", "--key-pass", "pass:android",
         "--ks-key-alias", "androiddebugkey",
         "--min-sdk-version", cfg["minSdkVersion"], "--out", apk, aligned])
    run([os.path.join(bt, "apksigner"), "verify", apk])
    print("built %s" % os.path.relpath(apk, HERE), flush=True)


def main():
    g = read_gradle()
    sdk, bt, jar, ndk = sdk_paths(g)
    wanted = sys.argv[1:] or [f for f in g["flavors"] if f not in g["maven"]]
    for f in wanted:
        if f not in g["flavors"]:
            die("no flavor %s in build.gradle" % f)
        if f in g["maven"]:
            die("flavor %s takes Maven dependencies; build it with Gradle" % f)
    skipped = [f for f in g["flavors"] if f not in wanted]
    if skipped:
        print("skipping %s (Maven dependencies)" % ", ".join(skipped))
    jobs = native_jobs()
    print("native jobs: %d" % jobs, flush=True)
    cache = {}
    for f in wanted:
        build_flavor(g, f, sdk, bt, jar, ndk, jobs, cache)


if __name__ == "__main__":
    main()
