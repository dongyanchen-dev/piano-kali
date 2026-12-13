// SPDX-License-Identifier: GPL-2.0-only
/* ARM64 Bionic diagnostic for the stock piano HAL. Device tests never select
 * an active group, enumerate templates, or start enrollment/authentication.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>

#define HAL_PATH "/opt/andsim/fingerprint.goodix.so"
#define DEVICE_PATH "/dev/xiaomi-fp"
#define MODULE_TAG UINT32_C(0x48574d54)
#define DEVICE_TAG UINT32_C(0x48574454)
#define PIANO_API UINT16_C(0x0201)

/* Common libhardware ABI only. The vendor function table after the common
 * header has a different order from the public fingerprint_device_t.
 */
struct module;
struct device {
    uint32_t tag, version;
    const struct module *module;
    uint64_t reserved[12];
    int (*close)(struct device *);
};
struct module_methods {
    int (*open)(const struct module *, const char *, struct device **);
};
struct module {
    uint32_t tag;
    uint16_t api, hal_api;
    const char *id, *name, *author;
    const struct module_methods *methods;
    void *dso;
    uint64_t reserved[25];
};

_Static_assert(sizeof(struct module) == 248, "unexpected module ABI");
_Static_assert(offsetof(struct device, close) == 112, "unexpected device ABI");

static int check_control_device(void)
{
    int fd = open(DEVICE_PATH, O_RDWR | O_CLOEXEC);
    if (fd == -1) {
        perror("xiaomi-fp open");
        return 1;
    }
    uint8_t route = 0, update = 0xff;
    int rc = 1;
    if (ioctl(fd, _IO('g', 37)) < 0)
        perror("request resource");
    else if (ioctl(fd, _IOR('g', 0, uint8_t), &route) < 0)
        perror("get event route");
    else if (ioctl(fd, _IOR('g', 11, uint8_t), &update) < 0)
        perror("get firmware update flag");
    else if (route != 25 || update != 0)
        fprintf(stderr, "unexpected route or firmware update required\n");
    else
        rc = 0;
    if (close(fd) != 0)
        rc = 1;
    return rc;
}

static int check_session(const struct module *module)
{
    if (check_control_device())
        return 3;
    struct device *device = NULL;
    errno = 0;
    int rc = module->methods->open(module, module->id, &device);
    if (rc || !device) {
        fprintf(stderr, "vendor HAL open failed: rc=%d errno=%d\n", rc, errno);
        return 4;
    }
    if (device->tag != DEVICE_TAG || device->module != module ||
        device->version != PIANO_API || !device->close) {
        fprintf(stderr, "unexpected hardware device ABI\n");
        return 5;
    }
    rc = device->close(device);
    if (rc) {
        fprintf(stderr, "vendor HAL close failed: rc=%d\n", rc);
        return 6;
    }
    puts("vendor HAL open and close succeeded");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "--inspect") && strcmp(argv[1], "--open"))) {
        fprintf(stderr, "usage: piano-goodix-hal --inspect|--open\n");
        return 64;
    }
    const struct rlimit lim = {0, 0};
    if (setrlimit(RLIMIT_CORE, &lim) != 0)
        return 1;
    void *lib = dlopen(HAL_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "cannot load stock fingerprint HAL: %s\n", dlerror());
        return 1;
    }
    const struct module *module = dlsym(lib, "HMI");
    if (!module || module->tag != MODULE_TAG || module->api != PIANO_API ||
        !module->id || strcmp(module->id, "fingerprint") ||
        !module->author || strcmp(module->author, "Goodix") ||
        !module->methods || !module->methods->open) {
        fprintf(stderr, "unexpected Goodix HMI descriptor\n");
        return 2;
    }
    puts("Goodix fingerprint HMI 2.1 descriptor verified");
    fflush(stdout);
    /* Keep the vendor libraries mapped until process exit: they may start
     * Binder workers from their open callback. */
    return !strcmp(argv[1], "--open") ? check_session(module) : 0;
}
