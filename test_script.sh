#!/bin/bash

# FileMon Test Script
# Tests basic functionality of the FileMon system

set -e

echo "=========================================="
echo "FileMon Test Suite"
echo "=========================================="

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# Test directories
TEST_DIR="./test_monitor"
TEST_FILE="$TEST_DIR/test_file.txt"

# Function to print colored output
print_status() {
    echo -e "${GREEN}[PASS]${NC} $1"
}

print_error() {
    echo -e "${RED}[FAIL]${NC} $1"
}

print_info() {
    echo -e "${YELLOW}[INFO]${NC} $1"
}

# Cleanup function
cleanup() {
    print_info "Cleaning up test environment..."
    
    # Stop filemon if running
    if ./filemon status > /dev/null 2>&1; then
        ./filemon stop > /dev/null 2>&1 || true
    fi
    
    # Remove test directory
    rm -rf "$TEST_DIR"
    
    # Clean logs and backups
    rm -rf logs/*
    rm -rf backup/*
    rm -f /tmp/filemon.pid
}

# Setup test environment
setup() {
    print_info "Setting up test environment..."
    
    # Build the project
    if ! make clean > /dev/null 2>&1; then
        print_error "Failed to clean project"
        exit 1
    fi
    
    if ! make > /dev/null 2>&1; then
        print_error "Failed to build project"
        exit 1
    fi
    
    # Create test directory
    mkdir -p "$TEST_DIR"
    
    # Ensure filemon is not running
    if ./filemon status > /dev/null 2>&1; then
        ./filemon stop > /dev/null 2>&1 || true
        sleep 1
    fi
}

# Test 1: Help command
test_help() {
    print_info "Testing help command..."
    
    if ./filemon --help > /dev/null 2>&1; then
        print_status "Help command works"
    else
        print_error "Help command failed"
        return 1
    fi
}

# Test 2: Status command when not running
test_status_not_running() {
    print_info "Testing status command when not running..."
    
    output=$(./filemon status 2>&1)
    if echo "$output" | grep -q "FileMon is not running"; then
        print_status "Status command works when not running"
    else
        print_error "Status command failed when not running"
        return 1
    fi
}

# Test 3: Start monitoring
test_start_monitoring() {
    print_info "Testing start monitoring..."
    
    # Start filemon in background
    ./filemon start "$TEST_DIR" &
    FILEMON_PID=$!
    
    # Give it time to start
    sleep 2
    
    # Check if it's running
    if ./filemon status > /dev/null 2>&1; then
        print_status "FileMon started successfully"
    else
        print_error "FileMon failed to start"
        return 1
    fi
}

# Test 4: File creation detection
test_file_creation() {
    print_info "Testing file creation detection..."
    
    # Create a test file
    echo "Hello, FileMon!" > "$TEST_FILE"
    
    # Give it time to detect
    sleep 1
    
    # Check if backup was created
    if [ "$(ls -A backup/)" ]; then
        print_status "File creation detected and backup created"
    else
        print_error "File creation not detected or backup not created"
        return 1
    fi
}

# Test 5: File modification detection
test_file_modification() {
    print_info "Testing file modification detection..."
    
    # Modify the test file
    echo "Modified content" >> "$TEST_FILE"
    
    # Give it time to detect
    sleep 1
    
    # Check log for MODIFY event
    if grep -q "MODIFY" logs/filemon.log 2>/dev/null; then
        print_status "File modification detected"
    else
        print_error "File modification not detected"
        return 1
    fi
}

# Test 6: File deletion detection
test_file_deletion() {
    print_info "Testing file deletion detection..."
    
    # Delete the test file
    rm "$TEST_FILE"
    
    # Give it time to detect
    sleep 1
    
    # Check log for DELETE event
    if grep -q "DELETE" logs/filemon.log 2>/dev/null; then
        print_status "File deletion detected"
    else
        print_error "File deletion not detected"
        return 1
    fi
}

# Test 7: List backups
test_list_backups() {
    print_info "Testing list backups command..."
    
    output=$(./filemon list-backups 2>&1)
    if echo "$output" | grep -q "Available backup files"; then
        print_status "List backups command works"
    else
        print_error "List backups command failed"
        return 1
    fi
}

# Test 8: File recovery
test_file_recovery() {
    print_info "Testing file recovery..."
    
    # Find a backup file
    backup_file=$(ls backup/ | head -n 1)
    
    if [ -n "$backup_file" ]; then
        # Recover the file
        if ./filemon recover "$backup_file" > /dev/null 2>&1; then
            print_status "File recovery works"
        else
            print_error "File recovery failed"
            return 1
        fi
    else
        print_error "No backup file found for recovery test"
        return 1
    fi
}

# Test 9: Stop monitoring
test_stop_monitoring() {
    print_info "Testing stop monitoring..."
    
    # Stop filemon
    if ./filemon stop > /dev/null 2>&1; then
        print_status "FileMon stopped successfully"
    else
        print_error "FileMon failed to stop"
        return 1
    fi
    
    # Give it time to stop
    sleep 1
    
    # Verify it's not running
    if ! ./filemon status > /dev/null 2>&1; then
        print_status "FileMon verification: not running"
    else
        print_error "FileMon still running after stop"
        return 1
    fi
}

# Test 10: Error handling
test_error_handling() {
    print_info "Testing error handling..."
    
    # Test starting with invalid directory
    if ! ./filemon start "/nonexistent/directory" > /dev/null 2>&1; then
        print_status "Error handling works for invalid directory"
    else
        print_error "Error handling failed for invalid directory"
        return 1
    fi
    
    # Test recovering nonexistent file
    if ! ./filemon recover "nonexistent_backup" > /dev/null 2>&1; then
        print_status "Error handling works for nonexistent backup"
    else
        print_error "Error handling failed for nonexistent backup"
        return 1
    fi
}

# Main test execution
main() {
    echo "Starting FileMon test suite..."
    echo ""
    
    # Setup
    setup
    
    # Run tests
    test_help || exit 1
    test_status_not_running || exit 1
    test_start_monitoring || exit 1
    test_file_creation || exit 1
    test_file_modification || exit 1
    test_file_deletion || exit 1
    test_list_backups || exit 1
    test_file_recovery || exit 1
    test_stop_monitoring || exit 1
    test_error_handling || exit 1
    
    echo ""
    echo "=========================================="
    echo -e "${GREEN}All tests passed!${NC}"
    echo "=========================================="
}

# Cleanup on exit
trap cleanup EXIT

# Run main function
main
