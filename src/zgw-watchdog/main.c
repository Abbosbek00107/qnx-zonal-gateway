/*
 * zgw-watchdog - starts, supervises and restarts the ZGW services.
 *
 *   zgw-watchdog [-c services.conf] [-t timeout_ms] [-- gateway args]
 *
 * Failure handling
 *   crash   a waiter thread blocks in waitpid(); when a service dies it is
 *           restarted on the next tick (with a short back-off).
 *   hang    services send a heartbeat pulse every 100 ms (MsgSendPulse to the
 *           name "zgw-watchdog").  No heartbeat for timeout_ms -> SIGKILL ->
 *           restart.  Detects dead-locks, infinite loops and stopped processes.
 *
 * Why pulses: they are asynchronous, fixed-size kernel messages - a service
 * can never block on the watchdog, and the watchdog thread receives each one
 * at the pulse's priority.  The watchdog itself runs at a high priority so a
 * runaway lower-priority process cannot starve supervision.
 *
 * QNX-specific APIs: name_attach(), MsgReceive(), pulses, timer_create
 *   (SIGEV_PULSE), posix_spawn(), waitpid(), SCHED_FIFO.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "zgw/ipc.h"
#include "zgw/util.h"
#include "zgw/watchdog.h"
#include "zgw/zgw.h"

#define MAX_ARGS        16
#define BACKOFF_MS      200
#define STARTUP_GRACE_MS 2000
#define LOG_DIR         "/tmp/zgw"

extern char **environ;

struct service {
    char name[24];
    int heartbeat;
    char ready[64];
    char args[128];
    pid_t pid;
    enum zgw_wd_state state;
    unsigned restarts;
    uint64_t started_ns;
    uint64_t last_beat_ns;
    uint64_t exited_ns;
};

static struct service svc[ZGW_WD_MAX_SERVICES];
static unsigned nsvc;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t timeout_ns = 500 * ZGW_NS_PER_MS;
static char extra_args[128];
static volatile sig_atomic_t stopping;

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[%9.3f] watchdog: ", (double)zgw_now_ns() / 1e9);
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

/* ---- configuration -------------------------------------------------------- */

static int load_config(const char *path)
{
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        perror(path);
        return -1;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp) != NULL && nsvc < ZGW_WD_MAX_SERVICES) {
        char *hash = strchr(line, '#');
        if (hash != NULL) {
            *hash = '\0';
        }
        struct service *s = &svc[nsvc];
        int consumed = 0;
        if (sscanf(line, "%23s %d %63s %n", s->name, &s->heartbeat, s->ready, &consumed) < 3) {
            continue;
        }
        char *args = line + consumed;
        args[strcspn(args, "\r\n")] = '\0';
        char *at = strstr(args, "@ARGS@");
        if (at != NULL) {
            *at = '\0';
            snprintf(s->args, sizeof(s->args), "%s%s%s", args, extra_args, at + 6);
        } else {
            snprintf(s->args, sizeof(s->args), "%s", args);
        }
        nsvc++;
    }
    fclose(fp);
    return nsvc > 0 ? 0 : -1;
}

/* ---- process control ------------------------------------------------------- */

static int spawn_service(struct service *s)
{
    char buf[sizeof(s->args)];
    char path[64];
    char *argv[MAX_ARGS + 2];
    int argc = 0;

    snprintf(path, sizeof(path), "./%s", s->name);
    argv[argc++] = path;
    snprintf(buf, sizeof(buf), "%s", s->args);
    for (char *tok = strtok(buf, " \t"); tok != NULL && argc < MAX_ARGS + 1;
         tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    argv[argc] = NULL;

    char logpath[64];
    snprintf(logpath, sizeof(logpath), LOG_DIR "/%s.log", s->name);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, logpath, O_WRONLY | O_CREAT | O_APPEND,
                                     0644);
    posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);

    /* Children start with the default scheduling, not the watchdog's priority. */
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    struct sched_param sp = {.sched_priority = 10};
    posix_spawnattr_setschedpolicy(&attr, SCHED_RR);
    posix_spawnattr_setschedparam(&attr, &sp);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM);

    pid_t pid;
    int err = posix_spawn(&pid, path, &fa, &attr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (err != EOK) {
        logmsg("spawn %s failed: %s", s->name, strerror(err));
        s->state = ZGW_WD_EXITED;
        s->exited_ns = zgw_now_ns();
        return -1;
    }
    s->pid = pid;
    s->state = s->heartbeat ? ZGW_WD_STARTING : ZGW_WD_RUNNING;
    s->started_ns = s->last_beat_ns = zgw_now_ns();
    logmsg("started %s (pid %d) %s", s->name, pid, s->args);
    return 0;
}

