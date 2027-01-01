/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Link the real Wine thread probe. Do not install handlers or enter PE code. */
#include <os/arch/arm64.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

extern int guest_check_thread_abi(void);
extern void guest_init_thread_abi(void);

enum { workers = 8 };
static pthread_key_t key;
static unsigned int release_all;
static bool legacy;

struct trial
{
    unsigned int ready;
    int compatible, isolated;
};

static void *check_thread(void *arg)
{
    struct trial *t = arg;
    uintptr_t after = 0;

    if (pthread_setspecific(key, t)) abort();
    t->compatible = guest_check_thread_abi();
    if (legacy && t->compatible && os_custom_x18_abi_enabled())
    {
        /* Darwin's initial legacy ABI explicitly preserves x18. Keep
         * each thread's marker live until all eight are scheduled. */
        __asm__ volatile("mov x10, x18\n"
                         "mov x18, %1\n"
                         "mov w9, #1\n"
                         "stlr w9, [%2]\n"
                         "1: ldar w9, [%3]\n"
                         "cbz w9, 1b\n"
                         "mov %0, x18\n"
                         "mov x18, x10"
                         : "=r"(after) : "r"(t), "r"(&t->ready), "r"(&release_all)
                         : "memory", "x9", "x10");
    }
    else __atomic_store_n(&t->ready, 1, __ATOMIC_RELEASE);

    t->isolated = pthread_getspecific(key) == t && os_custom_x18_abi_enabled() == legacy &&
                  (!legacy || after == (uintptr_t)t);
    return NULL;
}

int main(int argc, char **argv)
{
    struct trial trials[workers] = {0};
    pthread_t threads[workers];
    unsigned int i, passed = 0, isolated = 0;
    bool require_legacy = argc == 2 && argv[1][0] == '1';

    legacy = os_custom_x18_abi_enabled();
    guest_init_thread_abi();
    if (pthread_key_create(&key, NULL)) return 1;
    for (i = 0; i < workers; ++i)
        if (pthread_create(threads + i, NULL, check_thread, trials + i)) return 1;
    for (i = 0; i < workers; ++i)
        while (!__atomic_load_n(&trials[i].ready, __ATOMIC_ACQUIRE)) usleep(100);
    usleep(50000);
    __atomic_store_n(&release_all, 1, __ATOMIC_RELEASE);
    for (i = 0; i < workers; ++i)
    {
        if (pthread_join(threads[i], NULL)) return 1;
        passed += trials[i].compatible;
        isolated += trials[i].isolated;
    }
    pthread_key_delete(key);
    printf("legacy_link=%d initial_enabled=%d Wine_thread_probe=%u/%u isolated=%u/%u\n",
           require_legacy, legacy, passed, workers, isolated, workers);
    if (isolated != workers || legacy != os_custom_x18_abi_enabled()) return 1;
    if (require_legacy && (!legacy || passed != workers)) return 2;
    /* The default-SDK run is a baseline measurement. A newer OS may
     * support the custom ABI without a legacy deployment target. */
    return 0;
}
