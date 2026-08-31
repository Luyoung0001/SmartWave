#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo_dir=$(cd -- "${script_dir}/.." && pwd)
output_dir="${repo_dir}/tests/generated/fst-bench"
obj_dir="${output_dir}/obj_dir-fst-wide"
wavegen="${obj_dir}/fst_wavegen"
build_stamp="${output_dir}/wavegen.stamp"
smartwave_bin=${SMARTWAVE_BIN:-"${repo_dir}/build/smartwave"}
runs=${SMARTWAVE_BENCH_RUNS:-3}

for tool in verilator cc ar jq /usr/bin/time; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "missing required tool: ${tool}" >&2
        exit 1
    fi
done

if [[ ! -x "${smartwave_bin}" ]]; then
    echo "SmartWave binary not found: ${smartwave_bin}" >&2
    echo "Build it first with: cmake --build build" >&2
    exit 1
fi

if [[ ! "${runs}" =~ ^[0-9]+$ ]] || (( runs == 0 || runs % 2 == 0 )); then
    echo "SMARTWAVE_BENCH_RUNS must be a positive odd number" >&2
    exit 1
fi

mkdir -p "${output_dir}"

build_wavegen() {
    local lz4_object="${output_dir}/lz4.o"
    local lz4_archive="${output_dir}/liblz4.a"

    cc -O3 -c "${repo_dir}/third_party/fst/lz4.c" -o "${lz4_object}"
    ar rcs "${lz4_archive}" "${lz4_object}"

    verilator \
        --binary \
        --timing \
        --trace-fst \
        --trace-max-width 8192 \
        -O3 \
        -j 0 \
        --Mdir "${obj_dir}" \
        --top-module testbench \
        -o fst_wavegen \
        -CFLAGS "-I${repo_dir}/third_party/fst" \
        -LDFLAGS "-L${output_dir} -lz" \
        "${repo_dir}/tests/testbench.sv"
}

if [[ ! -x "${wavegen}" || ! -f "${build_stamp}" ||
      "${repo_dir}/tests/testbench.sv" -nt "${build_stamp}" ||
      "${repo_dir}/third_party/fst/lz4.c" -nt "${build_stamp}" ||
      "${BASH_SOURCE[0]}" -nt "${build_stamp}" ]]; then
    echo "Building local FST generator..."
    build_wavegen
    touch "${build_stamp}"
fi

declare -A cycles_by_size=(
    [1m]=22000
    [5m]=110000
    [10m]=220000
)

if (( $# == 0 )); then
    presets=(1m 5m 10m)
else
    presets=("$@")
fi

printf '%-8s %12s %12s %12s %14s\n' "preset" "file_bytes" "median_s" "median_rss" "change_count"
for preset in "${presets[@]}"; do
    if [[ -z "${cycles_by_size[${preset}]+x}" ]]; then
        echo "unknown preset '${preset}'; choose from: 1m 5m 10m" >&2
        exit 1
    fi

    cycles=${cycles_by_size[${preset}]}
    fst_file="${output_dir}/wave-${preset}.fst"
    info_file="${output_dir}/wave-${preset}.json"
    timing_file="${output_dir}/wave-${preset}.time"

    if [[ ! -f "${fst_file}" || "${build_stamp}" -nt "${fst_file}" ]]; then
        echo "Generating ${preset} FST (${cycles} cycles)..." >&2
        "${wavegen}" "+cycles=${cycles}" "+dump=${fst_file}" >/dev/null
    fi

    elapsed_samples=()
    rss_samples=()
    for ((run = 1; run <= runs; ++run)); do
        /usr/bin/time \
            -f '%e %M' \
            -o "${timing_file}" \
            "${smartwave_bin}" "${fst_file}" info >"${info_file}"
        read -r elapsed_s rss_kb <"${timing_file}"
        elapsed_samples+=("${elapsed_s}")
        rss_samples+=("${rss_kb}")
    done

    signal_count=$(jq -er '.signal_count' "${info_file}")
    if [[ "${signal_count}" != 16 ]]; then
        echo "unexpected waveform metadata in ${info_file}" >&2
        exit 1
    fi

    median_index=$((runs / 2 + 1))
    elapsed_s=$(printf '%s\n' "${elapsed_samples[@]}" | sort -n | sed -n "${median_index}p")
    rss_kb=$(printf '%s\n' "${rss_samples[@]}" | sort -n | sed -n "${median_index}p")
    file_bytes=$(stat -c '%s' "${fst_file}")
    change_count=$(jq -er '.change_count' "${info_file}")
    printf '%-8s %12s %12s %12s %14s\n' \
        "${preset}" "${file_bytes}" "${elapsed_s}" "${rss_kb}" "${change_count}"
done
