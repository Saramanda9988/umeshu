/* Verifies behavior when __wine_umeshu_guest_layout is NOT exported in the process:
 * - High-address / relocated env modes MUST reject (STATUS_NOT_SUPPORTED)
 * - Unrecognized env values MUST reject (STATUS_INVALID_PARAMETER)
 * - Unset / identity+fixed MUST succeed with base=0 (identity behavior preserved)
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "umeshu_guest_media.h"

int main(void)
{
    umeshu_guest_layout_v1 layout;

    /* Reject when high-address / relocated is requested without layout provider */
    assert(setenv("UMESHU_GUEST32_MODE", "window", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1) == 0);
    assert(umeshu_guest_media_get_layout(&layout, 1) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_get_layout(&layout, 0) == STATUS_NOT_SUPPORTED);

    assert(setenv("UMESHU_SHARED_DATA_MODE", "fixed", 1) == 0);
    assert(umeshu_guest_media_get_layout(&layout, 1) == STATUS_NOT_SUPPORTED);

    assert(setenv("UMESHU_GUEST32_MODE", "identity", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1) == 0);
    assert(umeshu_guest_media_get_layout(&layout, 1) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_get_layout(&layout, 0) == STATUS_NOT_SUPPORTED);

    /* Reject invalid configuration strings */
    assert(setenv("UMESHU_GUEST32_MODE", "unknown", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "fixed", 1) == 0);
    assert(umeshu_guest_media_get_layout(&layout, 1) == STATUS_INVALID_PARAMETER);

    /* Succeed in confirmed legacy identity mode */
    assert(unsetenv("UMESHU_GUEST32_MODE") == 0);
    assert(unsetenv("UMESHU_SHARED_DATA_MODE") == 0);
    assert(umeshu_guest_media_get_layout(&layout, 1) == STATUS_SUCCESS);
    assert(layout.base == 0 && layout.guest_bits == 32 &&
           layout.guest32_mode == UMESHU_GUEST_IDENTITY &&
           layout.shared_data_mode == UMESHU_GUEST_FIXED);
    assert(!umeshu_guest_media_is_window32(&layout));

    assert(umeshu_guest_media_get_layout(&layout, 0) == STATUS_SUCCESS);
    assert(layout.base == 0 && layout.guest_bits == 64 &&
           layout.guest32_mode == UMESHU_GUEST_IDENTITY &&
           layout.shared_data_mode == UMESHU_GUEST_FIXED);

    printf("PASS test_guest_media_missing_sym\n");
    return 0;
}
