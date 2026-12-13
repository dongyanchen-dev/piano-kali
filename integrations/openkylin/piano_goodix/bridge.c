// SPDX-License-Identifier: GPL-2.0-only
/* glibc-side client for the Bionic Goodix helper. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <biometric_common.h>

#define BRIDGE_API 1
#define BRIDGE_SOCKET "/run/piano-fingerprint/goodix.sock"
#define BRIDGE_TIMEOUT_MS 45000

struct piano_bridge {
    uint32_t api_version;
    int (*probe)(void);
    int (*open)(void);
    int (*close)(void);
    int (*capture)(char **data, size_t *len);
    int (*enroll)(int uid, int idx, const char *name);
    int (*verify)(int uid, int idx);
    int (*identify)(int uid, int start, int end, int *matched);
    int (*stop)(int timeout_ms);
    int (*remove)(int uid, int start, int end);
    feature_info *(*list)(int uid, int start, int end);
};

static int connect_bridge(void)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct timeval tv = { .tv_sec = BRIDGE_TIMEOUT_MS / 1000 };
    int fd;

    if (strlen(BRIDGE_SOCKET) >= sizeof(addr.sun_path))
        return -ENAMETOOLONG;
    strcpy(addr.sun_path, BRIDGE_SOCKET);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr))) {
        int err = -errno;

        close(fd);
        return err;
    }
    return fd;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;

    while (len) {
        ssize_t n = write(fd, p, len);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (!n)
            return -EIO;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_line(int fd, char *line, size_t size)
{
    size_t used = 0;

    while (used + 1 < size) {
        char c;
        ssize_t n = read(fd, &c, 1);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (!n)
            return -ECONNRESET;
        if (c == '\n') {
            line[used] = '\0';
            return 0;
        }
        line[used++] = c;
    }
    return -EMSGSIZE;
}

static int command(const char *cmd, char *reply, size_t size)
{
    int fd = connect_bridge();
    int ret;

    if (fd < 0)
        return fd;
    ret = write_all(fd, cmd, strlen(cmd));
    if (!ret)
        ret = write_all(fd, "\n", 1);
    if (!ret)
        ret = read_line(fd, reply, size);
    close(fd);
    return ret;
}

static int parse_result(const char *reply)
{
    char *end;
    long value;

    if (!strcmp(reply, "OK"))
        return 0;
    if (strncmp(reply, "ERR ", 4))
        return -EPROTO;
    errno = 0;
    value = strtol(reply + 4, &end, 10);
    if (errno || *end || value <= 0 || value > 4096)
        return -EPROTO;
    return -(int)value;
}

static int rpc(const char *cmd, int *value)
{
    char reply[64];
    int ret = command(cmd, reply, sizeof(reply));

    if (ret)
        return ret;
    if (value && reply[0] == 'V') {
        char *end;
        long parsed;

        if (reply[1] != ' ')
            return -EPROTO;
        errno = 0;
        parsed = strtol(reply + 2, &end, 10);
        if (errno || *end)
            return -EPROTO;
        *value = (int)parsed;
        return 0;
    }
    return parse_result(reply);
}

static int bridge_probe(void)
{
    int value = 0;
    int ret = rpc("PING", &value);

    return ret ? ret : value;
}

static int bridge_open(void)
{
    return rpc("OPEN", NULL);
}

static int bridge_close(void)
{
    return rpc("CLOSE", NULL);
}

static int bridge_capture(char **data, size_t *len)
{
    char reply[64];
    int fd;
    int written = 0;
    int ret = -EIO;

    *data = NULL;
    *len = 0;
    fd = connect_bridge();
    if (fd < 0)
        return fd;
    if (write_all(fd, "CAPTURE\n", 8))
        goto out;
    if (read_line(fd, reply, sizeof(reply)))
        goto out;
    if (parse_result(reply))
        goto out;
    if (sscanf(reply, "OK %d", &written) != 1 || written <= 0 || written > 65536)
        goto out;
    *data = malloc((size_t)written);
    if (!*data) {
        ret = -ENOMEM;
        goto out;
    }
    if (read_line(fd, reply, sizeof(reply)))
        goto fail;
    if (read(fd, *data, (size_t)written) != written)
        goto fail;
    *len = (size_t)written;
    ret = 0;
    goto out;
fail:
    free(*data);
    *data = NULL;
out:
    close(fd);
    return ret;
}

static int bridge_enroll(int uid, int idx, const char *name)
{
    char cmd[320];

    (void)name;
    if (uid < 0 || idx < 0)
        return -EINVAL;
    snprintf(cmd, sizeof(cmd), "ENROLL %d %d", uid, idx);
    return rpc(cmd, NULL);
}

static int bridge_verify(int uid, int idx)
{
    char cmd[64];
    int value = -1;
    int ret;

    if (uid < 0 || idx < 0)
        return -EINVAL;
    snprintf(cmd, sizeof(cmd), "VERIFY %d %d", uid, idx);
    ret = rpc(cmd, &value);
    return ret ? ret : value;
}

static int bridge_identify(int uid, int start, int end, int *matched)
{
    char cmd[96];
    int value = -1;
    int ret;

    if (uid < 0 || start < 0 || end < start)
        return -EINVAL;
    snprintf(cmd, sizeof(cmd), "IDENTIFY %d %d %d", uid, start, end);
    ret = rpc(cmd, &value);
    if (!ret && matched)
        *matched = value;
    return ret;
}

static int bridge_stop(int timeout_ms)
{
    char cmd[64];

    snprintf(cmd, sizeof(cmd), "STOP %d", timeout_ms);
    return rpc(cmd, NULL);
}

static int bridge_remove(int uid, int start, int end)
{
    char cmd[96];

    if (uid < 0 || start < 0 || end < start)
        return -EINVAL;
    snprintf(cmd, sizeof(cmd), "REMOVE %d %d %d", uid, start, end);
    return rpc(cmd, NULL);
}

static feature_info *bridge_list(int uid, int start, int end)
{
    (void)uid;
    (void)start;
    (void)end;
    return NULL;
}

__attribute__((visibility("default")))
const struct piano_bridge piano_goodix_bridge = {
    .api_version = BRIDGE_API,
    .probe = bridge_probe,
    .open = bridge_open,
    .close = bridge_close,
    .capture = bridge_capture,
    .enroll = bridge_enroll,
    .verify = bridge_verify,
    .identify = bridge_identify,
    .stop = bridge_stop,
    .remove = bridge_remove,
    .list = bridge_list,
};
