#define _POSIX_C_SOURCE 200809L
#include "bsp_video_player.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct bsp_video_player {
    char *path;
    int width, height, audio, paused, preview, fd, terminal;
    pid_t video_pid, audio_pid;
    size_t size;
    uint8_t *buffer, *pending;
    pthread_t reader;
    pthread_mutex_t lock;
    int reader_started, ready, reader_result;
    double position, started, duration;
    pid_t probe_pid;
    int probe_fd;
    char probe_output[128];
    size_t probe_used;
};

static double now(void)
{
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void stop_child(pid_t *pid)
{
    if(*pid <= 0) return;
    kill(*pid, SIGKILL);
    while(waitpid(*pid, NULL, 0) < 0 && errno == EINTR) {}
    *pid = 0;
}

static void stop(bsp_video_player *p)
{
    stop_child(&p->video_pid);
    stop_child(&p->audio_pid);
    if(p->reader_started) { pthread_join(p->reader, NULL); p->reader_started = 0; }
    if(p->fd >= 0) close(p->fd);
    p->fd = -1;
    pthread_mutex_lock(&p->lock);
    p->ready = 0;
    p->reader_result = 0;
    pthread_mutex_unlock(&p->lock);
}

/* Probe asynchronously, without a shell or blocking the UI thread. */
static void start_probe(bsp_video_player *p)
{
    int fds[2];
    if(pipe(fds) < 0) return;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    if(fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0) { close(fds[0]); close(fds[1]); return; }
    p->probe_pid = fork();
    if(p->probe_pid == 0) {
        close(fds[0]);
        if(dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        if(fds[1] != STDOUT_FILENO) close(fds[1]);
        execlp("ffprobe", "ffprobe", "-v", "error", "-show_entries", "format=duration",
               "-of", "default=noprint_wrappers=1:nokey=1", "-i", p->path, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if(p->probe_pid < 0) { p->probe_pid = 0; close(fds[0]); return; }
    p->probe_fd = fds[0];
}

static void poll_probe(bsp_video_player *p)
{
    if(p->probe_fd >= 0) {
        ssize_t n;
        do {
            n = read(p->probe_fd, p->probe_output + p->probe_used,
                     sizeof(p->probe_output) - 1 - p->probe_used);
            if(n > 0) p->probe_used += (size_t)n;
        } while(n > 0 && p->probe_used < sizeof(p->probe_output) - 1);
        if(n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
           p->probe_used == sizeof(p->probe_output) - 1) {
            char *end;
            double value;
            p->probe_output[p->probe_used] = '\0';
            value = strtod(p->probe_output, &end);
            if(end != p->probe_output && isfinite(value) && value > 0) p->duration = value;
            close(p->probe_fd); p->probe_fd = -1;
        }
    }
    if(p->probe_pid > 0 && waitpid(p->probe_pid, NULL, WNOHANG) == p->probe_pid) p->probe_pid = 0;
}

static void *read_frames(void *arg)
{
    bsp_video_player *p = arg;
    uint8_t *tmp = malloc(p->size);
    size_t used = 0;
    int result = BSP_VIDEO_PLAYER_ERROR;
    if(tmp) {
        for(;;) {
            ssize_t n = read(p->fd, tmp + used, p->size - used);
            if(n < 0 && errno == EINTR) continue;
            if(n <= 0) { result = n == 0 && used == 0 ? BSP_VIDEO_PLAYER_EOF : BSP_VIDEO_PLAYER_ERROR; break; }
            used += (size_t)n;
            if(used == p->size) {
                pthread_mutex_lock(&p->lock);
                memcpy(p->pending, tmp, p->size);
                p->ready = 1;
                pthread_mutex_unlock(&p->lock);
                used = 0;
            }
        }
    }
    free(tmp);
    pthread_mutex_lock(&p->lock);
    p->reader_result = result;
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

static int start_audio(bsp_video_player *p)
{
    char seek[64];
    if(!p->audio || p->audio_pid) return 0;
    snprintf(seek, sizeof(seek), "%.6f", p->position);
    p->audio_pid = fork();
    if(p->audio_pid == 0) {
        if(p->fd >= 0) close(p->fd);
        execlp("ffplay", "ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet",
               "-vn", "-ss", seek, "-i", p->path, (char *)NULL);
        _exit(127);
    }
    if(p->audio_pid < 0) { p->audio_pid = 0; return -1; }
    return 0;
}

static int start(bsp_video_player *p)
{
    int fds[2];
    char filter[160], seek[64];
    snprintf(filter, sizeof(filter), "scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2", p->width, p->height, p->width, p->height);
    snprintf(seek, sizeof(seek), "%.6f", p->position);
    if(pipe(fds) < 0) return -1;
    if(fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0) {
        close(fds[0]); close(fds[1]); return -1;
    }
    p->video_pid = fork();
    if(p->video_pid == 0) {
        close(fds[0]);
        if(dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        if(fds[1] != STDOUT_FILENO) close(fds[1]);
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-v", "error", "-filter_threads", "1", "-threads", "1", "-re", "-ss", seek,
               "-i", p->path, "-map", "0:v:0", "-an", "-sn", "-dn", "-vf", filter,
               "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if(p->video_pid < 0) { p->video_pid = 0; close(fds[0]); return -1; }
    p->fd = fds[0];
    if(!p->paused && start_audio(p) < 0) { stop(p); return -1; }
    if(pthread_create(&p->reader, NULL, read_frames, p) != 0) { stop(p); return -1; }
    p->reader_started = 1;
    p->started = now();
    /* A paused seek must decode one frame before freezing video. Audio stays
     * paused throughout; poll stops video as soon as that frame is available. */
    p->preview = p->paused;
    p->terminal = 0;
    return 0;
}

bsp_video_player *bsp_video_player_open(const char *path, int width, int height, int audio)
{
    bsp_video_player *p;
    size_t size;
    if(!path || !*path || width <= 0 || height <= 0 ||
       (size_t)width > SIZE_MAX / 3 / (size_t)height) return NULL;
    size = (size_t)width * (size_t)height * 3;
    p = calloc(1, sizeof(*p));
    if(!p) return NULL;
    p->fd = -1; p->probe_fd = -1; p->duration = -1;
    p->paused = 1;
    p->width = width; p->height = height; p->audio = !!audio; p->size = size;
    if(pthread_mutex_init(&p->lock, NULL) != 0) { free(p); return NULL; }
    p->path = strdup(path); p->buffer = malloc(size); p->pending = malloc(size);
    if(!p->path || !p->buffer || !p->pending || start(p) < 0) { bsp_video_player_close(p); return NULL; }
    start_probe(p);
    return p;
}

int bsp_video_player_poll(bsp_video_player *p, bsp_video_player_frame *frame)
{
    int result;
    if(!p || !frame) return BSP_VIDEO_PLAYER_ERROR;
    if(p->terminal) return p->terminal;
    if(p->paused && !p->preview) return BSP_VIDEO_PLAYER_AGAIN;
    pthread_mutex_lock(&p->lock);
    if(p->ready) {
        memcpy(p->buffer, p->pending, p->size);
        p->ready = 0;
        result = BSP_VIDEO_PLAYER_FRAME;
    } else result = p->reader_result;
    pthread_mutex_unlock(&p->lock);
    if(result == BSP_VIDEO_PLAYER_EOF) {
        int status;
        pid_t r = waitpid(p->video_pid, &status, WNOHANG);
        if(r == 0) return BSP_VIDEO_PLAYER_AGAIN;
        if(r > 0) p->video_pid = 0;
        if(r < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) result = BSP_VIDEO_PLAYER_ERROR;
    }
    if(result == BSP_VIDEO_PLAYER_FRAME) {
        if(p->paused && p->preview) {
            kill(p->video_pid, SIGSTOP);
            p->preview = 0;
        }
        frame->rgb24 = p->buffer; frame->width = p->width; frame->height = p->height;
        frame->stride = (size_t)p->width * 3;
    } else if(result == BSP_VIDEO_PLAYER_EOF || result == BSP_VIDEO_PLAYER_ERROR) {
        p->position += p->paused ? 0 : now() - p->started;
        p->paused = 1;
        p->terminal = result;
    }
    return result;
}

int bsp_video_player_pause(bsp_video_player *p, int paused)
{
    if(!p) return -1;
    paused = !!paused;
    if(!paused && p->terminal) {
        stop(p);
        p->position = 0;
        p->paused = 0;
        if(start(p) < 0) { p->terminal = BSP_VIDEO_PLAYER_ERROR; return -1; }
        return 0;
    }
    if(paused == p->paused) return 0;
    if(!paused && start_audio(p) < 0) return -1;
    if(paused) p->position += now() - p->started;
    else p->started = now();
    p->preview = 0;
    if(p->video_pid) kill(p->video_pid, paused ? SIGSTOP : SIGCONT);
    if(p->audio_pid) kill(p->audio_pid, paused ? SIGSTOP : SIGCONT);
    p->paused = paused;
    return 0;
}

int bsp_video_player_seek(bsp_video_player *p, double seconds)
{
    double target;
    if(!p || !isfinite(seconds)) return -1;
    if(bsp_video_player_get_status(p, NULL, &target, NULL) != 0) return -1;
    target += seconds;
    if(!isfinite(target)) return -1;
    stop(p);
    p->position = target < 0 ? 0 : target;
    if(start(p) < 0) { p->terminal = BSP_VIDEO_PLAYER_ERROR; return -1; }
    return 0;
}

int bsp_video_player_get_status(bsp_video_player *p, double *duration, double *position, int *paused)
{
    double pos;
    if(!p) return -1;
    poll_probe(p);
    pos = p->position + (p->paused ? 0 : now() - p->started);
    if(pos < 0) pos = 0;
    if(p->duration > 0 && pos > p->duration) pos = p->duration;
    if(duration) *duration = p->duration;
    if(position) *position = pos;
    if(paused) *paused = p->paused;
    return 0;
}

void bsp_video_player_close(bsp_video_player *p)
{
    if(!p) return;
    stop_child(&p->probe_pid);
    if(p->probe_fd >= 0) close(p->probe_fd);
    stop(p); pthread_mutex_destroy(&p->lock); free(p->pending); free(p->buffer); free(p->path); free(p);
}
