#pragma once
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <string.h>
#include <stdio.h>

static char g_crash_log_path[512] = "/sdcard/Android/data/com.port.simpsonshitandrun/files/native_crash.txt";

static inline void nc_write_raw(const char* msg) {
    if (!msg) return;
    int fd = open(g_crash_log_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        ssize_t unused = write(fd, msg, strlen(msg));
        (void)unused;
        close(fd);
    }
}

static inline void nc_log(const char* msg) {
    nc_write_raw(msg);
    nc_write_raw("\n");
}

static void nc_signal_handler(int sig, siginfo_t* info, void* ctx) {
    (void)ctx;
    char buf[256];
    const char* name = "UNKNOWN";
    if (sig == SIGSEGV) name = "SIGSEGV";
    else if (sig == SIGABRT) name = "SIGABRT";
    else if (sig == SIGBUS) name = "SIGBUS";
    else if (sig == SIGFPE) name = "SIGFPE";
    else if (sig == SIGILL) name = "SIGILL";
    int n = snprintf(buf, sizeof(buf),
                     "\n=== NATIVE CRASH ===\nsignal=%s (%d) code=%d fault_addr=%p\n",
                     name, sig, info ? info->si_code : -1, info ? info->si_addr : nullptr);
    if (n > 0) {
        int fd = open(g_crash_log_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (fd >= 0) {
            ssize_t unused = write(fd, buf, (size_t)n);
            (void)unused;
            close(fd);
        }
    }
    _exit(128 + sig);
}

static inline void nc_init(const char* ext_dir) {
    if (ext_dir && ext_dir[0] != '\0') {
        snprintf(g_crash_log_path, sizeof(g_crash_log_path), "%s/native_crash.txt", ext_dir);
    }
    int fd = open(g_crash_log_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        const char* hdr = "=== PS2 NATIVE START ===\n";
        ssize_t unused = write(fd, hdr, strlen(hdr));
        (void)unused;
        close(fd);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = nc_signal_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
}
