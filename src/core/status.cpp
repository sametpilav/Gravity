#include "gravity/core/status.h"

extern "C" const char* gravity_status_string(GravityStatus status) {
    switch (status) {
        case GRAVITY_OK:
            return "OK";
        case GRAVITY_ERR_INVALID_ARG:
            return "Invalid argument";
        case GRAVITY_ERR_OOM:
            return "Out of memory";
        case GRAVITY_ERR_OVERFLOW:
            return "Arithmetic overflow";
        case GRAVITY_ERR_BUDGET_EXCEEDED:
            return "Resource budget exceeded";
        case GRAVITY_ERR_DEPTH_LIMIT:
            return "Depth limit exceeded";
        case GRAVITY_ERR_UNSUPPORTED_ENCODING:
            return "Unsupported encoding";
        case GRAVITY_ERR_DECODE_FATAL:
            return "Fatal decoding error";
        case GRAVITY_ERR_SYNTAX:
            return "Syntax error";
        case GRAVITY_ERR_NOT_FOUND:
            return "Not found";
        case GRAVITY_ERR_IO:
            return "I/O error";
        case GRAVITY_ERR_SECURITY_BLOCKED:
            return "Blocked by security policy";
        case GRAVITY_ERR_INVALID_STATE:
            return "Invalid parser or engine state";
        case GRAVITY_ERR_INTERNAL:
            return "Internal error";
    }
    return "Unknown status";
}
