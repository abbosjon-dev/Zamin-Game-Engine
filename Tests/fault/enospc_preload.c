// A full disk for chosen files, without a small file system (Tests/crash_recovery_test.py, docs/Quality.md#fault-injection):
// an LD_PRELOAD library whose write() / writev() / pwrite() / copy_file_range() / sendfile() fail with ENOSPC ("No space left on device") for the
// files whose path contains ZAMIN_FAULT_ENOSPC, once ZAMIN_FAULT_ENOSPC_AFTER bytes (default 0) have gone to such
// files - as a disk that fills up in the middle of a save does. Other files (the log, sockets, the X server) are
// written as usual. Every refused write is counted; the count is written to ZAMIN_FAULT_REPORT at exit.
// ZAMIN_FAULT_SLOW=<text> (+ ZAMIN_FAULT_SLOW_US=<microseconds>, 20000) makes the writes to such files slow instead: 64 KiB
// at a time with a pause after each, so a test can kill the program while a save is half written.
//
//   cc -shared -fPIC -O2 -o enospc_preload.so Tests/fault/enospc_preload.c -ldl
//   LD_PRELOAD=$PWD/enospc_preload.so ZAMIN_FAULT_ENOSPC=/Assets/Scenes/ ZaminEditor ...
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

static ssize_t (*real_write)(int, const void*, size_t);
static ssize_t (*real_writev)(int, const struct iovec*, int);
static ssize_t (*real_pwrite)(int, const void*, size_t, off_t);
static ssize_t (*real_copy_file_range)(int, off_t*, int, off_t*, size_t, unsigned int);
static ssize_t (*real_sendfile)(int, int, off_t*, size_t);
static const char* s_pattern;
static const char* s_slow;
static long s_slowUs;
static long long s_after, s_written, s_refused;

static void setup(void)
{
    if (!real_write)
    {
        real_write = (ssize_t(*)(int, const void*, size_t))dlsym(RTLD_NEXT, "write");
        real_writev = (ssize_t(*)(int, const struct iovec*, int))dlsym(RTLD_NEXT, "writev");
        real_pwrite = (ssize_t(*)(int, const void*, size_t, off_t))dlsym(RTLD_NEXT, "pwrite");
        real_copy_file_range = (ssize_t(*)(int, off_t*, int, off_t*, size_t, unsigned int))dlsym(RTLD_NEXT, "copy_file_range");
        real_sendfile = (ssize_t(*)(int, int, off_t*, size_t))dlsym(RTLD_NEXT, "sendfile");
        s_pattern = getenv("ZAMIN_FAULT_ENOSPC");
        s_slow = getenv("ZAMIN_FAULT_SLOW");
        const char* slowUs = getenv("ZAMIN_FAULT_SLOW_US");
        s_slowUs = slowUs ? atol(slowUs) : 20000;
        const char* after = getenv("ZAMIN_FAULT_ENOSPC_AFTER");
        s_after = after ? atoll(after) : 0;
    }
}

static int matches(int fd, const char* pattern)
{
    if (!pattern || !*pattern || fd < 0)
        return 0;
    char link[64], path[4096];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t n = readlink(link, path, sizeof(path) - 1);
    if (n <= 0)
        return 0;
    path[n] = '\0';
    return strstr(path, pattern) != NULL;
}

// A slow file: the bytes 64 KiB at a time, a pause after each piece.
static ssize_t slow_write(int fd, const char* data, size_t bytes)
{
    size_t done = 0;
    while (done < bytes)
    {
        const size_t piece = bytes - done < 65536 ? bytes - done : 65536;
        const ssize_t n = real_write(fd, data + done, piece);
        if (n < 0)
            return done ? (ssize_t)done : n;
        done += (size_t)n;
        usleep((useconds_t)s_slowUs);
    }
    return (ssize_t)done;
}

// Whether a write of `bytes` to `fd` is refused (the file's path holds the pattern and the budget is spent).
static int refuse(int fd, size_t bytes)
{
    if (!matches(fd, s_pattern))
        return 0;
    if (s_written + (long long)bytes <= s_after)
    {
        s_written += (long long)bytes;
        return 0;
    }
    s_refused++;
    return 1;
}

ssize_t write(int fd, const void* data, size_t bytes)
{
    setup();
    if (refuse(fd, bytes))
    {
        errno = ENOSPC;
        return -1;
    }
    if (matches(fd, s_slow))
        return slow_write(fd, (const char*)data, bytes);
    return real_write(fd, data, bytes);
}

ssize_t writev(int fd, const struct iovec* parts, int count)
{
    setup();
    size_t bytes = 0;
    for (int i = 0; i < count; i++)
        bytes += parts[i].iov_len;
    if (refuse(fd, bytes))
    {
        errno = ENOSPC;
        return -1;
    }
    if (matches(fd, s_slow))
    {
        ssize_t total = 0;
        for (int i = 0; i < count; i++)
        {
            const ssize_t n = slow_write(fd, (const char*)parts[i].iov_base, parts[i].iov_len);
            if (n < 0)
                return total ? total : n;
            total += n;
            if ((size_t)n < parts[i].iov_len)
                break;
        }
        return total;
    }
    return real_writev(fd, parts, count);
}

ssize_t pwrite(int fd, const void* data, size_t bytes, off_t offset)
{
    setup();
    if (refuse(fd, bytes))
    {
        errno = ENOSPC;
        return -1;
    }
    return real_pwrite(fd, data, bytes, offset);
}

// File copies that never pass through write() (std::filesystem::copy uses them): the destination decides.
ssize_t copy_file_range(int in, off_t* inOffset, int out, off_t* outOffset, size_t bytes, unsigned int flags)
{
    setup();
    if (refuse(out, bytes))
    {
        errno = ENOSPC;
        return -1;
    }
    return real_copy_file_range(in, inOffset, out, outOffset, bytes, flags);
}

ssize_t sendfile(int out, int in, off_t* offset, size_t bytes)
{
    setup();
    if (refuse(out, bytes))
    {
        errno = ENOSPC;
        return -1;
    }
    return real_sendfile(out, in, offset, bytes);
}

__attribute__((destructor)) static void report(void)
{
    const char* file = getenv("ZAMIN_FAULT_REPORT");
    if (!file || !*file || !s_refused)
        return;
    FILE* out = fopen(file, "a");
    if (out)
    {
        fprintf(out, "pid=%d refused=%lld\n", (int)getpid(), s_refused);
        fclose(out);
    }
}
