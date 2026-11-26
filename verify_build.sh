#!/bin/bash

echo "=========================================="
echo "FileMon Build Verification"
echo "=========================================="

# Check if binary exists
if [ -f "./filemon" ]; then
    echo "✓ Binary exists"
else
    echo "✗ Binary not found"
    exit 1
fi

# Check if binary is executable
if [ -x "./filemon" ]; then
    echo "✓ Binary is executable"
else
    echo "✗ Binary is not executable"
    exit 1
fi

# Test help command
echo "Testing help command..."
if ./filemon --help > /dev/null 2>&1; then
    echo "✓ Help command works"
else
    echo "✗ Help command failed"
    exit 1
fi

# Test status command
echo "Testing status command..."
./filemon status > /dev/null 2>&1
status_rc=$?
# 0 = running, 3 = not running; anything else is an error
if [ "$status_rc" -eq 0 ] || [ "$status_rc" -eq 3 ]; then
    echo "✓ Status command works"
else
    echo "✗ Status command failed"
    exit 1
fi

# Test invalid command
echo "Testing error handling..."
if ! ./filemon invalid_command > /dev/null 2>&1; then
    echo "✓ Error handling works"
else
    echo "✗ Error handling failed"
    exit 1
fi

# Check project structure
echo "Checking project structure..."
if [ -d "src" ] && [ -f "Makefile" ] && [ -f "README.md" ]; then
    echo "✓ Project structure is correct"
else
    echo "✗ Project structure is incomplete"
    exit 1
fi

# Check source files
required_files=("src/main.c" "src/watcher.c" "src/logger.c" "src/backup.c" "src/utils.c"
                "src/config.c" "src/detector.c" "src/procwatch.c" "src/sha256.c")
for file in "${required_files[@]}"; do
    if [ -f "$file" ]; then
        echo "✓ $file exists"
    else
        echo "✗ $file missing"
        exit 1
    fi
done

# Check header files
header_files=("src/watcher.h" "src/logger.h" "src/backup.h" "src/utils.h"
              "src/config.h" "src/detector.h" "src/procwatch.h" "src/sha256.h")
for file in "${header_files[@]}"; do
    if [ -f "$file" ]; then
        echo "✓ $file exists"
    else
        echo "✗ $file missing"
        exit 1
    fi
done

echo ""
echo "=========================================="
echo "✓ All verifications passed!"
echo "FileMon is ready for use"
echo "=========================================="

echo ""
echo "Quick start guide:"
echo "1. ./filemon start /path/to/directory"
echo "2. ./filemon status"
echo "3. ./filemon list"
echo "4. ./filemon recover <backup-name>"
echo "5. ./filemon stop"
echo "More: ./filemon --help, man -l docs/filemon.1, README.md"
