#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fib_rules.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BASE_DIR    "/data/adb/tailscale"
#define BIN_TSD     BASE_DIR "/bin/tailscaled"
#define STATE_PATH  BASE_DIR "/state/tailscaled.state"
#define SOCK_PATH   BASE_DIR "/run/tailscaled.sock"
#define KEEPER_PID  BASE_DIR "/run/keeper.pid"
#define TSD_PID     BASE_DIR "/run/tailscaled.pid"
#define LOG_PATH    BASE_DIR "/log/tailscaled.log"
#define LOG_OLD     BASE_DIR "/log/tailscaled.log.1"
#define RESOLV_SRC  BASE_DIR "/etc/resolv.conf"
#define RESOLV_TMPD "/dev/.ts_etc"
#define RESOLV_TMPF "/dev/.ts_etc/resolv.conf"
#define NO_TUNE_FLG BASE_DIR "/disable_tuning"

#define TARGET_PREF   5250U
#define TARGET_MARK   0x80000U
#define TARGET_MASK   0xff0000U
#define MAX_LOG_BYTES (1024 * 1024)

static volatile int g_running = 1;
static pid_t g_child = -1;
static uint32_t g_nl_seq = 1;

static void write_str_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    ssize_t n = write(fd, val, strlen(val));
    (void)n;
    close(fd);
}

static void write_sysctl(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    ssize_t n = write(fd, val, strlen(val));
    (void)n;
    close(fd);
}

static void write_pid_file(const char *path, pid_t pid) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d\n", (int)pid);
    write_str_file(path, buf);
}

static void log_msg(const char *msg) {
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[256];
    int len = snprintf(buf, sizeof(buf), "[%04d-%02d-%02d %02d:%02d:%02d] [ts-keeper] %s\n",
                       tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                       tm.tm_hour, tm.tm_min, tm.tm_sec, msg);
    if (len > 0) {
        ssize_t n = write(fd, buf, (size_t)len);
        (void)n;
    }
    close(fd);
}

static void apply_kernel_tuning(void) {
    if (access(NO_TUNE_FLG, F_OK) == 0) return;

    /* Network stack: FQ + BBR (falls back gracefully if BBR is not compiled in) */
    write_sysctl("/proc/sys/net/core/default_qdisc", "fq");
    write_sysctl("/proc/sys/net/ipv4/tcp_congestion_control", "bbr");
    write_sysctl("/proc/sys/net/ipv4/tcp_fastopen", "3");
    write_sysctl("/proc/sys/net/ipv4/tcp_mtu_probing", "1");
    write_sysctl("/proc/sys/net/core/rmem_default", "524288");
    write_sysctl("/proc/sys/net/core/wmem_default", "524288");

    /* Memory subsystem: MGLRU hot-page TTL, THP madvise, balanced VM watermarks */
    write_sysctl("/sys/kernel/mm/lru_gen/min_ttl_ms", "1000");
    write_sysctl("/sys/kernel/mm/transparent_hugepage/enabled", "madvise");
    write_sysctl("/proc/sys/vm/swappiness", "60");
    write_sysctl("/proc/sys/vm/vfs_cache_pressure", "60");
    write_sysctl("/proc/sys/vm/watermark_scale_factor", "15");
    write_sysctl("/proc/sys/vm/dirty_ratio", "15");
    write_sysctl("/proc/sys/vm/dirty_background_ratio", "5");
    write_sysctl("/proc/sys/vm/dirty_expire_centisecs", "1500");
    write_sysctl("/proc/sys/vm/dirty_writeback_centisecs", "500");
    write_sysctl("/proc/sys/vm/stat_interval", "10");
}

static void ensure_env_dirs(void) {
    mkdir(BASE_DIR "/state", 0755);
    mkdir(BASE_DIR "/run", 0755);
    mkdir(BASE_DIR "/tmp", 0755);
    mkdir(BASE_DIR "/home", 0755);
    mkdir(BASE_DIR "/log", 0755);
    mkdir(BASE_DIR "/etc", 0755);

    struct stat st;
    if (stat("/dev/net/tun", &st) != 0 && stat("/dev/tun", &st) == 0) {
        mkdir("/dev/net", 0755);
        symlink("../tun", "/dev/net/tun");
    }
}

static void rotate_log(void) {
    struct stat st;
    if (stat(LOG_PATH, &st) == 0 && st.st_size > MAX_LOG_BYTES) {
        rename(LOG_PATH, LOG_OLD);
    }
}

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { close(in); return -1; }
    char buf[1024];
    ssize_t r;
    while ((r = read(in, buf, sizeof(buf))) > 0) {
        ssize_t w = write(out, buf, (size_t)r);
        (void)w;
    }
    close(in);
    close(out);
    return 0;
}