static void wait_ready(const struct service *s)
{
    if (strcmp(s->ready, "-") == 0) {
        return;
    }
    struct stat st;
    for (int i = 0; i < 50 && stat(s->ready, &st) != 0; i++) {
        usleep(50 * 1000);
    }
}

/* Reaps children; runs in its own thread so the main loop never blocks on it. */
static void *waiter_thread(void *arg)
{
    (void)arg;
    zgw_name_thread("waiter");
    for (;;) {
        int status;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid == -1) {
            if (errno == ECHILD) {
                usleep(100 * 1000);
            }
            continue;
        }
        pthread_mutex_lock(&lock);
        for (unsigned i = 0; i < nsvc; i++) {
            if (svc[i].pid == pid) {
                if (WIFSIGNALED(status)) {
                    logmsg("%s (pid %d) killed by signal %d", svc[i].name, pid, WTERMSIG(status));
                } else {
                    logmsg("%s (pid %d) exited with status %d", svc[i].name, pid,
                           WEXITSTATUS(status));
                }
                svc[i].pid = 0;
                svc[i].state = ZGW_WD_EXITED;
                svc[i].exited_ns = zgw_now_ns();
            }
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---- supervision ----------------------------------------------------------- */

static void supervise(void)
{
    uint64_t now = zgw_now_ns();
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < nsvc; i++) {
        struct service *s = &svc[i];
        switch (s->state) {
        case ZGW_WD_STARTING:
            if (now - s->started_ns > STARTUP_GRACE_MS * ZGW_NS_PER_MS) {
                logmsg("%s (pid %d) never sent a heartbeat - killing", s->name, s->pid);
                s->state = ZGW_WD_HUNG;
                kill(s->pid, SIGKILL);
            }
            break;
        case ZGW_WD_RUNNING:
            if (s->heartbeat && now - s->last_beat_ns > timeout_ns) {
                logmsg("%s (pid %d) HUNG: no heartbeat for %llu ms - killing", s->name, s->pid,
                       (unsigned long long)((now - s->last_beat_ns) / ZGW_NS_PER_MS));
                s->state = ZGW_WD_HUNG;
                kill(s->pid, SIGKILL);
            }
            break;
        case ZGW_WD_EXITED:
            if (!stopping && now - s->exited_ns > BACKOFF_MS * ZGW_NS_PER_MS) {
                s->restarts++;
                logmsg("restarting %s (restart #%u)", s->name, s->restarts);
                spawn_service(s);
            }
            break;
        default:
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static void heartbeat(pid_t pid)
{
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < nsvc; i++) {
        if (svc[i].pid == pid) {
            svc[i].last_beat_ns = zgw_now_ns();
            if (svc[i].state == ZGW_WD_STARTING) {
                svc[i].state = ZGW_WD_RUNNING;
            }
        }
    }
    pthread_mutex_unlock(&lock);
}

static void reply_status(int rcvid)
{
    struct zgw_wd_status st;
    memset(&st, 0, sizeof(st));
    uint64_t now = zgw_now_ns();
    pthread_mutex_lock(&lock);
    st.count = nsvc;
    for (unsigned i = 0; i < nsvc; i++) {
        struct zgw_wd_service *o = &st.service[i];
        snprintf(o->name, sizeof(o->name), "%s", svc[i].name);
        o->pid = svc[i].pid;
        o->state = svc[i].state;
        o->restarts = svc[i].restarts;
        o->last_beat_ms = svc[i].heartbeat
                              ? (uint32_t)((now - svc[i].last_beat_ns) / ZGW_NS_PER_MS)
                              : 0;
    }
    pthread_mutex_unlock(&lock);
    MsgReply(rcvid, EOK, &st, sizeof(st));
}

static void on_signal(int sig)
{
    (void)sig;
    stopping = 1;
}

static void stop_all(void)
{
    pthread_mutex_lock(&lock);
    for (int i = (int)nsvc - 1; i >= 0; i--) { /* reverse start order */
        if (svc[i].pid > 0) {
            kill(svc[i].pid, SIGTERM);
        }
    }
    pthread_mutex_unlock(&lock);
    logmsg("stopped all services");
}

int main(int argc, char **argv)
{
    const char *conf = ZGW_WD_CONF_DEFAULT;
    int prio = 70;
    int opt;
    while ((opt = getopt(argc, argv, "c:t:p:h")) != -1) {
        switch (opt) {
        case 'c': conf = optarg; break;
        case 't': timeout_ns = (uint64_t)atoi(optarg) * ZGW_NS_PER_MS; break;
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-c services.conf] [-t timeout_ms] [-p prio] [-- gw args]\n",
                    argv[0]);
            return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    for (int i = optind; i < argc; i++) { /* everything after -- */
        size_t len = strlen(extra_args);
        snprintf(extra_args + len, sizeof(extra_args) - len, "%s%s", len ? " " : "", argv[i]);
    }
    if (load_config(conf) != 0) {
        fprintf(stderr, "watchdog: no services in %s\n", conf);
        return EXIT_FAILURE;
    }
    mkdir(LOG_DIR, 0755);
    zgw_set_fifo_priority(prio);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    name_attach_t *att = name_attach(NULL, ZGW_WATCHDOG_NAME, 0);
    if (att == NULL) {
        perror("watchdog: name_attach (already running?)");
        return EXIT_FAILURE;
    }

    pthread_t tid;
    pthread_create(&tid, NULL, waiter_thread, NULL);

    logmsg("zgw-watchdog %s: %u services, heartbeat timeout %llu ms", ZGW_VERSION, nsvc,
           (unsigned long long)(timeout_ns / ZGW_NS_PER_MS));
    for (unsigned i = 0; i < nsvc; i++) {
        pthread_mutex_lock(&lock);
        spawn_service(&svc[i]);
        pthread_mutex_unlock(&lock);
        wait_ready(&svc[i]);
    }
    if (zgw_start_tick_timer(att->chid, ZGW_HEARTBEAT_MS, prio) != 0) {
        perror("watchdog: timer");
        return EXIT_FAILURE;
    }

    union {
        struct _pulse pulse;
        uint16_t type;
        struct zgw_msg_hdr hdr;
    } msg;
    while (!stopping) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            continue; /* EINTR: re-check `stopping` */
        }
        if (rcvid == 0) {
            if (msg.pulse.code == ZGW_PULSE_HEARTBEAT) {
                /* the pid in the pulse is only a claim: ask the kernel who sent it,
                 * so no process can keep a hung service "alive" for it */
                struct _client_info ci;
                if (ConnectClientInfo(msg.pulse.scoid, &ci, 0) == 0 &&
                    ci.pid == (pid_t)msg.pulse.value.sival_int) {
                    heartbeat(ci.pid);
                }
            } else if (msg.pulse.code == ZGW_PULSE_TICK) {
                supervise();
            } else if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }
        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
        } else if (msg.hdr.type == ZGW_MSG_WD_GET_STATUS) {
            reply_status(rcvid);
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    stop_all();
    return EXIT_SUCCESS;
}
