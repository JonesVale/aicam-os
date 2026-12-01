/* judge/verdict.c —— 比较符与结论（A-10 / B-05） */
#include "judge/verdict.h"

#include <math.h>

aicam_status aicam_rule_apply(aicam_rule_result *r)
{
    if (r == NULL) {
        return AICAM_ERR_ARG;
    }
    if (!isfinite(r->measured) || !isfinite(r->limit)) {
        r->verdict = AICAM_VERDICT_HOLD;   /* 非有限值不参与比较 */
        return AICAM_ERR_NUMERIC;
    }
    if (r->limit < 0.0) {
        r->verdict = AICAM_VERDICT_HOLD;
        return AICAM_ERR_ARG;              /* 阈值为负多半是填错，不静默取绝对值 */
    }

    switch (r->cmp) {
    case AICAM_CMP_GE:
        r->verdict = (r->measured >= r->limit) ? AICAM_VERDICT_NG : AICAM_VERDICT_OK;
        break;
    case AICAM_CMP_LE:
        r->verdict = (r->measured <= r->limit) ? AICAM_VERDICT_NG : AICAM_VERDICT_OK;
        break;
    case AICAM_CMP_ABS_GE:
        r->verdict = (fabs(r->measured) >= r->limit) ? AICAM_VERDICT_NG : AICAM_VERDICT_OK;
        break;
    default:
        r->verdict = AICAM_VERDICT_HOLD;
        return AICAM_ERR_ARG;
    }
    return AICAM_OK;
}

const char *aicam_verdict_str(aicam_verdict v)
{
    switch (v) {
    case AICAM_VERDICT_OK:
        return "OK";
    case AICAM_VERDICT_NG:
        return "NG";
    case AICAM_VERDICT_HOLD:
        return "HOLD";
    default:
        return "HOLD";
    }
}
