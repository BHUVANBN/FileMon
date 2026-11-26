# FileMon Makefile
# Real-time File Monitoring and Recovery System

CC ?= gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -pedantic -O2 -g
LDFLAGS = -pthread
LDLIBS = -lz -lm
PREFIX ?= /usr/local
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
	$(CC) $(OBJECTS) -o $@ $(LDFLAGS) $(LDLIBS)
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
	install -D -m 755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(TARGET)
	install -D -m 644 docs/filemon.1 $(DESTDIR)$(PREFIX)/share/man/man1/filemon.1
	install -D -m 644 contrib/config.example $(DESTDIR)$(PREFIX)/share/doc/filemon/config.example
	install -D -m 644 contrib/filemon.service $(DESTDIR)$(PREFIX)/share/doc/filemon/filemon.service
	install -D -m 644 contrib/filemon-system.service $(DESTDIR)$(PREFIX)/share/doc/filemon/filemon-system.service
	@echo "Installed $(TARGET) to $(DESTDIR)$(PREFIX)/bin/ (man page and examples under $(PREFIX)/share)"

# Uninstall (optional)
uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(TARGET) $(DESTDIR)$(PREFIX)/share/man/man1/filemon.1
	rm -rf $(DESTDIR)$(PREFIX)/share/doc/filemon
	@echo "Uninstalled $(TARGET) from $(DESTDIR)$(PREFIX)/bin/"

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
	cppcheck --error-exitcode=1 --enable=warning,performance,portability --std=c11 --inline-suppr --quiet $(SRCDIR)/

# Format code with clang-format
format:
	@echo "Formatting code with clang-format..."
	clang-format -i $(SRCDIR)/*.c $(SRCDIR)/*.h

# Debug build
debug: CFLAGS += -DDEBUG -O0
debug: $(TARGET)

# AddressSanitizer + UndefinedBehaviorSanitizer build (catches memory bugs)
asan: CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer -O1
asan: LDFLAGS += -fsanitize=address,undefined
asan: clean $(TARGET)

# ThreadSanitizer build (catches data races between threads)
tsan: CFLAGS += -fsanitize=thread -O1
tsan: LDFLAGS += -fsanitize=thread
tsan: clean $(TARGET)

# Release build
release: CFLAGS += -DNDEBUG -O3
release: clean $(TARGET)

# Check for required tools
check-tools:
	@which $(CC) > /dev/null || (echo "Error: $(CC) not found" && exit 1)
	@echo '#include <zlib.h>' | $(CC) -E - > /dev/null 2>&1 || (echo "Error: zlib headers not found (install zlib1g-dev / zlib-devel)" && exit 1)
	@which valgrind > /dev/null || echo "Warning: valgrind not found (needed for memcheck)"
	@which cppcheck > /dev/null || echo "Warning: cppcheck not found (needed for static-analysis)"
	@which clang-format > /dev/null || echo "Warning: clang-format not found (needed for format)"
	@echo "All required tools are available"

# Show help
help:
	@echo "Available targets:"
	@echo "  all              - Build the project (default)"
	@echo "  clean            - Remove build artifacts"
	@echo "  install          - Install binary, man page and examples (PREFIX=$(PREFIX))"
	@echo "  uninstall        - Remove what install added"
	@echo "  test             - Run the test suite"
	@echo "  memcheck         - Run valgrind memory leak check"
	@echo "  static-analysis  - Run cppcheck static analysis"
	@echo "  format           - Format code with clang-format"
	@echo "  debug            - Build with debug symbols"
	@echo "  asan             - Build with Address/UB sanitizers"
	@echo "  tsan             - Build with Thread sanitizer"
	@echo "  release          - Build optimized release version"
	@echo "  check-tools      - Check for required development tools"
	@echo "  help             - Show this help message"

# Phony targets
.PHONY: all clean install uninstall test memcheck static-analysis format debug asan tsan release check-tools help

