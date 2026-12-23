#!/bin/sh
# -----------------------------------------------------------------------------
# File       : build.sh
# Project    : Simple GPU (vhdl-sgpu)
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-11-29
# Description: Build of sgpuGL, its tests and the OpenGL scenes.
#
#   sw/build.sh [host|arm|arm64] [target ...]
#     targets: lib xf (sgpu_xf_check, sgpu_xf_vec, sgpu_xf_hwvec)
#              gl (sgpugl_check, sgpugl_gears_ref, sgpugl_xf_check,
#              sgpugl_cache_check)
#              gltest (the OpenGL scenes with sgpuGL), gltest_mesa (the same scenes with the
#              EGL/GLES of the host), all (default: lib xf gl gltest)
#              check (host: sgpu_xf_check, mutations, sgpugl_check,
#              sgpugl_xf_check -n 100, both also with the raster fields,
#              sgpugl_cache_check)
#   Environment:
#     OUT     output directory (default: sw/build-sgpugl/<host|arm|arm64>)
#     CC      host compiler (default cc)
#     G       ARM compiler (default: arm-linux-gnueabihf-gcc or aarch64-linux-gnu-gcc, from the Vitis installation)
#     ARM_CPU CPU options of the board (default: Cortex-A9 with NEON, arm64: Cortex-A53)
#     R       ARM sysroot (optional, default: the sysroot of the compiler)
#     STATIC=1 static programs
#     NO_HW=1 build without the sw back end (SGPUGL_NO_HW)
#     NO_FLOAT=1 build without the float API (the scenes need it)
# -----------------------------------------------------------------------------
set -e
D=$(cd "$(dirname "$0")" && pwd)
MODE=${1:-host}
[ $# -gt 0 ] && shift
TARGETS=${*:-all}

DEFS="-DSGPUGL_FLOAT_API"
[ -n "$NO_FLOAT" ] && DEFS=""
[ -n "$NO_HW" ] && DEFS="$DEFS -DSGPUGL_NO_HW"
INC="-I$D/libsgpu -I$D/sgpugl -I$D/ext/khronos"
WARN="-Wall -Wextra"

case $MODE in
host)
    CCX=${CC:-cc}
    CFL="-std=c11 -O2 -ffp-contract=off $WARN"
    LDL="-lm -lpthread"
    ;;
arm)
    G=${G:-arm-linux-gnueabihf-gcc}
    ARM_CPU=${ARM_CPU:--mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard}
    CCX="$G"
    [ -n "$R" ] && CCX="$G --sysroot=$R -isystem $R/usr/include/arm-linux-gnueabihf -B$R/usr/lib/arm-linux-gnueabihf
        -L$R/usr/lib/arm-linux-gnueabihf -L$R/usr/lib/gcc/arm-linux-gnueabihf/13"
    CFL="-std=c11 -O3 $ARM_CPU -ffp-contract=off $WARN"
    LDL="-lm -lpthread"
    ;;
arm64)
    CCX=${G:-aarch64-linux-gnu-gcc}
    [ -n "$R" ] && CCX="$CCX --sysroot=$R"
    CFL="-std=c11 -O3 ${ARM_CPU:--mcpu=cortex-a53} -ffp-contract=off $WARN"
    LDL="-lm -lpthread"
    ;;
*)
    echo "usage: build.sh [host|arm|arm64] [lib|xf|gl|gltest|perf|gltest_mesa|check|all ...]" >&2
    exit 1
    ;;
esac

[ -n "$STATIC" ] && LDL="$LDL -static"
OUT=${OUT:-$D/build-sgpugl/$MODE}
mkdir -p "$OUT/obj"

LIBSRC="libsgpu/sgpu_xf.c libsgpu/sgpu_tri.c libsgpu/sgpu_ref.c
        sgpugl/gl_matrix.c sgpugl/gl_state.c sgpugl/gl_light.c sgpugl/gl_clip.c sgpugl/gl_draw.c
        sgpugl/gl_float.c sgpugl/gl_backend.c sgpugl/gl_backend_sw.c sgpugl/gl_backend_hw.c sgpugl/sgpu_egl.c"

lib() {
    OBJS=""
    for f in $LIBSRC; do
        o="$OUT/obj/$(basename "$f" .c).o"
        $CCX $CFL $DEFS $INC -c "$D/$f" -o "$o"
        OBJS="$OBJS $o"
    done
    rm -f "$OUT/libsgpugl.a"
    ar rcs "$OUT/libsgpugl.a" $OBJS
    echo "built $OUT/libsgpugl.a"
}

prog() {   # prog <name> <source> [extra objects or flags]
    n=$1 src=$2
    shift 2
    $CCX $CFL $DEFS $INC "$D/$src" "$@" $LDL -o "$OUT/$n"
    echo "built $OUT/$n"
}

xf() {
    prog sgpu_xf_check tools/sgpu_xf_check.c "$D/libsgpu/sgpu_xf.c"
    prog sgpu_xf_vec tools/sgpu_xf_vec.c "$D/libsgpu/sgpu_xf.c"
    prog sgpu_xf_hwvec tools/sgpu_xf_hwvec.c "$D/libsgpu/sgpu_xf.c"
}

