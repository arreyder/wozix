/* Host unit test for viaprobe's read-only slot-signature classifier
 * (apps/maux/viaprobe_sig.h). Native gcc, no maux/SDK deps; run by
 * scripts/test-viaprobe.sh --stage-only. */
#include <stdio.h>
#include "../apps/maux/viaprobe_sig.h"

static int fails, checks;

static void ck(const char *what, int got, int want)
{
    ++checks;
    if (got != want) {
        ++fails;
        printf("FAIL: %s: got %d want %d\n", what, got, want);
    }
}

int main(void)
{
    /* SSC: $Cn05=$38, $Cn07=$18, $Cn0B=$01, $Cn0C=$31 */
    ck("SSC signature", vp_classify_sig(0x00, 0x00, 0x38, 0x18, 0x01, 0x31), VP_CARD_SSC);
    /* Disk II / SmartPort: $Cn01=$20, $Cn03=$00, $Cn05=$03 */
    ck("Disk II signature", vp_classify_sig(0x20, 0x00, 0x03, 0x00, 0x00, 0x00), VP_CARD_BLOCK);
    /* Mockingboard VIA: no ROM, floating reads -> UNKNOWN */
    ck("floating bus", vp_classify_sig(0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF), VP_CARD_UNKNOWN);
    ck("zeroed slot", vp_classify_sig(0x00, 0x00, 0x00, 0x00, 0x00, 0x00), VP_CARD_UNKNOWN);
    /* A near miss must not be a card. */
    ck("near miss", vp_classify_sig(0x20, 0x00, 0x04, 0x00, 0x00, 0x00), VP_CARD_UNKNOWN);
    printf("test_viaprobe_sig: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
