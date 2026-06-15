#!/usr/bin/env bash
# test_pcurl.sh - Automated integration tests

TESTS_DIR=$(dirname -- "$(readlink -f -- "${BASH_SOURCE}")")
PCURL_DIR=$(dirname "${TESTS_DIR}")
PCURL_BIN="./bin/pcurl"
if [ ! -f "${PCURL_BIN}" ]; then
    echo "pcurl binary not found in ${PCURL_BIN}"
    exit 1
fi

echo "Starting pcurl test suite..."
FAILURES=0

# Test 1: Missing URL argument (Should fail and return exit code 1)
echo -n "Test 1: Missing mandatory arguments... "
$PCURL_BIN -c 4 -o out.txt > /dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "PASS"
else
    echo "FAIL (Expected non-zero exit code)"
    FAILURES=$((FAILURES+1))
fi

# Test 2: Invalid negative chunks (Should fail)
echo -n "Test 2: Invalid chunks parameter (-c -5)... "
$PCURL_BIN -u "http://example.com" -c -5 > /dev/null 2>&1
if [ $? -ne 0 ]; then
    echo "PASS"
else
    echo "FAIL (Expected non-zero exit code)"
    FAILURES=$((FAILURES+1))
fi

# Test 3: Successful download of a 10MB test file
TEST_URL="https://proof.ovh.net/files/10Mb.dat"
TEST_OUT="test_10mb.dat"

echo -n "Test 3: Successful download and size verification (10MB)... "
rm -f "$TEST_OUT"
$PCURL_BIN -u "$TEST_URL" -o "$TEST_OUT" -c 4 -s > /dev/null 2>&1

if [ $? -eq 0 ] && [ -f "$TEST_OUT" ]; then
    # Cross-platform way to get file size (Linux 'stat -c%s', macOS 'stat -f%z')
    FILE_SIZE=$(stat -c%s "$TEST_OUT" 2>/dev/null || stat -f%z "$TEST_OUT" 2>/dev/null)
    
    if [ "$FILE_SIZE" -eq 10485760 ]; then
        echo "PASS"
    else
        echo "FAIL (Corrupted file, wrong size: $FILE_SIZE bytes)"
        FAILURES=$((FAILURES+1))
    fi
else
    echo "FAIL (Command failed or file not created)"
    FAILURES=$((FAILURES+1))
fi

# Cleanup
rm -f "$TEST_OUT"

# Final result
if [ $FAILURES -eq 0 ]; then
    echo "All tests passed successfully!"
    exit 0
else
    echo "ERROR: $FAILURES test(s) failed."
    exit 1
fi