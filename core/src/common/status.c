#include "spot/common/status.h"

const char* spot_status_name(spot_status status) {
    switch (status) {
    case SPOT_OK:
        return "ok";
    case SPOT_ERR_INVALID_ARGUMENT:
        return "invalid_argument";
    case SPOT_ERR_OUT_OF_MEMORY:
        return "out_of_memory";
    case SPOT_ERR_NOT_FOUND:
        return "not_found";
    case SPOT_ERR_ALREADY_EXISTS:
        return "already_exists";
    case SPOT_ERR_BUFFER_TOO_SMALL:
        return "buffer_too_small";
    case SPOT_ERR_IO:
        return "io_error";
    case SPOT_ERR_PARSE:
        return "parse_error";
    case SPOT_ERR_CANCELLED:
        return "cancelled";
    case SPOT_ERR_UNSUPPORTED:
        return "unsupported";
    case SPOT_ERR_INTERNAL:
        return "internal_error";
    default:
        return "unknown_status";
    }
}

int spot_status_ok(spot_status status) {
    return status == SPOT_OK;
}