gl() {
    [ -f "$OUT/libsgpugl.a" ] || lib
    prog sgpugl_check tools/sgpugl_check.c "$OUT/libsgpugl.a"
    prog sgpugl_instance_check tools/sgpugl_instance_check.c "$OUT/libsgpugl.a"
    prog sgpugl_xf_check tools/sgpugl_xf_check.c "$OUT/libsgpugl.a"
    prog sgpugl_cache_check tools/sgpugl_cache_check.c "$OUT/libsgpugl.a"
}

# pure OpenGL ES 1.1 test scenes (sw/gltests) against sgpuGL; GLSHOW: the show scenes (gl_show.h)
GLSHOW="space crystal clock race voxel"
GLTESTS=""
for n in forest lights blend features torus $GLSHOW; do
    GLTESTS="$GLTESTS $D/gltests/gl_$n.c"
done
gltest() {
    [ -f "$OUT/libsgpugl.a" ] || lib
    prog sgpu_gltest gltests/sgpu_gltest.c $GLTESTS "$D/tools/sgpu_scene_gl.c" "$OUT/libsgpugl.a" -I"$D/gltests" -I"$D/tools"
}

# peak rates on the board: fill rate, triangles, lights (doc/PERFORMANCE.md)
perf() {
    [ -f "$OUT/libsgpugl.a" ] || lib
    prog sgpu_perf tools/sgpu_perf.c "$OUT/libsgpugl.a" -I"$D/gltests"
}

check() {
    lib   # the checks link libsgpugl.a: build it from the current sources
    xf
    "$OUT/sgpu_xf_check" -w 32
    "$OUT/sgpu_xf_check" -w 25
    # mutations: each mutated model must fail
    for m in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17; do
        $CCX $CFL -DSGPU_XF_MUTATION=$m $INC "$D/tools/sgpu_xf_check.c" "$D/libsgpu/sgpu_xf.c" $LDL \
            -o "$OUT/sgpu_xf_check_m$m"
        if "$OUT/sgpu_xf_check_m$m" -n 200000 > "$OUT/mut$m.log" 2>&1; then
            echo "mutation $m: NOT FOUND" >&2
            exit 1
        fi
        echo "mutation $m: found"
    done
    gl
    "$OUT/sgpugl_check"
    "$OUT/sgpugl_instance_check"
    "$OUT/sgpugl_xf_check" -n 100
    # indices in buffer objects, used by several draw calls
    XF_EBO=1 "$OUT/sgpugl_xf_check" -n 100
    # raster fields in TRI (SGPU_CAPS3_RASTER) and in the transform unit (SGPU_CAPS3_XF_RASTER), its fog (_XF_FOG, _XF_FOG_EXP)
    SGPU_CHECK_CAPS3=0x00040003 "$OUT/sgpugl_check"
    # and with packed triangles in the list of the CPU (SGPU_CAPS3_PACK_TRI)
    SGPU_CHECK_CAPS3=0x01040003 "$OUT/sgpugl_check"
    XF_RASTER=1 XF_FOG=1 SGPU_CAPS2=0xCBD5D820 SGPU_CAPS3=0x003E868F "$OUT/sgpugl_xf_check" -n 40
    # the same with packed triangles in the sorted list (SGPU_CAPS3_PACK_TRI)
    XF_RASTER=1 XF_FOG=1 SGPU_CAPS2=0xCBD5D820 SGPU_CAPS3=0x013E868F "$OUT/sgpugl_xf_check" -n 40
    # and with copy descriptors for the entries of the CPU (SGPU_CAPS3_XF_COPY)
    XF_RASTER=1 XF_FOG=1 SGPU_CAPS2=0xCBD5D820 SGPU_CAPS3=0x093E868F "$OUT/sgpugl_xf_check" -n 40
    # the records that stay over frames: each way to change their sources, also with a record ring that is too small, with
    # one thread, and with the options of the Zybo bitstream
    ZC="SGPU_REF_SIZE=640x360 SGPU_CAPS=0x0800e8df SGPU_CAPS2=0xfbf5d820 SGPU_CAPS3=0x3FFE8007"
    env $ZC "$OUT/sgpugl_cache_check"
    env $ZC SGPU_XF_CACHE_BYTES=700000 "$OUT/sgpugl_cache_check"
    env $ZC SGPU_THREADS=1 "$OUT/sgpugl_cache_check"
    prog sgpu_math_check tools/sgpu_math_check.c "$D/libsgpu/sgpu_xf.c"
    "$OUT/sgpu_math_check"
}

for t in $TARGETS; do
    case $t in
    lib) lib ;;
    xf) xf ;;
    gl) gl ;;
    gltest) gltest ;;
    perf) perf ;;
    gltest_mesa)
        [ "$MODE" = host ] || { echo "gltest_mesa requires the host build" >&2; exit 1; }
        prog sgpu_gltest_mesa gltests/sgpu_gltest.c $GLTESTS -I"$D/gltests" -DSGPU_SYSTEM_GLES -lEGL -lGLESv1_CM
        ;;
    check) check ;;
    all) lib; xf; gl; gltest; perf ;;
    *) echo "build.sh: unknown target $t" >&2; exit 1 ;;
    esac
done