static void send_del_rule_5250(int nl_fd, uint8_t family) {
    struct {
        struct nlmsghdr nh;
        struct fib_rule_hdr frh;
        char attrbuf[128];
    } req;

    memset(&req, 0, sizeof(req));
    req.nh.nlmsg_len = NLMSG_LENGTH(sizeof(struct fib_rule_hdr));
    req.nh.nlmsg_type = RTM_DELRULE;
    req.nh.nlmsg_flags = NLM_F_REQUEST;
    req.nh.nlmsg_seq = ++g_nl_seq;
    req.nh.nlmsg_pid = 0;

    req.frh.family = family;
    req.frh.action = FR_ACT_UNREACHABLE;

    struct rtattr *rta;
    uint32_t pref = TARGET_PREF;
    uint32_t mark = TARGET_MARK;
    uint32_t mask = TARGET_MASK;

    rta = (struct rtattr *)(((char *)&req) + NLMSG_ALIGN(req.nh.nlmsg_len));
    rta->rta_type = FRA_PRIORITY;
    rta->rta_len = RTA_LENGTH(sizeof(pref));
    memcpy(RTA_DATA(rta), &pref, sizeof(pref));
    req.nh.nlmsg_len = NLMSG_ALIGN(req.nh.nlmsg_len) + RTA_ALIGN(rta->rta_len);

    rta = (struct rtattr *)(((char *)&req) + NLMSG_ALIGN(req.nh.nlmsg_len));
    rta->rta_type = FRA_FWMARK;
    rta->rta_len = RTA_LENGTH(sizeof(mark));
    memcpy(RTA_DATA(rta), &mark, sizeof(mark));
    req.nh.nlmsg_len = NLMSG_ALIGN(req.nh.nlmsg_len) + RTA_ALIGN(rta->rta_len);

    rta = (struct rtattr *)(((char *)&req) + NLMSG_ALIGN(req.nh.nlmsg_len));
    rta->rta_type = FRA_FWMASK;
    rta->rta_len = RTA_LENGTH(sizeof(mask));
    memcpy(RTA_DATA(rta), &mask, sizeof(mask));
    req.nh.nlmsg_len = NLMSG_ALIGN(req.nh.nlmsg_len) + RTA_ALIGN(rta->rta_len);

    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    sendto(nl_fd, &req, req.nh.nlmsg_len, 0, (struct sockaddr *)&sa, sizeof(sa));
}

static void handle_netlink(int nl_fd) {
    char buf[8192];
    ssize_t len = recv(nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (len <= 0) return;

    struct nlmsghdr *nh;
    for (nh = (struct nlmsghdr *)buf; NLMSG_OK(nh, (size_t)len); nh = NLMSG_NEXT(nh, len)) {
        if (nh->nlmsg_type != RTM_NEWRULE) continue;
        if (nh->nlmsg_len < NLMSG_LENGTH(sizeof(struct fib_rule_hdr))) continue;

        struct fib_rule_hdr *frh = (struct fib_rule_hdr *)NLMSG_DATA(nh);
        if (frh->action != FR_ACT_UNREACHABLE) continue;
        if (frh->family != AF_INET && frh->family != AF_INET6) continue;

        int attrlen = (int)nh->nlmsg_len - (int)NLMSG_LENGTH(sizeof(struct fib_rule_hdr));
        struct rtattr *rta = (struct rtattr *)(((char *)frh) + NLMSG_ALIGN(sizeof(struct fib_rule_hdr)));
        uint32_t pref = 0;
        for (; RTA_OK(rta, attrlen); rta = RTA_NEXT(rta, attrlen)) {
            if (rta->rta_type == FRA_PRIORITY && RTA_PAYLOAD(rta) == sizeof(uint32_t)) {
                memcpy(&pref, RTA_DATA(rta), sizeof(uint32_t));
                break;
            }
        }
        if (pref == TARGET_PREF) {
            send_del_rule_5250(nl_fd, frh->family);
        }
    }
}

static pid_t spawn_tailscaled(void) {
    ensure_env_dirs();
    rotate_log();
    unlink(SOCK_PATH);

    pid_t pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);

        write_sysctl("/proc/self/oom_score_adj", "-1000");

        int logfd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            if (logfd > 2) close(logfd);
        }
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2) close(devnull);
        }

        if (access("/etc/resolv.conf", R_OK) != 0) {
            mkdir(RESOLV_TMPD, 0755);
            copy_file(RESOLV_SRC, RESOLV_TMPF);
            if (unshare(CLONE_NEWNS) == 0) {
                mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
                mount("overlay", "/system/etc", "overlay", 0,
                      "lowerdir=" RESOLV_TMPD ":/system/etc");
            }
        }

        setenv("PATH", "/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/magisk:" BASE_DIR "/bin", 1);
        setenv("TMPDIR", BASE_DIR "/tmp", 1);
        setenv("HOME", BASE_DIR "/home", 1);
        setenv("TS_DEBUG_FIREWALL_MODE", "iptables", 1);
        setenv("GOMEMLIMIT", "18MiB", 1);
        setenv("GOGC", "20", 1);
        setenv("GODEBUG", "madvdontneed=1", 1);
        setenv("GOMAXPROCS", "2", 1);
        if (access("/apex/com.android.conscrypt/cacerts", R_OK) == 0) {
            setenv("SSL_CERT_DIR", "/apex/com.android.conscrypt/cacerts", 1);
        } else {
            setenv("SSL_CERT_DIR", "/system/etc/security/cacerts", 1);
        }

        char *const argv[] = {
            BIN_TSD,
            "--tun=tailscale0",
            "--state=" STATE_PATH,
            "--socket=" SOCK_PATH,
            "--port=41641",
            "--no-logs-no-support",
            NULL
        };
        execv(BIN_TSD, argv);
        _exit(127);
    }

    write_pid_file(TSD_PID, pid);
    return pid;
}

