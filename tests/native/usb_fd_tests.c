#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include "driver_vive.android_fd.h"

static int fd_count(void) {
    DIR *dir = opendir("/proc/self/fd");
    assert(dir);
    int count = 0;
    while (readdir(dir)) count++;
    closedir(dir);
    return count;
}

int main(void) {
    int initial = fd_count();
    for (int i=0;i<1000;++i) {
        int channel[2];
        assert(pipe2(channel,O_CLOEXEC)==0);
        SurviveAndroidFd fd=survive_android_fd_empty();
        assert(survive_android_fd_acquire(&fd,-1)==-1);
        assert(survive_android_fd_acquire(&fd,channel[0])==0);
        assert(fd.owned!=channel[0]);
        assert(fcntl(fd.owned,F_GETFD)&FD_CLOEXEC);
        assert(survive_android_fd_acquire(&fd,channel[0])==-1);
        close(channel[0]); /* Android closes its connection on detach. */
        int unrelated=open("/dev/null",O_RDONLY|O_CLOEXEC);
        assert(unrelated==channel[0]); /* force immediate source-fd reuse */
        char c=0;
        assert(write(channel[1],"x",1)==1);
        assert(read(fd.owned,&c,1)==1 && c=='x');
        int old_owned=fd.owned;
        /* Simulated wrapper teardown has finished before release. */
        survive_android_fd_release(&fd);
        assert(fd.source==-1 && fd.owned==-1);
        errno=0;
        assert(fcntl(old_owned,F_GETFD)==-1 && errno==EBADF);
        assert(fcntl(unrelated,F_GETFD)>=0); /* never closes reused Java number */
        int replacement=dup(unrelated);
        survive_android_fd_release(&fd); /* idempotent, no double close */
        assert(fcntl(replacement,F_GETFD)>=0);
        close(replacement);close(unrelated);close(channel[1]);
    }
    assert(fd_count()==initial);
    puts("PASS 1000 fd-ownership cycles: caller close, descriptor reuse, CLOEXEC, invalid acquisition, idempotent cleanup, no fd leaks");
    return 0;
}
