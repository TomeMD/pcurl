#!/usr/bin/env bash
# benchmark.sh - Performance comparison for pcurl

TESTS_DIR=$(dirname -- "$(readlink -f -- "${BASH_SOURCE}")")
PCURL_DIR=$(dirname "${TESTS_DIR}")
PCURL_BIN="${PCURL_DIR}/bin/pcurl"
if [ ! -f "${PCURL_BIN}" ]; then
    echo "pcurl binary not found in ${PCURL_BIN}"
    exit 1
fi

TEST_URL="https://proof.ovh.net/files/1Gb.dat"
OUTPUT_FILE="benchmark_test.dat"
COOLDOWN_TIME=60

echo "Running performance benchmarks. This may take several minutes..."
echo "Target URL: $TEST_URL"
echo ""

# Print Markdown table header
printf "| %-40s | %-15s |\n" "Configuration" "Time (s)"
printf "|------------------------------------------|-----------------|\n"

# Function to run command, measure time, and clean up
measure_time() {
    local CONFIG_NAME="$1"
    shift
    local CMD=("$@")
    
    # Remove file if exists
    rm -f "$OUTPUT_FILE"
    
    # Run command and capture only the real execution time
    local t
    t=$({ TIMEFORMAT="%R"; time "${CMD[@]}" >/dev/null 2>&1; } 2>&1)
    
    printf "| %-40s | %-15s |\n" "${CONFIG_NAME}" "${t}s"
    
    # Clean up after download
    rm -f "$OUTPUT_FILE"
}

# 1. Test curl (Single thread)
if command -v curl &> /dev/null; then
    measure_time "curl (single thread)" curl -s -o "$OUTPUT_FILE" "$TEST_URL"
    sleep "${COOLDOWN_TIME}" # Big sleep to cooldown server
else
    printf "| %-40s | %-15s |\n" "curl (single thread)" "Not installed"
fi

# 2. Test aria2c (Multiple configurations)
if command -v aria2c &> /dev/null; then
    for NUM_CONS in 1 2 4 8 16; do
        for ALLOC in falloc prealloc trunc; do
            measure_time "aria2c (${NUM_CONS} connections, ${ALLOC})" aria2c -q -x "${NUM_CONS}" -s "${NUM_CONS}" --file-allocation="${ALLOC}" -d . -o "${OUTPUT_FILE}" "${TEST_URL}"
            sleep "${COOLDOWN_TIME}" # Big sleep to cooldown server
        done
    done
else
    printf "| %-40s | %-15s |\n" "aria2c" "Not installed"
fi

# 3. Test pcurl (Scaling chunks based on CPU cores)
CORES=$(nproc)

# If the number of cores is greater than 16 (max aria2c connections), perform at least one test with 16 connections for a similar comparison
if [[ "${CORES}" -gt "16" ]]; then
    measure_time "pcurl (16 threads)" "${PCURL_BIN}" -u "${URL}" -o "${OUTPUT_FILE}" -c "16" -s
    sleep "${COOLDOWN_TIME}" # Big sleep to cooldown server
fi

for MULTIPLIER in 1 2 4 8 16; do
    CHUNKS=$(( CORES * MULTIPLIER ))
    measure_time "pcurl ($CHUNKS threads)" "${PCURL_BIN}" -u "${URL}" -o "${OUTPUT_FILE}" -c "${CHUNKS}" -s
    sleep "${COOLDOWN_TIME}" # Big sleep to cooldown server
done

echo ""
echo "Benchmark completed."