#include "logger.h"
#include <fcntl.h>

static void write_log_entry(FILE *file, const log_entry_t *entry) {
    fprintf(file, "[%s] PID:%d UID:%d EVENT:%s PATH:%s\n",
            entry->timestamp, entry->pid, entry->uid,
            entry->event_type, entry->file_path);
    fflush(file);
}

int logger_init(logger_t *logger, const char *log_file_path) {
    if (logger == NULL || log_file_path == NULL) {
        return LOG_ERROR;
    }
    
    logger->head = NULL;
    logger->tail = NULL;
    logger->shutdown = false;
    
    if (pthread_mutex_init(&logger->mutex, NULL) != 0) {
        perror("pthread_mutex_init");
        return LOG_ERROR;
    }
    
    if (pthread_cond_init(&logger->cond, NULL) != 0) {
        perror("pthread_cond_init");
        pthread_mutex_destroy(&logger->mutex);
        return LOG_ERROR;
    }
    
    logger->log_file = fopen(log_file_path, "a");
    if (logger->log_file == NULL) {
        perror("fopen");
        pthread_mutex_destroy(&logger->mutex);
        pthread_cond_destroy(&logger->cond);
        return LOG_ERROR;
    }
    
    if (pthread_create(&logger->worker_thread, NULL, logger_worker_thread, logger) != 0) {
        perror("pthread_create");
        fclose(logger->log_file);
        pthread_mutex_destroy(&logger->mutex);
        pthread_cond_destroy(&logger->cond);
        return LOG_ERROR;
    }
    
    return LOG_SUCCESS;
}

int logger_log_event(logger_t *logger, const log_entry_t *entry) {
    if (logger == NULL || entry == NULL) {
        return LOG_ERROR;
    }
    
    pthread_mutex_lock(&logger->mutex);
    
    if (logger->shutdown) {
        pthread_mutex_unlock(&logger->mutex);
        return LOG_ERROR;
    }
    
    log_node_t *new_node = safe_malloc(sizeof(log_node_t));
    new_node->entry = *entry;
    strncpy(new_node->entry.timestamp, entry->timestamp, TIMESTAMP_LEN - 1);
    new_node->entry.timestamp[TIMESTAMP_LEN - 1] = '\0';
    new_node->entry.event_type = safe_strdup(entry->event_type);
    new_node->entry.file_path = safe_strdup(entry->file_path);
    new_node->next = NULL;
    
    if (logger->tail == NULL) {
        logger->head = new_node;
        logger->tail = new_node;
    } else {
        logger->tail->next = new_node;
        logger->tail = new_node;
    }
    
    pthread_cond_signal(&logger->cond);
    pthread_mutex_unlock(&logger->mutex);
    
    return LOG_SUCCESS;
}

void *logger_worker_thread(void *arg) {
    logger_t *logger = (logger_t *)arg;
    
    while (1) {
        pthread_mutex_lock(&logger->mutex);
        
        while (logger->head == NULL && !logger->shutdown) {
            pthread_cond_wait(&logger->cond, &logger->mutex);
        }
        
        if (logger->shutdown && logger->head == NULL) {
            pthread_mutex_unlock(&logger->mutex);
            break;
        }
        
        if (logger->head != NULL) {
            log_node_t *node = logger->head;
            logger->head = node->next;
            if (logger->head == NULL) {
                logger->tail = NULL;
            }
            
            pthread_mutex_unlock(&logger->mutex);
            
            write_log_entry(logger->log_file, &node->entry);
            
            free((void*)node->entry.event_type);
            free((void*)node->entry.file_path);
            free(node);
        } else {
            pthread_mutex_unlock(&logger->mutex);
        }
    }
    
    return NULL;
}

void logger_destroy(logger_t *logger) {
    if (logger == NULL) {
        return;
    }
    
    pthread_mutex_lock(&logger->mutex);
    logger->shutdown = true;
    pthread_cond_broadcast(&logger->cond);
    pthread_mutex_unlock(&logger->mutex);
    
    pthread_join(logger->worker_thread, NULL);
    
    pthread_mutex_lock(&logger->mutex);
    log_node_t *current = logger->head;
    while (current != NULL) {
        log_node_t *next = current->next;
        free((void*)current->entry.event_type);
        free((void*)current->entry.file_path);
        free(current);
        current = next;
    }
    pthread_mutex_unlock(&logger->mutex);
    
    if (logger->log_file != NULL) {
        fclose(logger->log_file);
    }
    
    pthread_mutex_destroy(&logger->mutex);
    pthread_cond_destroy(&logger->cond);
}
