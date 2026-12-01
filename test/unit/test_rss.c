/* test_rss.c —— 驻留集读数本身要可信，否则"内存不增长"的门禁是在自我安慰
 *
 * 只测三件能让门禁说谎的事：读不到要与 0 区分、两次读数不该差出量级、读数在量程内。
 */
#include "harness.h"
#include "host/rss.h"

#include <unistd.h>

int main(void)
{
    long a = aicam_rss_kb();
    long b = aicam_rss_kb();
    long pagesize = sysconf(_SC_PAGESIZE);

    /* 1) Linux 上必须读得到；读不到返回 -1，绝不能返回 0（0 会被当成"没增长"） */
    CHECK(a > 0);
    CHECK(b > 0);
    CHECK_EQ_INT(a == 0, 0);

    /* 2) 同一进程连续两次读数只该有页级抖动，不该差出十倍 */
    CHECK(llabs(a - b) < 65536L);

    /* 3) 读数至少能装下一张 224×224 的 f32 张量（约 600KB），
     *    否则说明页大小或换算式写错了 */
    CHECK(a * 1024L >= (long)(3 * 224 * 224) * 4L);
    CHECK(pagesize > 0);

    CHECK_SUMMARY("test_rss");
}
