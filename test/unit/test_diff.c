/* test/unit/test_diff.c —— 对拍引擎的归因表
 *
 * 对拍的价值全在"落到哪一阶段"。这里每一组都只改一样东西，看归因是否指对：
 * 输入帧、解码结果、特征、模板、距离、阈值/条款、结论。
 */
#include <stdio.h>
#include <string.h>

#include "evidence/diff.h"
#include "evidence/pack.h"
#include "harness.h"

static uint8_t g_a[8192];
static uint8_t g_b[8192];

static const char *DEC =
    "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\",\"verdict\":\"OK\","
    "\"rule_id\":\"R-1\",\"clause\":\"4.2\",\"cmp\":\">=\",\"measured\":0.25,"
    "\"limit\":0.9,\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
    "\"frame_hash\":\"0x00000000deadbeef\",\"tensor_chain\":\"0x0000000000c0ffee\"}";

/* 可选 trace.txt：只有"要测逐层归因"的用例才打开；其余用例保持成老包形态，
 * 顺带验证"缺 trace 不影响其余比对"。 */
static const char *g_trace = NULL;
static const char *g_trace_b = NULL;

static size_t build(uint8_t *buf, size_t cap, const char *frame, const char *feats,
                    const char *tmpl_sha, const char *dec)
{
    aicam_pack p;
    uint8_t    man[32];

    if (aicam_pack_init(&p, buf, cap) != AICAM_OK) {
        return 0u;
    }
    if (aicam_pack_add(&p, "frame.jpg", (const uint8_t *)frame, strlen(frame)) != AICAM_OK ||
        aicam_pack_add(&p, "features.txt", (const uint8_t *)feats, strlen(feats)) != AICAM_OK ||
        aicam_pack_add(&p, "decision.json", (const uint8_t *)dec, strlen(dec)) != AICAM_OK ||
        aicam_pack_add(&p, "template.sha256", (const uint8_t *)tmpl_sha, strlen(tmpl_sha)) !=
            AICAM_OK) {
        return 0u;
    }
    if (buf == g_a && g_trace != NULL &&
        aicam_pack_add(&p, "trace.txt", (const uint8_t *)g_trace, strlen(g_trace)) != AICAM_OK) {
        return 0u;
    }
    if (buf == g_b && g_trace_b != NULL &&
        aicam_pack_add(&p, "trace.txt", (const uint8_t *)g_trace_b, strlen(g_trace_b)) !=
            AICAM_OK) {
        return 0u;
    }
    if (aicam_pack_finish(&p, man) != AICAM_OK) {
        return 0u;
    }
    return aicam_pack_size(&p);
}

/* 轻包（--pack-light）：没有 frame.jpg，只有 frame.sha256。对拍要按摘要比输入帧，
 * 不能当成"缺条目/坏包"——否则审计拿两个轻包互比时会以为包坏了。 */
static size_t build_light(uint8_t *buf, size_t cap, const char *frame_sha, const char *feats,
                          const char *tmpl_sha, const char *dec)
{
    aicam_pack p;
    uint8_t    man[32];

    if (aicam_pack_init(&p, buf, cap) != AICAM_OK) {
        return 0u;
    }
    if (aicam_pack_add(&p, "frame.sha256", (const uint8_t *)frame_sha, strlen(frame_sha))
            != AICAM_OK
        || aicam_pack_add(&p, "features.txt", (const uint8_t *)feats, strlen(feats))
               != AICAM_OK
        || aicam_pack_add(&p, "decision.json", (const uint8_t *)dec, strlen(dec)) != AICAM_OK
        || aicam_pack_add(&p, "template.sha256", (const uint8_t *)tmpl_sha, strlen(tmpl_sha))
               != AICAM_OK) {
        return 0u;
    }
    if (aicam_pack_finish(&p, man) != AICAM_OK) {
        return 0u;
    }
    return aicam_pack_size(&p);
}

/* 按名字取条目：条目顺序会随格式演进变（加了 roi、trace 就往后挪），
 * 用固定下标断言会让每次加条目都变成一次"顺手改测试"。 */
static aicam_diff_item *item_by_name(aicam_diff_report *r, const char *name)
{
    int i;

    for (i = 0; i < r->count; i++) {
        if (strcmp(r->items[i].name, name) == 0) {
            return &r->items[i];
        }
    }
    return NULL;
}

