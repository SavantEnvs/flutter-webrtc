#!/usr/bin/env bash
# mayhem/build.sh — builds the fuzz harness(es) and the codec known-answer test.
# The fuzzed code is the vendored Flutter standard codec (linux/flutter/standard_codec.cc), the
# wire format of the FlutterWebRTC.Method platform channel; it is compiled with the sanitizers.
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${SRC:=/mayhem}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"
OUT="$SRC/mayhem/build"          # gitignored by mayhem/.gitignore
mkdir -p "$OUT"
INC=(-I"$SRC/linux/flutter/include" -I"$SRC/linux/flutter")
CXXSTD=(-std=c++17)

# 1) project code (sanitized + DWARF 3), harness, LSan-off hook.
#    UBSan's nonnull-attribute check is relaxed on the codec TU only (here and in step 4): ByteBufferStreamReader::ReadBytes
#    memcpy()s into vector.data() of an EMPTY typed list (nullptr, length 0) for every zero-length
#    Uint8List/Int32List/Float64List, which is benign and would stop the fuzzer on the first empty
#    list. ASan and the rest of UBSan stay on and halting.
RELAX=()
case " $SANITIZER_FLAGS " in *undefined*) RELAX=(-fno-sanitize=nonnull-attribute) ;; esac
$CXX "${CXXSTD[@]}" $SANITIZER_FLAGS ${RELAX[@]+"${RELAX[@]}"} $DEBUG_FLAGS -fsanitize=fuzzer-no-link "${INC[@]}" \
    -c "$SRC/linux/flutter/standard_codec.cc" -o "$OUT/standard_codec.o"
$CXX "${CXXSTD[@]}" $SANITIZER_FLAGS $DEBUG_FLAGS -fsanitize=fuzzer-no-link "${INC[@]}" \
    -c "$SRC/mayhem/harnesses/fuzz_standard_codec.cc" -o "$OUT/fuzz_standard_codec.o"
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$OUT/lsan_off.o"
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o "$OUT/standalone_main.o"

# 2) fuzzer + standalone reproducer
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE \
    "$OUT/fuzz_standard_codec.o" "$OUT/standard_codec.o" "$OUT/lsan_off.o" \
    -o "$SRC/fuzz_standard_codec"
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS \
    "$OUT/standalone_main.o" "$OUT/fuzz_standard_codec.o" "$OUT/standard_codec.o" "$OUT/lsan_off.o" \
    -o "$SRC/fuzz_standard_codec-standalone"

# 4) method-channel target: FlutterWebRTC::HandleMethodCall (common/cpp/src) behind the
#    "FlutterWebRTC.Method" channel (fuzz_method_channel, fuzz_sdp), linked against the prebuilt libwebrtc the Dockerfile fetched
#    (upstream's own download, third_party/libwebrtc_version.ini). Compiled like upstream's Linux
#    plugin (linux/CMakeLists.txt: C++17, RTC_DESKTOP_DEVICE, the vendored client wrapper), minus the
#    GTK embedder glue (core_implementations.cc / plugin_registrar.cc / flutter_webrtc_plugin.cc),
#    whose part the harness plays. UBSan's vptr check is relaxed for these objects only: they hold
#    and dynamic_cast objects created inside libwebrtc.so, which carries its own libc++ RTTI, and the
#    check's dynamic_cast through libstdc++ segfaults on them (seen at
#    FlutterWebRTCBase::EnsureWebRTCInitialized on every input).
: "${LIBWEBRTC_DIR:=/opt/libwebrtc/m150.7871.09}"
MC="$OUT/method_channel"; mkdir -p "$MC"
MC_FLAGS=(-std=c++17 -include cstdint -DRTC_DESKTOP_DEVICE -I"$SRC/mayhem/harnesses/stub"
          -I"$SRC/linux" -I"$SRC/linux/flutter/include" -I"$SRC/linux/flutter"
          -I"$SRC/common/cpp/include" -I"$LIBWEBRTC_DIR/include" -I"$SRC/third_party/svpng")
MC_RELAX=()
case " $SANITIZER_FLAGS " in *undefined*) MC_RELAX=(-fno-sanitize=vptr) ;; esac
MC_SRCS=("$SRC"/common/cpp/src/*.cc "$SRC/linux/loopback_capturer_factory.cc")
export MC_CXX="$CXX $SANITIZER_FLAGS ${MC_RELAX[*]} $DEBUG_FLAGS -fsanitize=fuzzer-no-link ${MC_FLAGS[*]}"
printf '%s\n' "${MC_SRCS[@]}" | xargs -P "$MAYHEM_JOBS" -I{} sh -c \
    '$MC_CXX -c "$1" -o "$2/$(basename "$1").o"' _ {} "$MC"
# the channel targets' copy of the codec gets the same nonnull-attribute relaxation as step 1
# (memcpy(nullptr, src, 0) for every empty typed list); it is the only TU that includes
# byte_buffer_streams.h, so the relaxation covers ByteBufferStreamReader::ReadBytes everywhere.
$MC_CXX ${RELAX[@]+"${RELAX[@]}"} -c "$SRC/linux/flutter/standard_codec.cc" -o "$MC/standard_codec.cc.o"
MC_OBJS=("$MC"/*.o)
# two harnesses share the channel fixture (mayhem/harnesses/channel_fixture.h)
for h in fuzz_method_channel fuzz_sdp; do
  $MC_CXX -c "$SRC/mayhem/harnesses/$h.cc" -o "$OUT/$h.o"
  $CXX $SANITIZER_FLAGS ${MC_RELAX[@]+"${MC_RELAX[@]}"} $DEBUG_FLAGS $LIB_FUZZING_ENGINE \
      "$OUT/$h.o" "${MC_OBJS[@]}" "$OUT/lsan_off.o" "$LIBWEBRTC_DIR/lib/libwebrtc.so" -lpthread \
      -Wl,-rpath,"$LIBWEBRTC_DIR/lib" -o "$SRC/$h"
  $CXX $SANITIZER_FLAGS ${MC_RELAX[@]+"${MC_RELAX[@]}"} $DEBUG_FLAGS \
      "$OUT/standalone_main.o" "$OUT/$h.o" "${MC_OBJS[@]}" "$OUT/lsan_off.o" \
      "$LIBWEBRTC_DIR/lib/libwebrtc.so" -lpthread -Wl,-rpath,"$LIBWEBRTC_DIR/lib" -o "$SRC/$h-standalone"
done

# 3) known-answer test with NORMAL flags (no sanitizers)
$CXX "${CXXSTD[@]}" -O1 $COVERAGE_FLAGS "${INC[@]}" \
    "$SRC/mayhem/tests/codec_test.cc" "$SRC/linux/flutter/standard_codec.cc" \
    -o "$OUT/codec_test"
