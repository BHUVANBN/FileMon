# FileMon Makefile
# Real-time File Monitoring and Recovery System

CC = gcc
CFLAGS = -std=c99 -Wall -Wextra -Werror -pedantic -O2 -g
LDFLAGS = -pthread
TARGET = filemon
SRCDIR = src
OBJDIR = obj
SOURCES = $(wildcard $(SRCDIR)/*.c)
OBJECTS = $(SOURCES:$(SRCDIR)/%.c=$(OBJDIR)/%.o)
DEPS = $(OBJECTS:.o=.d)

# Default target
all: $(TARGET)

# Create directories
$(OBJDIR):
	mkdir -p $(OBJDIR)

# Build the main executable
$(TARGET): $(OBJECTS) | $(OBJDIR)
	$(CC) $(OBJECTS) -o $@ $(LDFLAGS)
	@echo "Built $(TARGET) successfully"

# Compile source files
$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Include dependency files
-include $(DEPS)

# Clean build artifacts
clean:
	rm -rf $(OBJDIR) $(TARGET)
	@echo "Cleaned build artifacts"

# Install (optional)
install: $(TARGET)
	cp $(TARGET) /usr/local/bin/
	@echo "Installed $(TARGET) to /usr/local/bin/"

# Uninstall (optional)
uninstall:
	rm -f /usr/local/bin/$(TARGET)
	@echo "Uninstalled $(TARGET) from /usr/local/bin/"

# Run tests
test: $(TARGET)
	@echo "Running basic functionality tests..."
	./test_script.sh

# Memory leak check with valgrind
memcheck: $(TARGET)
	@echo "Running memory leak check with valgrind..."
	valgrind --leak-check=full --show-leak-kinds=all --track-origins=yes --verbose ./$(TARGET) --help

# Static analysis with cppcheck
static-analysis:
	@echo "Running static analysis with cppcheck..."
	cppcheck --enable=all --std=c99 $(SRCDIR)/

# Format code with clang-format
format:
	@echo "Formatting code with clang-format..."
	clang-format -i $(SRCDIR)/*.c $(SRCDIR)/*.h

# Debug build
debug: CFLAGS += -DDEBUG -O0
debug: $(TARGET)

# Release build
release: CFLAGS += -DNDEBUG -O3
release: clean $(TARGET)

# Check for required tools
check-tools:
	@which gcc > /dev/null || (echo "Error: gcc not found" && exit 1)
	@which valgrind > /dev/null || echo "Warning: valgrind not found (needed for memcheck)"
	@which cppcheck > /dev/null || echo "Warning: cppcheck not found (needed for static-analysis)"
	@which clang-format > /dev/null || echo "Warning: clang-format not found (needed for format)"
	@echo "All required tools are available"

# Show help
help:
	@echo "Available targets:"
	@echo "  all              - Build the project (default)"
	@echo "  clean            - Remove build artifacts"
	@echo "  install          - Install to /usr/local/bin"
	@echo "  uninstall        - Remove from /usr/local/bin"
	@echo "  test             - Run basic tests"
	@echo "  memcheck         - Run valgrind memory leak check"
	@echo "  static-analysis  - Run cppcheck static analysis"
	@echo "  format           - Format code with clang-format"
	@echo "  debug            - Build with debug symbols"
	@echo "  release          - Build optimized release version"
	@echo "  check-tools      - Check for required development tools"
	@echo "  help             - Show this help message"

# Phony targets
.PHONY: all clean install uninstall test memcheck static-analysis format debug release check-tools help

# Dependencies
$(OBJDIR)/main.o: $(SRCDIR)/main.c $(SRCDIR)/watcher.h $(SRCDIR)/logger.h $(SRCDIR)/backup.h $(SRCDIR)/utils.h
$(OBJDIR)/watcher.o: $(SRCDIR)/watcher.c $(SRCDIR)/watcher.h $(SRCDIR)/logger.h $(SRCDIR)/backup.h $(SRCDIR)/utils.h
$(OBJDIR)/logger.o: $(SRCDIR)/logger.c $(SRCDIR)/logger.h $(SRCDIR)/utils.h
$(OBJDIR)/backup.o: $(SRCDIR)/backup.c $(SRCDIR)/backup.h $(SRCDIR)/utils.h
$(OBJDIR)/utils.o: $(SRCDIR)/utils.c $(SRCDIR)/utils.h