int main(void)
{
    aicam_diff_report r;
    size_t             na;
    size_t             nb;
    aicam_diff_item   *it;
    int                i;

    /* 1) 两个包完全相同 */
    na = build(g_a, sizeof g_a, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
    nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
    CHECK(na > 0u && nb > 0u);
    CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
    CHECK_EQ_INT(r.stage, AICAM_DIFF_SAME);
    CHECK(r.all_same == 1);
    /* 老包形态（无 trace）：frame.jpg / frame_hash / roi / features / template / measured /
     * rule / verdict = 8 项 */
    CHECK_EQ_INT(r.count, 8);
    for (i = 0; i < r.count; i++) {
        CHECK(r.items[i].ok == 1);
    }

    /* 2) 输入帧字节不同：归因到采集，而且哪怕特征也不同也停在采集 */
    nb = build(g_b, sizeof g_b, "OTHERJPEG", "0.1\n0.2\n0.4\n", "abc123\n", DEC);
    CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
    CHECK_EQ_INT(r.stage, AICAM_DIFF_INPUT);
    CHECK(strcmp(r.items[0].name, "frame.jpg") == 0);
    CHECK(r.items[0].ok == 0);
    CHECK(r.all_same == 0);

    /* 3) 帧字节相同但 RGB 哈希不同：解码/缩放实现不同 */
    {
        char dec2[512];
        (void)snprintf(dec2, sizeof dec2,
                       "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\","
                       "\"verdict\":\"OK\",\"rule_id\":\"R-1\",\"clause\":\"4.2\","
                       "\"cmp\":\">=\",\"measured\":0.25,\"limit\":0.9,"
                       "\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
                       "\"frame_hash\":\"0x0000000012345678\","
                       "\"tensor_chain\":\"0x0000000000c0ffee\"}");
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", dec2);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_DECODE);
        CHECK(r.items[1].ok == 0);
    }

    /* 4) 帧与哈希相同、特征不同：前向（权重/预处理/塔） */
    nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.30000001\n", "abc123\n", DEC);
    CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
    CHECK_EQ_INT(r.stage, AICAM_DIFF_FORWARD);
    it = item_by_name(&r, "features.txt");
    CHECK(it != NULL);
    if (it != NULL) {
        CHECK(it->ok == 0);
        CHECK(strstr(it->detail, "1 个值不同") != NULL);
    }

    /* 特征行数不同（维度对不上）同样算特征差异，不崩 */
    nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n", "abc123\n", DEC);
    CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
    CHECK_EQ_INT(r.stage, AICAM_DIFF_FORWARD);

    /* 4b) 特征逐值相同、只有第 3 层指纹不同：归前向，但要指出"从第几层开始不一样"。
     * 这种情况在真实对拍里就是"两台机器权重装的是同一份，但某层实现/精度档位不同"——
     * 只靠最终特征，很可能两份特征只差 1 ulp、看不出是谁的问题。 */
    {
        static const char TA[] = "00 aaaa\n01 bbbb\n02 cccc\n03 dddd\n04 eeee\n";
        static const char TB[] = "00 aaaa\n01 bbbb\n02 cccc\n03 9999\n04 eeee\n";
        static const char TC[] = "00 aaaa\n01 bbbb\n02 cccc\n03 dddd\n04 eeee\n";

        g_trace = TA;
        g_trace_b = TB;
        na = build(g_a, sizeof g_a, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK(na > 0u && nb > 0u);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_FORWARD);
        it = item_by_name(&r, "trace.txt");
        CHECK(it != NULL);
        if (it != NULL) {
            CHECK(it->ok == 0);
            CHECK(strstr(it->detail, "第 3 层") != NULL);
        }

        /* 同一份指纹两侧一致：trace 项必须报一致，且互相比较不出差异 */
        g_trace_b = TC;
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_SAME);
        CHECK_EQ_INT(r.all_same, 1);

        /* 一侧有 trace、一侧是老的：跳过该项，不因此报"有差异" */
        g_trace_b = NULL;
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_SAME);
        g_trace = NULL;
    }

    /* 5) ROI 口径不同：帧与哈希都一样，但只量了不同区域，两份量值不在同一把尺子上。
     * 这一条必须归到采集/裁切而不是前向——否则现场会去查模型，而问题在"标准划的区域"。 */
    {
        char dec6[512];
        (void)snprintf(dec6, sizeof dec6,
                       "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\","
                       "\"verdict\":\"OK\",\"rule_id\":\"R-1\",\"clause\":\"4.2\","
                       "\"cmp\":\">=\",\"measured\":0.25,\"limit\":0.9,"
                       "\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
                       "\"roi\":\"0,0,0.5,1\","
                       "\"frame_hash\":\"0x00000000deadbeef\","
                       "\"tensor_chain\":\"0x0000000000c0ffee\"}");
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", dec6);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_INPUT);
        it = item_by_name(&r, "roi");
        CHECK(it != NULL);
        if (it != NULL) {
            CHECK(it->ok == 0);
            CHECK(strstr(it->detail, "整帧") != NULL);
        }
    }

    /* 6) 特征相同、模板版本不同 */
    nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "def456\n", DEC);
    CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
    CHECK_EQ_INT(r.stage, AICAM_DIFF_TEMPLATE);
    it = item_by_name(&r, "template.sha256");
    CHECK(it != NULL && it->ok == 0);

    /* 6) 模板相同、距离不同：度量实现不同 */
    {
        char dec3[512];
        (void)snprintf(dec3, sizeof dec3,
                       "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\","
                       "\"verdict\":\"NG\",\"rule_id\":\"R-1\",\"clause\":\"4.2\","
                       "\"cmp\":\">=\",\"measured\":0.95,\"limit\":0.9,"
                       "\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
                       "\"frame_hash\":\"0x00000000deadbeef\","
                       "\"tensor_chain\":\"0x0000000000c0ffee\"}");
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", dec3);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_METRIC);
        it = item_by_name(&r, "measured");
        CHECK(it != NULL && it->ok == 0);
    }

    /* 7) 距离相同、阈值不同：规则口径不同 */
    {
        char dec4[512];
        (void)snprintf(dec4, sizeof dec4,
                       "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\","
                       "\"verdict\":\"OK\",\"rule_id\":\"R-1\",\"clause\":\"4.2\","
                       "\"cmp\":\">=\",\"measured\":0.25,\"limit\":0.5,"
                       "\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
                       "\"frame_hash\":\"0x00000000deadbeef\","
                       "\"tensor_chain\":\"0x0000000000c0ffee\"}");
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", dec4);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_RULE);
        it = item_by_name(&r, "rule");
        CHECK(it != NULL && it->ok == 0);
    }

    /* 8) 量值与规则都相同、只有结论不同：归到规则应用 */
    {
        char dec5[512];
        (void)snprintf(dec5, sizeof dec5,
                       "{\"schema\":\"aicam.decision/1\",\"frame_id\":\"a.jpg\","
                       "\"verdict\":\"HOLD\",\"rule_id\":\"R-1\",\"clause\":\"4.2\","
                       "\"cmp\":\">=\",\"measured\":0.25,\"limit\":0.9,"
                       "\"stage\":\"template.cosine\",\"kernel\":\"ref.scalar\","
                       "\"frame_hash\":\"0x00000000deadbeef\","
                       "\"tensor_chain\":\"0x0000000000c0ffee\"}");
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", dec5);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_RULE);
        it = item_by_name(&r, "verdict");
        CHECK(it != NULL && it->ok == 0);
    }

    /* 9) 坏包：先修包，不比对半个包 */
    {
        uint8_t broken[64];
        (void)memcpy(broken, g_a, sizeof broken);
        broken[64 - 1u] ^= 0xFFu;   /* 破坏 manifest 区 */
        CHECK_EQ_INT(aicam_diff_packs(broken, sizeof broken, g_b, nb, &r), AICAM_ERR_FORMAT);
    }

    /* 10) 缺条目（不是同一代格式） */
    {
        aicam_pack p;
        uint8_t    man[32];
        CHECK_EQ_INT(aicam_pack_init(&p, g_b, sizeof g_b), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "frame.jpg", (const uint8_t *)"X", 1u), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_finish(&p, man), AICAM_OK);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, aicam_pack_size(&p), &r), AICAM_ERR_FORMAT);
    }

    /* 11) 两个轻包：按 frame.sha256 比输入，不是当缺条目 */
    {
        static const char SHA_A[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n";
        static const char SHA_B[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n";

        na = build_light(g_a, sizeof g_a, SHA_A, "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        nb = build_light(g_b, sizeof g_b, SHA_A, "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK(na > 0u && nb > 0u);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_SAME);
        CHECK(r.all_same == 1);
        it = item_by_name(&r, "frame.sha256");
        CHECK(it != NULL && it->ok == 1);

        /* 帧摘要不同 = 输入帧不同，归到采集/裁切 */
        nb = build_light(g_b, sizeof g_b, SHA_B, "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_OK);
        CHECK_EQ_INT(r.stage, AICAM_DIFF_INPUT);
        it = item_by_name(&r, "frame.sha256");
        CHECK(it != NULL && it->ok == 0);

        /* 一边轻一边全：不是同一种包，拒绝比对（main 会先给出人话提示） */
        nb = build(g_b, sizeof g_b, "JPEGBYTES", "0.1\n0.2\n0.3\n", "abc123\n", DEC);
        CHECK_EQ_INT(aicam_diff_packs(g_a, na, g_b, nb, &r), AICAM_ERR_FORMAT);
    }

    /* 阶段名不许为空 */
    CHECK(strcmp(aicam_diff_stage_str(AICAM_DIFF_FORWARD), "") != 0);
    CHECK(strcmp(aicam_diff_stage_str(AICAM_DIFF_SAME), "") != 0);

    CHECK_EQ_INT(aicam_diff_packs(NULL, 0u, g_b, nb, &r), AICAM_ERR_ARG);

    CHECK_SUMMARY("test_diff");
}
