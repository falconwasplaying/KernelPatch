/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Minimal static ARM64 userspace smoke-test runner for QEMU kernel matrix.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define _KP_KTYPES_H_
#include "uapi/scdefs.h"
#include "version"

static long ver_cmd(long cmd)
{
    uint32_t version_code = ((uint32_t)MAJOR << 16) + ((uint32_t)MINOR << 8) + (uint32_t)PATCH;
    return ((long)version_code << 32) | (0x1158L << 16) | (cmd & 0xFFFFL);
}

static long supercall(const char *key, long cmd, long a1, long a2, long a3, long a4)
{
    return syscall(__NR_supercall, key, ver_cmd(cmd), a1, a2, a3, a4);
}

int main(int argc, char **argv)
{
    const char *key = (argc > 1 && argv[1][0]) ? argv[1] : "testkey123";
    const char *kpm_path = (argc > 2 && argv[2][0]) ? argv[2] : "/lib/hello.kpm";
    int failures = 0;

    printf("[KP_SMOKE] starting checks with superkey len=%zu\n", strlen(key));

    /* 1. SUPERCALL_HELLO */
    long hello = supercall(key, SUPERCALL_HELLO, 0, 0, 0, 0);
    if (hello == SUPERCALL_HELLO_MAGIC) {
        printf("[KP_SMOKE] PASS hello=0x%lx\n", hello);
    } else {
        printf("[KP_SMOKE] FAIL hello=0x%lx (errno=%d)\n", hello, errno);
        failures++;
    }

    /* 2. KernelPatch & kernel versions */
    long kpver = supercall(key, SUPERCALL_KERNELPATCH_VER, 0, 0, 0, 0);
    long kver = supercall(key, SUPERCALL_KERNEL_VER, 0, 0, 0, 0);
    if (kpver > 0 && kver > 0) {
        printf("[KP_SMOKE] PASS kpver=%ld.%ld.%ld kver=%ld.%ld.%ld\n",
               (kpver >> 16) & 0xff, (kpver >> 8) & 0xff, kpver & 0xff,
               (kver >> 16) & 0xff, (kver >> 8) & 0xff, kver & 0xff);
    } else {
        printf("[KP_SMOKE] FAIL versions kpver=0x%lx kver=0x%lx\n", kpver, kver);
        failures++;
    }

    /* 3. SU allow-list grant/list/revoke (exercises kstorage + compat_copy_to_user) */
    struct su_profile prof;
    memset(&prof, 0, sizeof(prof));
    prof.uid = 65534;
    prof.to_uid = 0;
    long rc = supercall(key, SUPERCALL_SU_GRANT_UID, (long)&prof, 0, 0, 0);
    long nums = supercall(key, SUPERCALL_SU_NUMS, 0, 0, 0, 0);
    uid_t uids[16];
    memset(uids, 0, sizeof(uids));
    long list_rc = supercall(key, SUPERCALL_SU_LIST, (long)uids, 16, 0, 0);
    long rev_rc = supercall(key, SUPERCALL_SU_REVOKE_UID, 65534, 0, 0, 0);
    if (rc == 0 && nums >= 1 && list_rc >= 1 && rev_rc == 0) {
        printf("[KP_SMOKE] PASS su_allow nums=%ld list_rc=%ld first_uid=%u\n", nums, list_rc, uids[0]);
    } else {
        printf("[KP_SMOKE] FAIL su_allow grant=%ld nums=%ld list=%ld revoke=%ld errno=%d\n",
               rc, nums, list_rc, rev_rc, errno);
        failures++;
    }

    /* 4. SUPERCALL_SU escalation from unprivileged uid 65534 -> 0 */
    pid_t pid = fork();
    if (pid < 0) {
        printf("[KP_SMOKE] FAIL fork errno=%d\n", errno);
        failures++;
    } else if (pid == 0) {
        if (setgid(65534) != 0 || setuid(65534) != 0 || getuid() != 65534) {
            _exit(2);
        }
        struct su_profile su_prof;
        memset(&su_prof, 0, sizeof(su_prof));
        su_prof.uid = 65534;
        su_prof.to_uid = 0;
        long su_rc = supercall(key, SUPERCALL_SU, (long)&su_prof, 0, 0, 0);
        if (su_rc != 0 || getuid() != 0) {
            fprintf(stderr, "[KP_SMOKE] child su failed rc=%ld uid=%d errno=%d\n", su_rc, getuid(), errno);
            _exit(3);
        }
        _exit(0);
    } else {
        int status = 0;
        waitpid(pid, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            printf("[KP_SMOKE] PASS su escalation 65534->0\n");
        } else {
            printf("[KP_SMOKE] FAIL su escalation status=0x%x\n", status);
            failures++;
        }
    }

    /* 5. KPM load / list / control / unload (exercises ELF reloc + kpm/kallsym) */
    if (access(kpm_path, R_OK) == 0) {
        struct kpm_load_result kpm_res;
        memset(&kpm_res, 0, sizeof(kpm_res));
        long lrc = supercall(key, SUPERCALL_KPM_LOAD, (long)kpm_path, (long)"qemu-smoke", (long)&kpm_res, 0);
        long knums = supercall(key, SUPERCALL_KPM_NUMS, 0, 0, 0, 0);
        char list_buf[256];
        memset(list_buf, 0, sizeof(list_buf));
        long klrc = supercall(key, SUPERCALL_KPM_LIST, (long)list_buf, sizeof(list_buf), 0, 0);
        char ctl_out[128];
        memset(ctl_out, 0, sizeof(ctl_out));
        long crc = supercall(key, SUPERCALL_KPM_CONTROL, (long)"kpm-hello-demo", (long)"ping", (long)ctl_out,
                             sizeof(ctl_out));
        long urc = supercall(key, SUPERCALL_KPM_UNLOAD, (long)"kpm-hello-demo", 0, 0, 0);
        if (lrc == 0 && knums >= 1 && klrc > 0 && crc == 0 && strncmp(ctl_out, "echo: ping", 10) == 0 && urc == 0) {
            printf("[KP_SMOKE] PASS kpm load/list/ctl/unload nums=%ld ctl_out=\"%s\" list=%s\n", knums, ctl_out,
                   list_buf);
        } else {
            printf("[KP_SMOKE] FAIL kpm load=%ld code=%d(%s) nums=%ld list=%ld ctl=%ld(%s) unload=%ld\n",
                   lrc, kpm_res.code, kpm_res.message, knums, klrc, crc, ctl_out, urc);
            failures++;
        }
    } else {
        printf("[KP_SMOKE] SKIP kpm check (%s not present)\n", kpm_path);
    }

    /* 6. Dump KP bootlog into kernel ring buffer */
    supercall(key, SUPERCALL_BOOTLOG, 0, 0, 0, 0);

    if (failures == 0) {
        printf("[KP_SMOKE] ALL PASSED\n");
        return 0;
    }
    printf("[KP_SMOKE] FAILED (%d check(s))\n", failures);
    return 1;
}
