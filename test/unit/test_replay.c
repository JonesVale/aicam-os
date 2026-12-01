/* test/unit/test_replay.c —— 复现器的两个易错面
 *
 * 一是记录解析：必须只认自己写出来的那一行 JSON，缺键就报错，
 * 不能"找不到就当 0"——那会让一条残缺记录复现成"合格"。
 * 二是特征比对：容差固定为 0，任何一处不同都要数出来。
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "evidence/replay.h"

static const char *GOLDEN =
    "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"t420.jpg\",\"verdict\":\"OK\","
    "\"rule_id\":\"R-template\",\"clause\":\"4.2\",\"cmp\":\">=\",\"measured\":0.000000,"
    "\"limit\":0.000010,\"stage\":\"template.l2\",\"kernel\":\"ref.scalar\","
    "\"frame_hash\":\"0xf412ce4bfbcc699a\",\"tensor_chain\":\"0x9ccb8c31344461e3\"}";

int main(void)
{
    aicam_record rec;
    aicam_replay_report rep;
    float  cur[2] = { 1.5f, -2.25f };
    double max_diff = -1.0;
    int    n_diff = -1;
    char   rev[8];

    /* 正常解析：字段一个不少 */
    CHECK_EQ_INT(aicam_record_parse(GOLDEN, &rec), AICAM_OK);
    CHECK(strcmp(rec.verdict, "OK") == 0);
    CHECK(rec.measured == 0.0);
    CHECK(rec.limit == 0.00001);   /* 1e-5 是"等于阈值即 NG"的边界，必须原样读回 */
    CHECK(strcmp(rec.clause, "4.2") == 0);
    CHECK(strcmp(rec.stage, "template.l2") == 0);
    CHECK(strcmp(rec.frame_hash, "0xf412ce4bfbcc699a") == 0);
    CHECK(strcmp(rec.tensor_chain, "0x9ccb8c31344461e3") == 0);

    /* 缺键：不许当默认值处理 */
    {
        char broken[512];
        (void)snprintf(broken, sizeof broken,
                       "{\"verdict\":\"OK\",\"measured\":0,\"limit\":0,\"clause\":\"4.2\","
                       "\"stage\":\"template.l2\",\"frame_hash\":\"0x0\"}");
        CHECK_EQ_INT(aicam_record_parse(broken, &rec), AICAM_ERR_FORMAT);
    }
    /* 结论字段出现未知值：宁可拒绝，也不猜它是 OK 还是 NG */
    {
        char weird[512];
        (void)snprintf(weird, sizeof weird,
                       "{\"verdict\":\"PASS\",\"measured\":0,\"limit\":0,\"clause\":\"4.2\","
                       "\"stage\":\"template.l2\",\"frame_hash\":\"0x0\",\"tensor_chain\":\"0x0\"}");
        CHECK_EQ_INT(aicam_record_parse(weird, &rec), AICAM_ERR_FORMAT);
    }
    /* 数值改成非有限：NaN 会让比较恒假，必须挡住 */
    {
        char nanrec[512];
        (void)snprintf(nanrec, sizeof nanrec,
                       "{\"verdict\":\"OK\",\"measured\":nan,\"limit\":0,\"clause\":\"4.2\","
                       "\"stage\":\"template.l2\",\"frame_hash\":\"0x0\",\"tensor_chain\":\"0x0\"}");
        CHECK_EQ_INT(aicam_record_parse(nanrec, &rec), AICAM_ERR_FORMAT);
    }
    CHECK_EQ_INT(aicam_record_parse(NULL, &rec), AICAM_ERR_ARG);

    /* 特征文本：全等 → 0 处不同 */
    {
        const uint8_t txt[] = "1.5\n-2.25\n";
        CHECK_EQ_INT(aicam_replay_features(txt, sizeof txt - 1u, cur, 2, &max_diff, &n_diff),
                     AICAM_OK);
        CHECK(n_diff == 0);
        CHECK(max_diff == 0.0);
    }
    /* 一个数变了：数出来，并给出最大偏差 */
    {
        const uint8_t txt[] = "1.5\n-2.2\n";
        CHECK_EQ_INT(aicam_replay_features(txt, sizeof txt - 1u, cur, 2, &max_diff, &n_diff),
                     AICAM_OK);
        CHECK(n_diff == 1);
        CHECK(fabs(max_diff - 0.05) < 1e-6);
    }
    /* 位数不够：记录里只有 1 个值，模型要 2 个 → 报错，不补零 */
    {
        const uint8_t txt[] = "1.5\n";
        CHECK_EQ_INT(aicam_replay_features(txt, sizeof txt - 1u, cur, 2, &max_diff, &n_diff),
                     AICAM_ERR_FORMAT);
    }
    /* 不是数：报错 */
    {
        const uint8_t txt[] = "1.5\nabc\n";
        CHECK_EQ_INT(aicam_replay_features(txt, sizeof txt - 1u, cur, 2, &max_diff, &n_diff),
                     AICAM_ERR_FORMAT);
    }

    /* 报告：任何一项失败都让 all_ok 变假，并且能说清是哪一项 */
    aicam_replay_reset(&rep);
    CHECK(rep.all_ok == 1);
    CHECK_EQ_INT(aicam_replay_note(&rep, "pack.verify", 1, "ok"), AICAM_OK);
    CHECK_EQ_INT(aicam_replay_note(&rep, "features", 0, "2 处不同"), AICAM_OK);
    CHECK(rep.all_ok == 0);
    CHECK(rep.count == 2);
    CHECK(strcmp(rep.items[1].name, "features") == 0);
    CHECK(rep.items[1].ok == 0);

    /* 项数上限：超出报 NOMEM，不静默丢弃 */
    while (rep.count < AICAM_REPLAY_MAX) {
        CHECK_EQ_INT(aicam_replay_note(&rep, "fill", 1, ""), AICAM_OK);
    }
    CHECK_EQ_INT(aicam_replay_note(&rep, "overflow", 1, ""), AICAM_ERR_NOMEM);

    /* 结论字符串与规则层同源：不会出现"记录里写 OK、打印成 ok" */
    (void)snprintf(rev, sizeof rev, "%s", aicam_verdict_str(AICAM_VERDICT_HOLD));
    CHECK(strcmp(rev, "HOLD") == 0);

    CHECK_SUMMARY("test_replay");
}
