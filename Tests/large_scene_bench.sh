#!/usr/bin/env bash
# Large-scene visibility and lighting benchmark: ZaminBench --large-scene (Tests/LargeSceneBench.cpp) - the stress
# sample's city (Projects/NightCity: 16 x 16 blocks, 2048 street lamps and neon spots) on a fast fly-through: clustered
# lights and occlusion culling against occlusion culling off, 256 lights in one cluster (a plain loop) and 32 lights.
# Frame time (CPU and with glFinish), the cluster build and the occlusion pyramid's time, draw calls, culled meshes. A
# GL context is needed: under xvfb (a fixed 1600x900x24 screen) when there is no display, and always with Mesa's
# software rasteriser (llvmpipe) - so the numbers compare between machines and with docs/Benchmarks.md; they are NOT
# a physical GPU's (ZAMIN_RENDER_BENCH_GPU=1 for the real one).
#   Tests/large_scene_bench.sh                     every case, 16 x 16 blocks, 2048 lights, 120 frames, 1280x720
#   Tests/large_scene_bench.sh --blocks 8 --lights 512 --frames 20
#   Tests/large_scene_bench.sh --case noocclusion  only the cases whose name has this
#   Tests/large_scene_bench.sh --shots DIR         each case's last frame as a PNG
#   Tests/large_scene_bench.sh --compare           compare with Tests/Baselines/large-scene-<build type>.json (bench_compare.py)
#   ZAMIN_BUILD_DIR=build-release Tests/large_scene_bench.sh    a Release build (the numbers that matter)
# The report: <build>/LargeSceneBench/large-scene-bench.json (--out DIR for another folder). Exit code: 0 when every
# case ran without dropped lights and occlusion culling culled, 1 otherwise, 2 when ZaminBench is missing.
set -uo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ZAMIN_BUILD_DIR:-$root/build}"
[[ "$build" != /* ]] && build="$root/$build"
bench="$build/bin/ZaminBench"
out="$build/LargeSceneBench"
compare=0
args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --out) out="$2"; shift 2 ;;
        --compare) compare=1; shift ;;
        -h|--help) sed -n '2,16p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) args+=("$1"); shift ;;
    esac
done
[[ "$out" != /* ]] && out="$PWD/$out"
if [[ ! -x "$bench" ]]; then
    echo "ZaminBench not found: $bench (first: cmake --build \"$build\" --target ZaminBench)" >&2
    exit 2
fi
mkdir -p "$out" || exit 2
[[ -z "${ZAMIN_RENDER_BENCH_GPU:-}" ]] && export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe
runner=()
if [[ -z "${DISPLAY:-}" ]]; then
    if ! command -v xvfb-run >/dev/null 2>&1; then
        echo "No display and xvfb-run was not found (apt install xvfb)" >&2
        exit 2
    fi
    runner=(xvfb-run -a -s "-screen 0 1600x900x24 -nolisten tcp")
fi
report="$out/large-scene-bench.json"
rm -f "$report"
home="${ZAMIN_BENCH_HOME:-$(mktemp -d)}"
HOME="$home" "${runner[@]}" "$bench" --large-scene --json "$report" "${args[@]}" 2>&1 \
    | sed 's/\x1b\[[0-9;]*m//g' | grep -vE '^\[[0-9:]+\] (ZAMIN|APP): |^ALSA|^Cannot connect|jack|Jack|XDG_RUNTIME_DIR'
code=${PIPESTATUS[0]}
[[ -z "${ZAMIN_BENCH_HOME:-}" ]] && rm -rf "$home"
if [[ $code -ne 0 || ! -f "$report" ]]; then
    echo "The large-scene benchmark failed (exit code $code)"
    exit 1
fi
if [[ $compare -eq 1 ]]; then
    type="$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['Build'].lower())" "$report")"
    python3 "$root/Tests/bench_compare.py" "$root/Tests/Baselines/large-scene-$type.json" "$report" || exit 1
fi
exit 0
