#ifndef RUNTIMEC_VTHREAD_VTHREAD_H
#define RUNTIMEC_VTHREAD_VTHREAD_H


#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RUNTIMEC_VTHREAD_STATUS_LENGTH 8U

typedef enum runtimec_vthread_status_identifier {
    RUNTIMEC_VTHREAD_STATUS_INIT = 0,
    RUNTIMEC_VTHREAD_STATUS_RUNNING,
    RUNTIMEC_VTHREAD_STATUS_WAIT,
    RUNTIMEC_VTHREAD_STATUS_PAUSED,
    RUNTIMEC_VTHREAD_STATUS_ERROR,
    RUNTIMEC_VTHREAD_STATUS_DONE,
    RUNTIMEC_VTHREAD_STATUS_COUNT
} runtimec_vthread_status_identifier_t;

extern const char
    RUNTIMEC_VTHREAD_STATUS_TEXT[RUNTIMEC_VTHREAD_STATUS_COUNT]
                                [RUNTIMEC_VTHREAD_STATUS_LENGTH];

#define RUNTIMEC_STATUS_TEXT_LENGTH_OK(text)                                  \
    _Static_assert(sizeof(text) <= RUNTIMEC_VTHREAD_STATUS_LENGTH,             \
                   "vthread status text exceeds the 8-byte slot: " text)

#define RUNTIMEC_VTHREAD_PROGRAM_COUNTER_LENGTH 8U

#define RUNTIMEC_VTHREAD_MESSAGE_LENGTH 64U

#define RUNTIMEC_VTHREAD_IDENTIFIER_CAPACITY 64U

typedef struct runtimec_vthread {
    char identifier[RUNTIMEC_VTHREAD_IDENTIFIER_CAPACITY];
    uint8_t *status_body;
    uint8_t *pc_body;
    uint8_t *message_body;
} runtimec_vthread_t;

void runtimec_vthread_open(runtimec_vthread_t *vthread, void *kvspace_handle,
                           const char *identifier);

void runtimec_vthread_write_status(
    runtimec_vthread_t *vthread,
    runtimec_vthread_status_identifier_t status_identifier);

void runtimec_vthread_write_message(runtimec_vthread_t *vthread,
                                    const char *message);

#define RUNTIMEC_VTHREAD_STATUS_RETURN(vthread, status_identifier, message)   \
    do {                                                                      \
        _Static_assert(sizeof(message) - 1U <=                                \
                           RUNTIMEC_VTHREAD_MESSAGE_LENGTH,                   \
                       "vthread message exceeds the 64-byte slot: " message); \
        runtimec_vthread_write_status((vthread), (status_identifier));        \
        runtimec_vthread_write_message((vthread), (message));                 \
        return;                                                               \
    } while (0)

void runtimec_vthread_write_pc(runtimec_vthread_t *vthread,
                                            int32_t stack_identifier,
                                            int32_t source_instruction_ordinal);

#ifdef __cplusplus
}
#endif

#endif
