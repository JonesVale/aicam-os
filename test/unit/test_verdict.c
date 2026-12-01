/* test/unit/test_verdict.c —— A-10/B-05 验收：比较符、结论、JSON 输出
 *
 * 判定的对错在上游（规则与阈值），这里能保证的是三件事：
 * ① 比较符语义与边界一致（等于阈值算不算 NG，写死在用例里）；
 * ② 非有限值与负阈值不允许"顺手判合格"，必须挂起；
 * ③ JSON 是完整合法的一行，字段顺序固定，文件名里的引号不会把记录撕成半截。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "judge/verdict.h"
#include "emit/json.h"
#include "harness.h"

int main(void)
{
    aicam_rule_result r;
    char              json[1024];
    aicam_decision    d;
    const char       *expect;

    /* ---- 比较符：边界值必须落在约定的一侧 ---- */
    memset(&r, 0, sizeof r);
    r.cmp = AICAM_CMP_GE;
    r.measured = 0.60;
    r.limit = 0.50;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_OK);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_NG);
    CHECK(strcmp(aicam_verdict_str(r.verdict), "NG") == 0);

    r.measured = 0.4999;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_OK);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_OK);

    /* 正好等于阈值：>= 判 NG（边界归入不合格，避免"刚好卡线"被当成合格） */
    r.measured = 0.50;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_OK);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_NG);

    r.cmp = AICAM_CMP_LE;
    r.measured = 0.20;
    r.limit = 0.25;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_OK);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_NG);

    r.cmp = AICAM_CMP_ABS_GE;
    r.measured = -0.30;
    r.limit = 0.25;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_OK);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_NG);

    /* ---- 非有限值与负阈值：挂起，不判合格 ---- */
    r.cmp = AICAM_CMP_GE;
    r.measured = (double)NAN;
    r.limit = 0.5;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_ERR_NUMERIC);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_HOLD);

    r.measured = 1.0;
    r.limit = (double)INFINITY;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_ERR_NUMERIC);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_HOLD);

    r.limit = -1.0;
    CHECK_EQ_INT(aicam_rule_apply(&r), AICAM_ERR_ARG);
    CHECK_EQ_INT(r.verdict, AICAM_VERDICT_HOLD);

    CHECK_EQ_INT(aicam_rule_apply(NULL), AICAM_ERR_ARG);

    /* ---- JSON：字段顺序固定、内容自洽 ---- */
    memset(&d, 0, sizeof d);
    (void)snprintf(d.frame_id, sizeof d.frame_id, "IMG_0042.jpg");
    d.rule.cmp = AICAM_CMP_GE;
    d.rule.measured = 0.612345;
    d.rule.limit = 0.5;
    d.rule.verdict = AICAM_VERDICT_NG;
    (void)snprintf(d.rule.rule_id, sizeof d.rule.rule_id, "R-4.2-char");
    (void)snprintf(d.rule.clause, sizeof d.rule.clause, "4.2");
    (void)snprintf(d.stage, sizeof d.stage, "char_segment");
    (void)snprintf(d.kernel, sizeof d.kernel, "gemm.avx2");
    d.frame_hash = 0x1234ABCDull;
    d.tensor_chain = 0xFEEDFACEull;

    CHECK_EQ_INT(aicam_emit_decision(&d, json, sizeof json), AICAM_OK);
    expect = "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"IMG_0042.jpg\","
             "\"verdict\":\"NG\",\"rule_id\":\"R-4.2-char\",\"clause\":\"4.2\","
             "\"cmp\":\">=\",\"measured\":0.612345,\"limit\":0.5,"
             "\"stage\":\"char_segment\",\"kernel\":\"gemm.avx2\","
             "\"frame_hash\":\"0x000000001234abcd\","
             "\"tensor_chain\":\"0x00000000feedface\"}";
    CHECK(strcmp(json, expect) == 0);
    if (strcmp(json, expect) != 0) {
        fprintf(stderr, "got     : %s\nexpected: %s\n", json, expect);
    }

    /* 引号与反斜杠必须被转义，记录不能半截 */
    (void)snprintf(d.frame_id, sizeof d.frame_id, "a\"b\\c.jpg");
    CHECK_EQ_INT(aicam_emit_decision(&d, json, sizeof json), AICAM_OK);
    CHECK(strstr(json, "\"frame_id\":\"a\\\"b\\\\c.jpg\"") != NULL);

    /* B-05：有 weight_sha256 时必须出现在记录里；空串时不得出现空字段 */
    CHECK(strstr(json, "weight_sha256") == NULL);
    (void)snprintf(d.weight_sha256, sizeof d.weight_sha256,
                   "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    CHECK_EQ_INT(aicam_emit_decision(&d, json, sizeof json), AICAM_OK);
    CHECK(strstr(json,
                 ",\"tensor_chain\":\"0x00000000feedface\",\"weight_sha256\":"
                 "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}")
          != NULL);

    /* 缓冲不足：明确报 NOMEM，且不留下半截文本 */
    CHECK_EQ_INT(aicam_emit_decision(&d, json, 32u), AICAM_ERR_NOMEM);
    CHECK(json[0] == '\0');
    CHECK_EQ_INT(aicam_emit_decision(NULL, json, sizeof json), AICAM_ERR_ARG);
    CHECK_EQ_INT(aicam_emit_decision(&d, NULL, 8u), AICAM_ERR_ARG);

    /* 非有限值输出 null，而不是 "nan"（后者不是合法 JSON） */
    d.rule.measured = (double)INFINITY;
    CHECK_EQ_INT(aicam_emit_decision(&d, json, sizeof json), AICAM_OK);
    CHECK(strstr(json, "\"measured\":null") != NULL);

    CHECK_SUMMARY("test_verdict");
}
