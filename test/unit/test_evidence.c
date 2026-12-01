/* test/unit/test_evidence.c —— B-06 验收：SHA-256 已知向量与证据包
 *
 * SHA-256 用 FIPS 标准的已知答案逐条比（空串、"abc"、448 位长串），
 * 不拿"看起来像"当通过。
 *
 * 证据包验四件事：条目摘要等于对数据单独算的摘要；manifest 等于对 payload 重算；
 * 改一个字节即破坏（条目摘要与 manifest 同时变）；同样的输入两次构建字节完全一致。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "evidence/pack.h"
#include "evidence/sha256.h"
#include "harness.h"

static unsigned char g_mem[1u * 1024u * 1024u];

static void hex(const uint8_t *p, size_t n, char *out)
{
    size_t i;
    for (i = 0; i < n; i++) {
        (void)snprintf(out + i * 2u, 3u, "%02x", p[i]);
    }
    out[n * 2u] = '\0';
}

int main(void)
{
    uint8_t h[32];
    char    hs[65];

    /* ---- SHA-256 已知向量 ---- */
    aicam_sha256("", 0u, h);
    hex(h, 32u, hs);
    CHECK(strcmp(hs, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    aicam_sha256("abc", 3u, h);
    hex(h, 32u, hs);
    CHECK(strcmp(hs, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    {
        const char *s = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        aicam_sha256(s, strlen(s), h);
        hex(h, 32u, hs);
        CHECK(strcmp(hs, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
    }

    /* 流式与一次性必须一致（分块边界 64 字节最容易错） */
    {
        uint8_t  buf[200];
        uint8_t  a[32];
        uint8_t  b[32];
        aicam_sha256_ctx s;
        size_t   i;
        for (i = 0; i < sizeof buf; i++) {
            buf[i] = (uint8_t)(i * 7u + 3u);
        }
        aicam_sha256(buf, sizeof buf, a);

        aicam_sha256_init(&s);
        aicam_sha256_update(&s, buf, 1u);
        aicam_sha256_update(&s, buf + 1, 63u);   /* 恰好补满一块 */
        aicam_sha256_update(&s, buf + 64, sizeof buf - 64u);
        aicam_sha256_final(&s, b);
        CHECK(memcmp(a, b, 32u) == 0);
    }

    /* ---- 证据包 ---- */
    {
        uint8_t     *buf = (uint8_t *)g_mem;
        aicam_pack   p;
        aicam_pack   p2;
        uint8_t      manifest[32];
        uint8_t      expect[32];
        const char  *json = "{\"schema\":\"aicam.decision/1\",\"verdict\":\"NG\"}";
        uint8_t      frame[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

        CHECK_EQ_INT(aicam_pack_init(&p, buf, 400u), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "decision.json", (const uint8_t *)json, strlen(json)), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "frame.bin", frame, sizeof frame), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_count(&p), 2);

        /* 重名必须被拒（否则"改的是哪一条"说不清） */
        CHECK_EQ_INT(aicam_pack_add(&p, "frame.bin", frame, sizeof frame), AICAM_ERR_ARG);
        /* 名字过长不截断 */
        CHECK_EQ_INT(aicam_pack_add(&p, "0123456789012345678901234567890123456789", frame, 8u),
                     AICAM_ERR_ARG);
        /* 容量不够 */
        CHECK_EQ_INT(aicam_pack_add(&p, "big", g_mem, 4096u), AICAM_ERR_NOMEM);

        CHECK_EQ_INT(aicam_pack_finish(&p, manifest), AICAM_OK);
        CHECK(memcmp(aicam_pack_data(&p), "AICEVPK", 8u) == 0);
        CHECK_EQ_INT(aicam_pack_size(&p) > 64u, 1);
        /* 完成后不许再追加 */
        CHECK_EQ_INT(aicam_pack_add(&p, "late", frame, 8u), AICAM_ERR_STATE);

        /* 条目摘要自洽：第一条的名字在偏移 64，摘要在 104..136 */
        {
            const uint8_t *e = aicam_pack_data(&p) + AICAM_PACK_HDR;
            uint8_t        solo[32];
            CHECK(strcmp((const char *)e, "decision.json") == 0);
            aicam_sha256((const uint8_t *)json, strlen(json), solo);
            CHECK(memcmp(e + 40u, solo, 32u) == 0);
        }

        /* manifest 自洽：对 payload 重算应当相等 */
        {
            const uint8_t *d = aicam_pack_data(&p);
            aicam_sha256(d + AICAM_PACK_HDR, aicam_pack_size(&p) - AICAM_PACK_HDR, expect);
            CHECK(memcmp(expect, manifest, 32u) == 0);
            CHECK(memcmp(d + 16u, manifest, 32u) == 0);
        }

        /* 改一个字节：条目摘要与 manifest 都必须变 */
        {
            uint8_t        m2[32];
            uint8_t       *mutable_copy = (uint8_t *)malloc(aicam_pack_size(&p));
            const uint8_t *d = aicam_pack_data(&p);
            size_t         sz = aicam_pack_size(&p);
            CHECK(mutable_copy != NULL);
            if (mutable_copy != NULL) {
                memcpy(mutable_copy, d, sz);
                mutable_copy[sz - 1u] ^= 0xFFu;   /* 动最后一条数据 */
                aicam_sha256(mutable_copy + AICAM_PACK_HDR, sz - AICAM_PACK_HDR, m2);
                CHECK(memcmp(m2, manifest, 32u) != 0);
                free(mutable_copy);
            }
        }

        /* 同样输入两次构建：字节完全一致（证据必须可重放） */
        {
            uint8_t *buf2 = (uint8_t *)malloc(400u);
            CHECK(buf2 != NULL);
            if (buf2 != NULL) {
                CHECK_EQ_INT(aicam_pack_init(&p2, buf2, 400u), AICAM_OK);
                CHECK_EQ_INT(aicam_pack_add(&p2, "decision.json", (const uint8_t *)json, strlen(json)), AICAM_OK);
                CHECK_EQ_INT(aicam_pack_add(&p2, "frame.bin", frame, sizeof frame), AICAM_OK);
                {
                    uint8_t m3[32];
                    CHECK_EQ_INT(aicam_pack_finish(&p2, m3), AICAM_OK);
                    CHECK(memcmp(m3, manifest, 32u) == 0);
                    CHECK_EQ_INT((long long)aicam_pack_size(&p2), (long long)aicam_pack_size(&p));
                    CHECK(memcmp(aicam_pack_data(&p2), aicam_pack_data(&p), aicam_pack_size(&p)) == 0);
                }
                free(buf2);
            }
        }
    }

    /* ---- 离线校验：干净包通过，动一个字节必须被抓到 ---- */
    {
        uint8_t     *buf = (uint8_t *)g_mem;
        aicam_pack   p;
        uint8_t      manifest[32];
        uint8_t      m_out[32];
        int          count = 0;
        int          bad = -1;
        uint8_t      frame[8] = { 9, 8, 7, 6, 5, 4, 3, 2 };
        const char  *txt = "rule 4.2 => NG";
        size_t       sz;

        CHECK_EQ_INT(aicam_pack_init(&p, buf, 600u), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "frame.bin", frame, sizeof frame), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "verdict.txt", (const uint8_t *)txt, strlen(txt)), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_finish(&p, manifest), AICAM_OK);
        sz = aicam_pack_size(&p);

        CHECK_EQ_INT(aicam_pack_verify(buf, sz, &count, m_out, &bad), AICAM_OK);
        CHECK_EQ_INT(count, 2);
        CHECK_EQ_INT(bad, -1);
        CHECK(memcmp(m_out, manifest, 32u) == 0);

        /* 太短、magic 错、版本不支持 */
        CHECK_EQ_INT(aicam_pack_verify(buf, 32u, &count, m_out, &bad), AICAM_ERR_FORMAT);
        {
            uint8_t *copy = (uint8_t *)malloc(sz);
            CHECK(copy != NULL);
            if (copy != NULL) {
                memcpy(copy, buf, sz);
                copy[0] = 'X';
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_FORMAT);
                memcpy(copy, buf, sz);
                copy[8] = 9u;
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_UNSUPPORTED);
                free(copy);
            }
        }

        /* 改数据：manifest 先挂，报 header/manifest */
        {
            uint8_t *copy = (uint8_t *)malloc(sz);
            CHECK(copy != NULL);
            if (copy != NULL) {
                memcpy(copy, buf, sz);
                copy[sz - 1u] ^= 0x01u;
                bad = 5;
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_FORMAT);
                CHECK_EQ_INT(bad, -1);
                free(copy);
            }
        }

        /* 改 manifest 后又"补"成自洽：条目摘要那一层必须兜住 */
        {
            uint8_t *copy = (uint8_t *)malloc(sz);
            CHECK(copy != NULL);
            if (copy != NULL) {
                uint8_t fix[32];
                memcpy(copy, buf, sz);
                copy[sz - 1u] ^= 0x01u;
                aicam_sha256(copy + AICAM_PACK_HDR, sz - AICAM_PACK_HDR, fix);
                memcpy(copy + 16u, fix, 32u);
                bad = 5;
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_FORMAT);
                CHECK_EQ_INT(bad, 1);   /* 第二条数据被动过 */
                free(copy);
            }
        }

        /* 头部条数被改：必须与实走条数对上 */
        {
            uint8_t *copy = (uint8_t *)malloc(sz);
            CHECK(copy != NULL);
            if (copy != NULL) {
                memcpy(copy, buf, sz);
                copy[12] = 3u;
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_FORMAT);
                CHECK_EQ_INT(bad, 2);
                free(copy);
            }
        }

        /* 长度字段被改成天文数字：不按它走，直接判越界 */
        {
            uint8_t *copy = (uint8_t *)malloc(sz);
            CHECK(copy != NULL);
            if (copy != NULL) {
                memcpy(copy, buf, sz);
                copy[AICAM_PACK_HDR + 32u] = 0xFFu;
                copy[AICAM_PACK_HDR + 39u] = 0x7Fu;
                CHECK_EQ_INT(aicam_pack_verify(copy, sz, &count, m_out, &bad), AICAM_ERR_FORMAT);
                free(copy);
            }
        }
    }

    /* ---- 参数校验 ---- */
    {
        aicam_pack p;
        uint8_t    small[32];
        uint8_t    m[32];
        CHECK_EQ_INT(aicam_pack_init(&p, small, sizeof small), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_pack_init(NULL, small, 128u), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_pack_init(&p, small, 128u), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_add(&p, "x", NULL, 4u), AICAM_ERR_ARG);
        CHECK_EQ_INT(aicam_pack_finish(&p, m), AICAM_OK);
        CHECK_EQ_INT(aicam_pack_finish(&p, m), AICAM_ERR_STATE);
    }

    CHECK_SUMMARY("test_evidence");
}
