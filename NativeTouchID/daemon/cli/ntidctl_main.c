//
// ntidctl_main.c
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define NTID_CONTROL_SOCKET_PATH "/var/run/ntid.sock"

static int writeAll(int fd, const char *buf, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        written += (size_t)n;
    }
    return 0;
}

int main(int argc, char *argv[]) {
    char cmd[256] = {0};
    if (argc < 2) {
        strlcpy(cmd, "status", sizeof(cmd));
    } else {
        for (int i = 1; i < argc; i++) {
            if (i > 1)
                strlcat(cmd, " ", sizeof(cmd));
            strlcat(cmd, argv[i], sizeof(cmd));
        }
    }
    strlcat(cmd, "\n", sizeof(cmd));

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strlcpy(addr.sun_path, NTID_CONTROL_SOCKET_PATH, sizeof(addr.sun_path));

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "ntidctl: failed to connect to %s: %s\n", NTID_CONTROL_SOCKET_PATH, strerror(errno));
        close(fd);
        return 1;
    }

    if (writeAll(fd, cmd, strlen(cmd)) != 0) {
        perror("write");
        close(fd);
        return 1;
    }

    char resp[4096];
    for (;;) {
        ssize_t n = read(fd, resp, sizeof(resp) - 1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        resp[n] = '\0';
        fputs(resp, stdout);
    }

    close(fd);
    return 0;
}