static void stop_child(void) {
    if (g_child <= 0) return;
    kill(g_child, SIGTERM);
    for (int i = 0; i < 30; i++) {
        if (waitpid(g_child, NULL, WNOHANG) == g_child) {
            g_child = -1;
            unlink(TSD_PID);
            return;
        }
        usleep(100000);
    }
    kill(g_child, SIGKILL);
    waitpid(g_child, NULL, 0);
    g_child = -1;
    unlink(TSD_PID);
}

int main(void) {
    ensure_env_dirs();
    write_sysctl("/proc/self/oom_score_adj", "-1000");
    apply_kernel_tuning();
    write_pid_file(KEEPER_PID, getpid());

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (sfd < 0) return 1;

    int nl_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (nl_fd < 0) return 1;

    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = 0;
    if (bind(nl_fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) return 1;

    int g4 = RTNLGRP_IPV4_RULE, g6 = RTNLGRP_IPV6_RULE;
    setsockopt(nl_fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &g4, sizeof(g4));
    setsockopt(nl_fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &g6, sizeof(g6));

    send_del_rule_5250(nl_fd, AF_INET);
    send_del_rule_5250(nl_fd, AF_INET6);

    log_msg("ts-keeper started (pure C netlink + supervisor)");

    time_t last_start = time(NULL);
    int backoff_sec = 3;
    g_child = spawn_tailscaled();

    struct pollfd pfds[2];
    pfds[0].fd = nl_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = sfd;
    pfds[1].events = POLLIN;

    time_t respawn_at = 0;

    while (g_running) {
        int timeout_ms = -1;
        if (respawn_at > 0) {
            time_t now = time(NULL);
            if (now >= respawn_at) {
                respawn_at = 0;
                last_start = now;
                log_msg("respawning tailscaled");
                g_child = spawn_tailscaled();
                send_del_rule_5250(nl_fd, AF_INET);
                send_del_rule_5250(nl_fd, AF_INET6);
                continue;
            }
            timeout_ms = (int)((respawn_at - now) * 1000);
        }

        int n = poll(pfds, 2, timeout_ms);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) continue;

        if (pfds[0].revents & POLLIN) {
            handle_netlink(nl_fd);
        }

        if (pfds[1].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof(si)) == sizeof(si)) {
                if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                    g_running = 0;
                    break;
                } else if (si.ssi_signo == SIGCHLD) {
                    int status = 0;
                    pid_t w;
                    while ((w = waitpid(-1, &status, WNOHANG)) > 0) {
                        if (w == g_child) {
                            g_child = -1;
                            unlink(TSD_PID);
                            time_t now = time(NULL);
                            if (now - last_start > 60) backoff_sec = 3;
                            else if (backoff_sec < 15) backoff_sec += 2;
                            char m[96];
                            snprintf(m, sizeof(m), "tailscaled exited (status=%d), restarting in %ds",
                                     status, backoff_sec);
                            log_msg(m);
                            respawn_at = now + backoff_sec;
                        }
                    }
                }
            }
        }
    }

    log_msg("ts-keeper stopping");
    stop_child();
    unlink(SOCK_PATH);
    unlink(KEEPER_PID);
    close(nl_fd);
    close(sfd);
    return 0;
}
