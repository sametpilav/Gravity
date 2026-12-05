#ifndef GRAVITY_CORE_STATUS_H
#define GRAVITY_CORE_STATUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityStatus {
    GRAVITY_OK = 0,
    GRAVITY_ERR_INVALID_ARG = 1,
    GRAVITY_ERR_OOM = 2,
    GRAVITY_ERR_OVERFLOW = 3,
    GRAVITY_ERR_BUDGET_EXCEEDED = 4,
    GRAVITY_ERR_DEPTH_LIMIT = 5,
    GRAVITY_ERR_UNSUPPORTED_ENCODING = 6,
    GRAVITY_ERR_DECODE_FATAL = 7,
    GRAVITY_ERR_SYNTAX = 8,
    GRAVITY_ERR_NOT_FOUND = 9,
    GRAVITY_ERR_IO = 10,
    GRAVITY_ERR_SECURITY_BLOCKED = 11,
    GRAVITY_ERR_INVALID_STATE = 12,
    GRAVITY_ERR_INTERNAL = 13
} GravityStatus;

typedef enum GravityDiagnosticSeverity {
    GRAVITY_DIAG_INFO = 0,
    GRAVITY_DIAG_PARSE_ERROR = 1,
    GRAVITY_DIAG_WARNING = 2,
    GRAVITY_DIAG_SECURITY = 3
} GravityDiagnosticSeverity;

typedef struct GravityDiagnostic {
    GravityDiagnosticSeverity severity;
    uint32_t code;
    size_t byte_offset;
    size_t line;
    size_t column;
    const char* message;
} GravityDiagnostic;

typedef void (*GravityDiagnosticFn)(const GravityDiagnostic* diag, void* user_ctx);

typedef struct GravityDiagnosticSink {
    GravityDiagnosticFn emit;
    void* user_ctx;
} GravityDiagnosticSink;

const char* gravity_status_string(GravityStatus status);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_STATUS_H */
