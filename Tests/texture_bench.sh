#!/usr/bin/env bash
# Texture residency benchmark: ZaminBench --textures (Tests/TextureStreamingBench.cpp) - 32 textures of 1024 px (PNG
# and cooked BC1 mip chains) made into a temporary folder, laid out as a grid, a perspective camera flying over it and
# rising / falling so every texture is wanted at many mip levels: PNG sources within a 64 MiB budget (png), the BC1
# chains (bc1), a quarter of the budget (tight) and no budget at all (whole). Initial load time, frame time, the
# residency update's main-thread time, uploads per frame, peak resident bytes against the budget. A GL context is
# needed: under xvfb (a fixed 1600x900x24 screen) when there is no display, and always with Mesa's software rasteriser
# (llvmpipe) - so the numbers compare between machines and with docs/Benchmarks.md; they are NOT a physical GPU's.
#   Tests/texture_bench.sh                     every case, 32 textures of 1024 px, 300 frames, 1280x720
#   Tests/texture_bench.sh --count 16 --frames 120
#   Tests/texture_bench.sh --case bc1          only the cases whose name has this
#   Tests/texture_bench.sh --compare           compare with Tests/Baselines/textures-<build type>.json
#   ZAMIN_BUILD_DIR=build-release Tests/texture_bench.sh    a Release build (the numbers that matter)
# The report: <build>/TextureBench/textures-bench.json (--out DIR for another folder). Exit code: 0 when every
# case stayed within its budget and drew no texture without a resident mip, 1 otherwise, 2 when ZaminBench is missing.
set -uo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${ZAMIN_BUILD_DIR:-$root/build}"
[[ "$build" != /* ]] && build="$root/$build"
bench="$build/bin/ZaminBench"
out="$build/TextureBench"
compare=0
args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --out) out="$2"; shift 2 ;;
        --compare) compare=1; shift ;;
        -h|--help) sed -n '2,14p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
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
report="$out/textures-bench.json"
rm -f "$report"
home="${ZAMIN_BENCH_HOME:-$(mktemp -d)}"
HOME="$home" "${runner[@]}" "$bench" --textures --json "$report" "${args[@]}" 2>&1 \
    | sed 's/\x1b\[[0-9;]*m//g' | grep -vE '^\[[0-9:]+\] (ZAMIN|APP): |^ALSA|^Cannot connect|jack|Jack|XDG_RUNTIME_DIR'
code=${PIPESTATUS[0]}
[[ -z "${ZAMIN_BENCH_HOME:-}" ]] && rm -rf "$home"
if [[ $code -ne 0 || ! -f "$report" ]]; then
    echo "The texture residency benchmark failed (exit code $code)"
    exit 1
fi
if [[ $compare -eq 1 ]]; then
    type="$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['Build'].lower())" "$report")"
    python3 "$root/Tests/bench_compare.py" "$root/Tests/Baselines/textures-$type.json" "$report" || exit 1
fi
exit 0
