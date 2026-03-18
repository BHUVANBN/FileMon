# FileMon Technical Guide - Concepts & Implementation

## 📋 Table of Contents
1. [Project Overview](#project-overview)
2. [Core Linux Concepts](#core-linux-concepts)
3. [System Programming Concepts](#system-programming-concepts)
4. [Architecture & Design Patterns](#architecture--design-patterns)
5. [Detailed Code Analysis](#detailed-code-analysis)
6. [Memory Management](#memory-management)
7. [Concurrency & Threading](#concurrency--threading)
8. [Error Handling Strategies](#error-handling-strategies)
9. [Build System & Tooling](#build-system--tooling)

---

## 🎯 Project Overview

FileMon is a **production-quality Linux CLI tool** that demonstrates advanced systems programming concepts. It monitors filesystem events in real-time using the Linux `inotify` subsystem and provides automatic backup and recovery capabilities.

### Key Technical Achievements:
- **Kernel-Userspace Interaction** via inotify API
- **Multi-threaded Architecture** with thread-safe logging
- **Low-level File Operations** using direct syscalls
- **Signal Handling** for graceful shutdown
- **Memory Safety** with valgrind verification

---

## 🐧 Core Linux Concepts

### 1. inotify Subsystem

**Concept**: inotify is a Linux kernel subsystem that notifies filesystem events to applications.

**Why it's used**: Provides efficient, real-time filesystem monitoring without polling.

**Code Implementation**:
```c
// Initialize inotify instance
watcher->inotify_fd = inotify_init();
if (watcher->inotify_fd == -1) {
    perror("inotify_init");
    return WATCHER_INIT_FAILED;
}

// Add watch for specific events
uint32_t mask = IN_CREATE | IN_MODIFY | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO;
int wd = inotify_add_watch(watcher->inotify_fd, path, mask);
```

**Event Processing Loop**:
```c
// Block until events are available
ssize_t length = read(watcher->inotify_fd, buffer, EVENT_BUF_LEN);

// Process each event
struct inotify_event *event = (struct inotify_event *)&buffer[i];
filemon_event_type_t event_type = mask_to_event_type(event->mask);
```

**Kernel-Userspace Flow**:
```
Filesystem Event → Kernel inotify → Event Queue → Userspace read() → Application
```

### 2. File Descriptors

**Concept**: File descriptors are integer handles that represent open files, sockets, or I/O channels.

**Usage in FileMon**:
```c
// inotify file descriptor for event notification
int inotify_fd;

// File descriptors for low-level copy operations
int src_fd = open(src, O_RDONLY);
int dst_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);

// Read/write operations
ssize_t bytes_read = read(src_fd, buffer, sizeof(buffer));
ssize_t bytes_written = write(dst_fd, buffer, bytes_read);
```

### 3. Signal Handling

**Concept**: Signals are software interrupts delivered to processes.

**Implementation**:
```c
// Signal handler function
static void signal_handler(int signum) {
    switch (signum) {
        case SIGINT:
        case SIGTERM:
            shutdown_requested = 1;  // Atomic flag for thread safety
            break;
    }
}

// Setup signal handlers with sigaction
struct sigaction sa;
sa.sa_handler = signal_handler;
sigemptyset(&sa.sa_mask);
sa.sa_flags = 0;
sigaction(SIGINT, &sa, NULL);
```

**Signal Safety**: Uses only async-signal-safe operations in handlers.

---

## 💻 System Programming Concepts

### 1. System Calls vs Library Functions

**System Calls Used**:
```c
// File operations
open()      // Open file descriptors
read()      // Read from file descriptors
write()     // Write to file descriptors
close()     // Close file descriptors

// Directory operations
mkdir()     // Create directories
opendir()   // Open directory streams
readdir()   // Read directory entries

// Process operations
fork()      // Create child process (daemon mode)
getpid()    // Get process ID
getuid()    // Get user ID
kill()      // Send signals to processes

// Memory operations
malloc()    // Allocate memory
free()      // Free memory
```

**Why System Calls**: Direct kernel interaction for maximum control and efficiency.

### 2. File System Operations

**Low-level File Copy** (No system("cp")):
```c
static int copy_file_low_level(const char *src, const char *dst) {
    int src_fd = open(src, O_RDONLY);
    int dst_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    
    char buffer[4096];
    ssize_t bytes_read;
    
    while ((bytes_read = read(src_fd, buffer, sizeof(buffer))) > 0) {
        if (write(dst_fd, buffer, bytes_read) != bytes_read) {
            // Handle write error
            close(src_fd);
            close(dst_fd);
            return -1;
        }
    }
    
    close(src_fd);
    close(dst_fd);
    return 0;
}
```

**Directory Traversal**:
```c
DIR *dir = opendir(path);
struct dirent *entry;

while ((entry = readdir(dir)) != NULL) {
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
        continue;  // Skip . and .. directories
    }
    
    char full_path[MAX_PATH_LEN];
    snprintf(full_path, MAX_PATH_LEN, "%s/%s", path, entry->d_name);
    
    struct stat statbuf;
    if (stat(full_path, &statbuf) == 0 && S_ISDIR(statbuf.st_mode)) {
        // Recursively process subdirectory
        add_watch_recursive(watcher, full_path);
    }
}
```

### 3. Process Management

**Daemon Mode Implementation**:
```c
if (daemon_mode) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return EXIT_FAILURE;
    }
    
    if (pid > 0) {
        // Parent process exits
        printf("FileMon started in background (PID: %d)\n", pid);
        return EXIT_SUCCESS;
    }
    
    // Child process continues
    if (setsid() < 0) {
        perror("setsid");
        return EXIT_FAILURE;
    }
    
    // Detach from terminal
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
}
```

---

## 🏗️ Architecture & Design Patterns

### 1. Modular Architecture

**Separation of Concerns**:
```
main.c      → CLI interface, signal handling, process management
watcher.c   → inotify integration, event processing
logger.c    → Thread-safe logging queue
backup.c    → File backup and recovery operations
utils.c     → Common utility functions
```

**Header File Design**:
```c
// watcher.h - Public interface
typedef struct watcher watcher_t;
int watcher_init(watcher_t *watcher, logger_t *logger, const char *directory);
watcher_status_t watcher_start(watcher_t *watcher);
watcher_status_t watcher_stop(watcher_t *watcher);

// Private implementation hidden in watcher.c
```

### 2. Producer-Consumer Pattern

**Thread-Safe Logging Queue**:
```c
typedef struct log_node {
    log_entry_t entry;
    struct log_node *next;
} log_node_t;

typedef struct {
    log_node_t *head;
    log_node_t *tail;
    pthread_mutex_t mutex;    // Mutual exclusion
    pthread_cond_t cond;      // Condition variable for signaling
    bool shutdown;
    pthread_t worker_thread;
} logger_t;
```

**Producer (Main Thread)**:
```c
int logger_log_event(logger_t *logger, const log_entry_t *entry) {
    pthread_mutex_lock(&logger->mutex);
    
    // Add to queue
    log_node_t *new_node = safe_malloc(sizeof(log_node_t));
    // ... initialize node ...
    
    if (logger->tail == NULL) {
        logger->head = new_node;
        logger->tail = new_node;
    } else {
        logger->tail->next = new_node;
        logger->tail = new_node;
    }
    
    pthread_cond_signal(&logger->cond);  // Notify consumer
    pthread_mutex_unlock(&logger->mutex);
}
```

**Consumer (Logger Thread)**:
```c
void *logger_worker_thread(void *arg) {
    logger_t *logger = (logger_t *)arg;
    
    while (1) {
        pthread_mutex_lock(&logger->mutex);
        
        // Wait for items or shutdown signal
        while (logger->head == NULL && !logger->shutdown) {
            pthread_cond_wait(&logger->cond, &logger->mutex);
        }
        
        // Process queue items
        if (logger->head != NULL) {
            log_node_t *node = logger->head;
            logger->head = node->next;
            
            pthread_mutex_unlock(&logger->mutex);
            
            // Write to log file (outside critical section)
            write_log_entry(logger->log_file, &node->entry);
            
            // Clean up
            free(node);
        } else {
            pthread_mutex_unlock(&logger->mutex);
        }
    }
}
```

### 3. State Machine Pattern

**Watcher States**:
```c
typedef enum {
    WATCHER_SUCCESS = 0,
    WATCHER_ERROR = -1,
    WATCHER_INIT_FAILED = -2,
    WATCHER_ALREADY_RUNNING = -3,
    WATCHER_NOT_RUNNING = -4
} watcher_status_t;

// State transitions
watcher_status_t watcher_start(watcher_t *watcher) {
    if (watcher->running) {
        return WATCHER_ALREADY_RUNNING;  // Invalid transition
    }
    
    // Initialize and start
    watcher->running = true;
    return WATCHER_SUCCESS;
}
```

---

## 🔍 Detailed Code Analysis

### 1. Event Processing Pipeline

**Event Detection → Logging → Backup**:
```c
// 1. Event Detection (inotify)
struct inotify_event *event = (struct inotify_event *)&buffer[i];

// 2. Event Classification
filemon_event_type_t event_type = mask_to_event_type(event->mask);

// 3. Log Entry Creation
log_entry_t log_entry;
strncpy(log_entry.timestamp, get_timestamp(), TIMESTAMP_LEN - 1);
log_entry.pid = getpid();
log_entry.uid = getuid();
log_entry.event_type = event_type_to_string(event_type);
log_entry.file_path = full_path;

// 4. Queue for Logging
logger_log_event(watcher->logger, &log_entry);

// 5. Backup Creation (if needed)
if (event_type == EVENT_CREATE || event_type == EVENT_MODIFY) {
    if (!is_directory(full_path)) {
        backup_create_file(full_path, log_entry.pid, log_entry.uid);
    }
}
```

### 2. Memory Management Strategy

**Safe Allocation Pattern**:
```c
void *safe_malloc(size_t size) {
    void *ptr = malloc(size);
    if (ptr == NULL) {
        fprintf(stderr, "Fatal: malloc failed for %zu bytes\n", size);
        exit(EXIT_FAILURE);  // Fail fast for critical allocations
    }
    return ptr;
}

void *safe_realloc(void *ptr, size_t size) {
    void *new_ptr = realloc(ptr, size);
    if (new_ptr == NULL) {
        fprintf(stderr, "Fatal: realloc failed for %zu bytes\n", size);
        free(ptr);  // Clean up original pointer
        exit(EXIT_FAILURE);
    }
    return new_ptr;
}
```

**String Duplication with Error Handling**:
```c
char *safe_strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    
    char *dup = strdup(s);
    if (dup == NULL) {
        fprintf(stderr, "Fatal: strdup failed\n");
        exit(EXIT_FAILURE);
    }
    return dup;
}
```

### 3. Error Handling Framework

**Status Enumerations**:
```c
typedef enum {
    BACKUP_SUCCESS = 0,
    BACKUP_ERROR = -1,
    BACKUP_FILE_NOT_FOUND = -2,
    BACKUP_PERMISSION_DENIED = -3,
    BACKUP_DISK_FULL = -4
} backup_status_t;
```

**Consistent Error Propagation**:
```c
backup_status_t backup_create_file(const char *file_path, pid_t pid, uid_t uid) {
    if (file_path == NULL || !file_exists(file_path)) {
        return BACKUP_FILE_NOT_FOUND;
    }
    
    if (copy_file_low_level(file_path, backup_path) == -1) {
        if (errno == ENOSPC) {
            return BACKUP_DISK_FULL;
        } else if (errno == EACCES || errno == EPERM) {
            return BACKUP_PERMISSION_DENIED;
        }
        return BACKUP_ERROR;
    }
    
    return BACKUP_SUCCESS;
}
```

---

## 🧠 Memory Management

### 1. Dynamic Memory Usage

**Queue Node Management**:
```c
// Allocation
log_node_t *new_node = safe_malloc(sizeof(log_node_t));
new_node->entry.event_type = safe_strdup(entry->event_type);
new_node->entry.file_path = safe_strdup(entry->file_path);

// Deallocation
free((void*)node->entry.event_type);
free((void*)node->entry.file_path);
free(node);
```

**Buffer Management**:
```c
// Stack-allocated buffers for performance
char buffer[EVENT_BUF_LEN];           // inotify event buffer
char backup_path[MAX_PATH_LEN];       // Path construction
char timestamp[TIMESTAMP_LEN];        // Timestamp formatting
```

### 2. Memory Leak Prevention

**RAII-like Pattern**:
```c
void logger_destroy(logger_t *logger) {
    // Signal shutdown
    pthread_mutex_lock(&logger->mutex);
    logger->shutdown = true;
    pthread_cond_broadcast(&logger->cond);
    pthread_mutex_unlock(&logger->mutex);
    
    // Wait for thread completion
    pthread_join(logger->worker_thread, NULL);
    
    // Clean up remaining queue items
    log_node_t *current = logger->head;
    while (current != NULL) {
        log_node_t *next = current->next;
        free((void*)current->entry.event_type);
        free((void*)current->entry.file_path);
        free(current);
        current = next;
    }
    
    // Cleanup synchronization objects
    pthread_mutex_destroy(&logger->mutex);
    pthread_cond_destroy(&logger->cond);
}
```

---

## 🔄 Concurrency & Threading

### 1. Thread Design

**Two-Thread Architecture**:
```
Main Thread (Watcher Thread)
├── inotify event processing
├── backup operations
└── signal handling

Logger Thread (Worker Thread)
├── queue processing
├── file I/O operations
└── cleanup tasks
```

**Thread Creation**:
```c
// Logger thread
if (pthread_create(&logger->worker_thread, NULL, logger_worker_thread, logger) != 0) {
    perror("pthread_create");
    return LOG_ERROR;
}

// Watcher thread
if (pthread_create(&watcher->watcher_thread, NULL, watcher_thread_func, watcher) != 0) {
    perror("pthread_create");
    return WATCHER_ERROR;
}
```

### 2. Synchronization Primitives

**Mutex Protection**:
```c
pthread_mutex_lock(&logger->mutex);
// Critical section
if (logger->shutdown) {
    pthread_mutex_unlock(&logger->mutex);
    return LOG_ERROR;
}
// ... modify shared data ...
pthread_mutex_unlock(&logger->mutex);
```

**Condition Variables**:
```c
// Producer signals availability
pthread_cond_signal(&logger->cond);

// Consumer waits for data
while (logger->head == NULL && !logger->shutdown) {
    pthread_cond_wait(&logger->cond, &logger->mutex);
}
```

### 3. Atomic Operations

**Signal-Safe Flag**:
```c
static volatile sig_atomic_t shutdown_requested = 0;

// Signal handler (async-signal-safe)
static void signal_handler(int signum) {
    shutdown_requested = 1;  // Atomic assignment
}

// Main loop checks flag
while (!shutdown_requested) {
    sleep(1);
}
```

---

## ⚠️ Error Handling Strategies

### 1. Defensive Programming

**Input Validation**:
```c
int watcher_init(watcher_t *watcher, logger_t *logger, const char *directory) {
    if (watcher == NULL || logger == NULL || directory == NULL) {
        return WATCHER_ERROR;
    }
    
    if (!is_directory(directory)) {
        fprintf(stderr, "Directory %s does not exist or is not a directory\n", directory);
        return WATCHER_ERROR;
    }
    
    // ... continue with validated inputs ...
}
```

**Resource Cleanup on Error**:
```c
if (write_pid_file() == -1) {
    return EXIT_FAILURE;
}

if (setup_signal_handlers() == -1) {
    remove_pid_file();  // Cleanup before exit
    return EXIT_FAILURE;
}

if (logger_init(&global_logger, LOG_FILE) != LOG_SUCCESS) {
    remove_pid_file();
    return EXIT_FAILURE;
}
```

### 2. errno Usage

**System Call Error Reporting**:
```c
if (mkdir(path, 0755) == -1) {
    if (errno != EEXIST) {
        perror("mkdir");  // Prints: "mkdir: <error message>"
        return -1;
    }
}
```

**Custom Error Mapping**:
```c
if (copy_file_low_level(file_path, backup_path) == -1) {
    if (errno == ENOSPC) {
        return BACKUP_DISK_FULL;
    } else if (errno == EACCES || errno == EPERM) {
        return BACKUP_PERMISSION_DENIED;
    }
    return BACKUP_ERROR;
}
```

---

## 🔧 Build System & Tooling

### 1. Makefile Design

**Dependency Management**:
```makefile
# Automatic dependency generation
CFLAGS = -std=c99 -Wall -Wextra -Werror -pedantic -O2 -g -MMD -MP
OBJECTS = $(SOURCES:$(SRCDIR)/%.c=$(OBJDIR)/%.o)
DEPS = $(OBJECTS:.o=.d)

# Include dependency files
-include $(DEPS)
```

**Build Targets**:
```makefile
debug: CFLAGS += -DDEBUG -O0
debug: $(TARGET)

release: CFLAGS += -DNDEBUG -O3
release: clean $(TARGET)

memcheck: $(TARGET)
    valgrind --leak-check=full --show-leak-kinds=all ./$(TARGET) --help

static-analysis:
    cppcheck --enable=all --std=c99 $(SRCDIR)/
```

### 2. Compiler Flags

**Strict Compilation**:
```makefile
CFLAGS = -std=c99          # C99 standard
         -Wall             # All warnings
         -Wextra           # Extra warnings
         -Werror           # Treat warnings as errors
         -pedantic         # Strict ISO C compliance
         -O2               # Optimization level 2
         -g                # Debug information
         -MMD -MP          # Dependency generation
```

### 3. Testing Framework

**Automated Test Script**:
```bash
test_start_monitoring() {
    ./filemon start "$TEST_DIR" &
    FILEMON_PID=$!
    sleep 2
    
    if ./filemon status > /dev/null 2>&1; then
        print_status "FileMon started successfully"
    else
        print_error "FileMon failed to start"
        return 1
    fi
}
```

**Memory Leak Detection**:
```bash
memcheck: $(TARGET)
    valgrind --leak-check=full \
             --show-leak-kinds=all \
             --track-origins=yes \
             --verbose \
             ./$(TARGET) --help
```

---

## 🎓 Learning Outcomes

This project demonstrates mastery of:

1. **Linux Kernel Internals**: inotify subsystem, signal handling, process management
2. **System Programming**: Direct syscall usage, file descriptor management
3. **Concurrent Programming**: POSIX threads, synchronization primitives
4. **Memory Management**: Dynamic allocation, leak prevention, RAII patterns
5. **Software Architecture**: Modular design, separation of concerns, state machines
6. **Build Engineering**: Makefiles, dependency management, testing frameworks
7. **Defensive Programming**: Error handling, input validation, resource cleanup

### Industry Best Practices Demonstrated:
- **Code Quality**: Strict compiler flags, static analysis ready
- **Documentation**: Comprehensive README and technical guides
- **Testing**: Automated test suites, memory leak detection
- **Maintainability**: Clean code structure, consistent naming conventions
- **Performance**: Efficient algorithms, minimal memory overhead
- **Security**: Input validation, privilege separation, signal safety

This project serves as an excellent example of production-quality systems programming in C, suitable for inclusion in a professional portfolio or as a foundation for more complex system tools.
