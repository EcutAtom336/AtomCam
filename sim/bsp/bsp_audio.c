#define _POSIX_C_SOURCE 200809L
#include "bsp_audio.h"
#include "simulator_disk.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
/* This singleton is intended for calls from one UI thread. No other code may
 * reap its child or change SIGCHLD to SIG_IGN/SA_NOCLDWAIT. */
static pid_t child;
static char current_path[BSP_AUDIO_PATH_SIZE];
static int current_volume;
static bool is_paused;
static double position, started, duration;
static pid_t probe;
static int probe_fd = -1;
static char probe_output[128];
static size_t probe_used;
static bool cleanup_registered;

static void cancel_probe(void)
{
    pid_t r;
    if(probe > 0) {
        if(kill(probe, SIGKILL) < 0 && errno != ESRCH) { /* Still reap. */ }
        do { r = waitpid(probe, NULL, 0); } while(r < 0 && errno == EINTR);
        probe = 0;
    }
    if(probe_fd >= 0) close(probe_fd);
    probe_fd = -1;
    probe_used = 0;
}

static void poll_probe(void)
{
    pid_t r;
    int status;
    ssize_t n;
    if(probe <= 0) return;
    do {
        n = read(probe_fd, probe_output + probe_used, sizeof(probe_output) - 1 - probe_used);
        if(n > 0) probe_used += (size_t)n;
    } while(n > 0 && probe_used < sizeof(probe_output) - 1);
    do { r = waitpid(probe, &status, WNOHANG); } while(r < 0 && errno == EINTR);
    if(r == 0 || (r < 0 && errno != ECHILD)) return;
    if(r == probe && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        char *end;
        do {
            n = read(probe_fd, probe_output + probe_used, sizeof(probe_output) - 1 - probe_used);
            if(n > 0) probe_used += (size_t)n;
        } while(n > 0 && probe_used < sizeof(probe_output) - 1);
        double value;
        probe_output[probe_used] = 0;
        errno = 0;
        value = strtod(probe_output, &end);
        while(*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t') ++end;
        if(end != probe_output && !*end && errno != ERANGE && isfinite(value) && value > 0)
            duration = value;
    }
    probe = 0;
    close(probe_fd); probe_fd = -1; probe_used = 0;
}

static void start_probe(const char *path)
{
    int fds[2], rc;
    posix_spawn_file_actions_t actions;
    char *args[] = {"ffprobe", "-v", "error", "-show_entries", "format=duration",
                    "-of", "default=noprint_wrappers=1:nokey=1", "-i", (char *)path, NULL};
    if(pipe(fds) < 0) return;
    /* Avoid file-action aliasing when the caller closed standard streams. */
    if(fds[0] <= STDERR_FILENO || fds[1] <= STDERR_FILENO) goto fail;
    if(fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 ||
       fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0 ||
       fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0) goto fail;
    rc = posix_spawn_file_actions_init(&actions);
    if(rc) goto fail;
    rc = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    if(!rc) rc = posix_spawn_file_actions_addclose(&actions, fds[0]);
    if(!rc && fds[1] != STDOUT_FILENO) rc = posix_spawn_file_actions_addclose(&actions, fds[1]);
    if(!rc) rc = posix_spawnp(&probe, "ffprobe", &actions, NULL, args, environ);
    posix_spawn_file_actions_destroy(&actions);
    if(rc) { probe = 0; goto fail; }
    close(fds[1]); probe_fd = fds[0]; probe_used = 0;
    return;
fail:
    close(fds[0]); close(fds[1]);
}

static double monotime(void)
{
    struct timespec t;
    if(clock_gettime(CLOCK_MONOTONIC, &t) < 0) return 0;
    return (double)t.tv_sec + (double)t.tv_nsec / 1000000000.0;
}

static int compare_paths(const void *a, const void *b)
{
    return strcmp(a, b);
}

static bool mp3_name(const char *name)
{
    size_t n = strlen(name);
    if(n < 4 || name[n-4] != '.') return false;
    return (name[n-3] == 'm' || name[n-3] == 'M') &&
           (name[n-2] == 'p' || name[n-2] == 'P') && name[n-1] == '3';
}

int bsp_audio_list(char paths[][BSP_AUDIO_PATH_SIZE], size_t capacity)
{
    char found[BSP_AUDIO_MAX_TRACKS][BSP_AUDIO_PATH_SIZE];
    size_t count = 0, i;
    DIR *dir;
    struct dirent *ent;
    int error = 0;
    char music_dir[64];
    const char *disk = simulator_external_available() ? SIM_EXTERNAL_DISK : SIM_INTERNAL_DISK;
    if(capacity && !paths) { errno = EINVAL; return -1; }
    snprintf(music_dir, sizeof(music_dir), "%s/music", disk);
    dir = opendir(music_dir);
    if(!dir) return errno == ENOENT ? 0 : -1;
    for(;;) {
        struct stat st;
        int n;
        errno = 0;
        ent = readdir(dir);
        if(!ent) { error = errno; break; }
        if(!mp3_name(ent->d_name)) continue;
        if(fstatat(dirfd(dir), ent->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
            if(errno == ENOENT) continue;
            error = errno; break;
        }
        if(!S_ISREG(st.st_mode)) continue;
        if(count == BSP_AUDIO_MAX_TRACKS) continue;
        n = snprintf(found[count], sizeof(found[count]), "%s/%s", music_dir, ent->d_name);
        if(n < 0 || (size_t)n >= sizeof(found[count])) continue;
        ++count;
    }
    if(closedir(dir) < 0 && !error) error = errno;
    if(error) { errno = error; return -1; }
    qsort(found, count, sizeof(found[0]), compare_paths);
    if(count > capacity) count = capacity;
    for(i = 0; i < count; ++i) strcpy(paths[i], found[i]);
    return (int)count;
}

static bool refresh(void)
{
    pid_t r;
    if(child <= 0) return false;
    do { r = waitpid(child, NULL, WNOHANG); } while(r < 0 && errno == EINTR);
    if(r == child || (r < 0 && errno == ECHILD)) {
        child = 0; is_paused = false; return false;
    }
    return true;
}

static void stop_player(void)
{
    pid_t r;
    if(!refresh()) return;
    /* An unreaped child cannot have its PID reused. SIGKILL works even when
     * stopped. Reap synchronously; unlike a TERM grace period this is short. */
    if(kill(child, SIGKILL) < 0 && errno == ESRCH) { (void)refresh(); return; }
    do { r = waitpid(child, NULL, 0); } while(r < 0 && errno == EINTR);
    child = 0; is_paused = false;
}

void bsp_audio_stop(void)
{
    cancel_probe();
    stop_player();
    position = duration = 0;
    current_path[0] = 0;
}

static int start(const char *path, int volume, double seek)
{
    char vol[4], offset[64];
    char *args[] = {"ffplay", "-nodisp", "-autoexit", "-vn", "-volume", vol,
                    "-ss", offset, "-i", (char *)path, NULL};
    pid_t pid;
    int rc;
    snprintf(vol, sizeof(vol), "%d", volume);
    snprintf(offset, sizeof(offset), "%.6f", seek);
    rc = posix_spawnp(&pid, "ffplay", NULL, NULL, args, environ);
    if(rc) { errno = rc; return -1; }
    child = pid; started = monotime();
    return 0;
}

int bsp_audio_play(const char *path, int volume)
{
    size_t len;
    if(!path || !*path || volume < 0 || volume > 100) { errno = EINVAL; return -1; }
    len = strlen(path);
    if(len >= sizeof(current_path)) { errno = ENAMETOOLONG; return -1; }
    /* Preserve the argument even if it aliases our stored path. */
    char copy[BSP_AUDIO_PATH_SIZE];
    memcpy(copy, path, len + 1);
    bsp_audio_stop();
    if(!cleanup_registered) {
        if(atexit(bsp_audio_stop) != 0) { errno = ENOMEM; return -1; }
        cleanup_registered = true;
    }
    position = 0; is_paused = false;
    if(start(copy, volume, 0) < 0) return -1;
    memcpy(current_path, copy, len + 1); current_volume = volume;
    start_probe(copy);
    return 0;
}

int bsp_audio_pause(bool paused)
{
    if(!refresh()) { errno = ESRCH; return -1; }
    if(paused == is_paused) return 0;
    if(kill(child, paused ? SIGSTOP : SIGCONT) < 0) {
        int error = errno; (void)refresh(); errno = error; return -1;
    }
    if(paused) position += monotime() - started;
    else started = monotime();
    is_paused = paused;
    return 0;
}

int bsp_audio_set_volume(int volume)
{
    bool paused;
    if(volume < 0 || volume > 100) { errno = EINVAL; return -1; }
    if(!refresh()) { errno = ESRCH; return -1; }
    if(volume == current_volume) return 0;
    paused = is_paused;
    if(!paused) position += monotime() - started;
    stop_player();
    if(start(current_path, volume, position) < 0) { cancel_probe(); return -1; }
    current_volume = volume;
    if(paused) {
        if(kill(child, SIGSTOP) < 0) { int e = errno; bsp_audio_stop(); errno = e; return -1; }
        is_paused = true;
    }
    return 0;
}

bool bsp_audio_get_progress(double *pos, double *dur)
{
    double now;
    if(!pos || !dur) { errno = EINVAL; return false; }
    poll_probe();
    if(!refresh()) { cancel_probe(); errno = ESRCH; return false; }
    now = position + (is_paused ? 0 : monotime() - started);
    if(now < 0) now = 0;
    if(duration > 0 && now > duration) now = duration;
    *pos = now; *dur = duration;
    return true;
}

int bsp_audio_seek(int seconds)
{
    double target, ignored;
    bool paused;
    if(!bsp_audio_get_progress(&target, &ignored)) return -1;
    target += (double)seconds;
    if(target < 0) target = 0;
    if(duration > 0 && target > duration) target = duration;
    paused = is_paused;
    stop_player();
    position = target;
    if(start(current_path, current_volume, position) < 0) { cancel_probe(); return -1; }
    if(paused) {
        if(kill(child, SIGSTOP) < 0) { int e = errno; bsp_audio_stop(); errno = e; return -1; }
        is_paused = true;
    }
    return 0;
}

bool bsp_audio_is_playing(void)
{
    poll_probe();
    if(refresh()) return true;
    cancel_probe();
    return false;
}
