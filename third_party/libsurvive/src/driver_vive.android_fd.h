#pragma once

/* libusb_wrap_sys_device borrows its fd; Android may close the Java fd at any
 * time after detach. Keep a native duplicate until AFTER libusb_close. */
#include <fcntl.h>
#include <unistd.h>

typedef struct {
    int source;
    int owned;
} SurviveAndroidFd;

static inline SurviveAndroidFd survive_android_fd_empty(void) {
    return (SurviveAndroidFd){.source = -1, .owned = -1};
}

static inline int survive_android_fd_acquire(SurviveAndroidFd *fd, int source) {
    if (source < 0 || fd->owned >= 0) return -1;
    int duplicate = fcntl(source, F_DUPFD_CLOEXEC, 3);
    if (duplicate < 0) return -1;
    fd->source = source;
    fd->owned = duplicate;
    return 0;
}

/* Must only run once the libusb wrapper has finished closing. Never retry
 * close on EINTR on Linux/Android: the descriptor number may already be reused. */
static inline void survive_android_fd_release(SurviveAndroidFd *fd) {
    int owned = fd->owned;
    *fd = survive_android_fd_empty();
    if (owned >= 0) close(owned);
}
