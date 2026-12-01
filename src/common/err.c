#include "common/err.h"

const char *aicam_status_str(aicam_status s)
{
    switch (s) {
    case AICAM_OK:              return "ok";
    case AICAM_ERR_ARG:         return "invalid argument";
    case AICAM_ERR_NOMEM:       return "no memory budget";
    case AICAM_ERR_IO:          return "io failure";
    case AICAM_ERR_FORMAT:      return "format mismatch";
    case AICAM_ERR_UNSUPPORTED: return "unsupported";
    case AICAM_ERR_NUMERIC:     return "numeric out of tolerance";
    case AICAM_ERR_STATE:       return "bad state";
    case AICAM_ERR_INTERNAL:    return "internal inconsistency";
    default:                    return "unknown";
    }
}
