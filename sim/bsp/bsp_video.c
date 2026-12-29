#define _GNU_SOURCE
#include "bsp_video.h"
#include "simulator_disk.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static struct {
    pthread_mutex_t lock;
    pthread_t thread;
    pid_t pid;
    int fd, width, height, stopping, failed;
    size_t size;
    unsigned char *latest, *snapshot;
    char path[64];
} video = { .lock = PTHREAD_MUTEX_INITIALIZER, .fd = -1 };

/* Only this worker writes the pipe. Block SIGPIPE locally, not process-wide. */
static void *writer(void *unused)
{
    sigset_t signals;
    (void)unused;
    sigemptyset(&signals);
    sigaddset(&signals, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &signals, NULL);
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for(;;) {
        size_t offset = 0;
        int stopping;
        struct timespec stop_deadline = {0, 0};
        pthread_mutex_lock(&video.lock);
        stopping = video.stopping;
        if(!stopping) memcpy(video.snapshot, video.latest, video.size);
        pthread_mutex_unlock(&video.lock);
        if(stopping) break;
        while(offset < video.size) {
            struct pollfd p = {video.fd, POLLOUT, 0};
            ssize_t n = write(video.fd, video.snapshot + offset, video.size - offset);
            if(n > 0) { offset += (size_t)n; continue; }
            if(n < 0 && errno == EINTR) continue;
            if(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                pthread_mutex_lock(&video.lock);
                stopping = video.stopping;
                pthread_mutex_unlock(&video.lock);
                if(!stopping) { (void)poll(&p, 1, 50); continue; }
                if(offset) {
                    struct timespec now;
                    clock_gettime(CLOCK_MONOTONIC, &now);
                    if(!stop_deadline.tv_sec) {
                        stop_deadline = now;
                        stop_deadline.tv_nsec += 500000000L;
                        if(stop_deadline.tv_nsec >= 1000000000L) {
                            stop_deadline.tv_sec++;
                            stop_deadline.tv_nsec -= 1000000000L;
                        }
                    }
                    if(now.tv_sec < stop_deadline.tv_sec ||
                       (now.tv_sec == stop_deadline.tv_sec && now.tv_nsec < stop_deadline.tv_nsec)) {
                        (void)poll(&p, 1, 50);
                        continue;
                    }
                }
            }
            pthread_mutex_lock(&video.lock);
            /* A partly sent raw frame cannot safely be finalized. */
            if(!stopping || offset) video.failed = 1;
            pthread_mutex_unlock(&video.lock);
            break;
        }
        if(offset != video.size) break;
        /* Absolute deadlines avoid accumulating scheduling jitter. A stalled
         * encoder catches up rather than silently shortening the timeline. */
        next.tv_nsec += 1000000000L / 30;
        if(next.tv_nsec >= 1000000000L) { next.tv_sec++; next.tv_nsec -= 1000000000L; }
        while(clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR) {}
    }
    close(video.fd);
    return NULL;
}

static int reap_with_timeout(pid_t pid, int *status, int milliseconds)
{
    int elapsed;
    for(elapsed = 0; elapsed < milliseconds; elapsed += 10) {
        pid_t r = waitpid(pid, status, WNOHANG);
        if(r == pid) return 0;
        if(r < 0 && errno != EINTR) return -1;
        struct timespec pause = {0, 10000000};
        nanosleep(&pause, NULL);
    }
    errno = ETIMEDOUT;
    return -1;
}

int bsp_video_start(int width, int height)
{
    int pipefd[2] = {-1, -1}, output = -1, rc;
    char dimensions[48];
    const char *audio = getenv("BSP_AUDIO_DEVICE");
    posix_spawn_file_actions_t actions;
    pid_t pid;
    if(video.pid) { errno = EBUSY; return -1; }
    if(width <= 0 || height <= 0 || (size_t)width > SIZE_MAX / 3 / (size_t)height) {
        errno = EINVAL; return -1;
    }
    const char *disk = simulator_media_disk();
    if(simulator_prepare_photo_dir(disk) < 0) return -1;
    snprintf(video.path, sizeof(video.path), "%s/photo/video-XXXXXX.mp4", disk);
    output = mkstemps(video.path, 4);
    if(output < 0) return -1;
    close(output);
    video.size = (size_t)width * (size_t)height * 3;
    video.latest = calloc(1, video.size);
    video.snapshot = malloc(video.size);
    if(!video.latest || !video.snapshot) goto fail;
    if(pipe2(pipefd, O_CLOEXEC) < 0) goto fail;
    /* Ensure the read end is not descriptor 0: spawn actions close it. */
    if(pipefd[0] == STDIN_FILENO) {
        int fd = fcntl(pipefd[0], F_DUPFD_CLOEXEC, 3);
        if(fd < 0) goto fail;
        close(pipefd[0]); pipefd[0] = fd;
    }
    if(fcntl(pipefd[1], F_SETFL, O_NONBLOCK) < 0) goto fail;
    snprintf(dimensions, sizeof(dimensions), "%dx%d", width, height);
    if(!audio || !*audio) audio = "default";
    char *argv[] = {"ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-f", "rawvideo", "-pixel_format", "bgr24", "-video_size", dimensions,
        "-framerate", "30", "-i", "pipe:0", "-f", "alsa", "-i", (char *)audio,
        "-c:v", "mjpeg", "-threads:v", "1", "-pix_fmt", "yuvj422p", "-q:v", "5",
        "-c:a", "aac", "-ar", "16000", "-ac", "1", "-b:a", "32k",
        /* Bound FFmpeg's shortest-stream sync queue: a live audio source
         * must not stall the video pipe past the stop timeout. */
        "-shortest", "-shortest_buf_duration", "0.2", "-f", "mp4", video.path, NULL};
    rc = posix_spawn_file_actions_init(&actions);
    if(rc) { errno = rc; goto fail; }
    rc = posix_spawn_file_actions_adddup2(&actions, pipefd[0], STDIN_FILENO);
    if(!rc) rc = posix_spawn_file_actions_addclose(&actions, pipefd[0]);
    if(!rc) rc = posix_spawn_file_actions_addclose(&actions, pipefd[1]);
    if(!rc) rc = posix_spawnp(&pid, "ffmpeg", &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if(rc) { errno = rc; goto fail; }
    close(pipefd[0]); pipefd[0] = -1;
    video.fd = pipefd[1]; video.pid = pid;
    video.width = width; video.height = height;
    video.stopping = video.failed = 0;
    rc = pthread_create(&video.thread, NULL, writer, NULL);
    if(rc) {
        int status;
        close(pipefd[1]); pipefd[1] = -1;
        kill(pid, SIGKILL);
        while(waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        video.pid = 0; video.fd = -1; errno = rc;
        goto fail;
    }
    return 0;
fail: {
    int saved = errno;
    if(pipefd[0] >= 0) close(pipefd[0]);
    if(pipefd[1] >= 0) close(pipefd[1]);
    unlink(video.path);
    free(video.latest); free(video.snapshot);
    video.latest = video.snapshot = NULL;
    errno = saved;
    return -1;
}
}

int bsp_video_write(const bsp_camera_frame_t *frame)
{
    if(!video.pid) { errno = EINVAL; return -1; }
    if(!bsp_video_is_recording()) { errno = EPIPE; return -1; }
    if(!frame || !frame->data || frame->width != video.width || frame->height != video.height || frame->size != video.size) {
        errno = EINVAL; return -1;
    }
    pthread_mutex_lock(&video.lock);
    if(video.failed || video.stopping) {
        pthread_mutex_unlock(&video.lock); errno = EPIPE; return -1;
    }
    memcpy(video.latest, frame->data, video.size);
    pthread_mutex_unlock(&video.lock);
    return 0;
}

bool bsp_video_is_recording(void)
{
    int failed;
    siginfo_t info = {0};
    if(!video.pid) return false;
    if(waitid(P_PID, (id_t)video.pid, &info, WEXITED | WNOHANG | WNOWAIT) < 0 || info.si_pid) {
        pthread_mutex_lock(&video.lock);
        video.failed = 1;
        pthread_mutex_unlock(&video.lock);
    }
    pthread_mutex_lock(&video.lock);
    failed = video.failed;
    pthread_mutex_unlock(&video.lock);
    return !failed;
}

int bsp_video_stop(void)
{
    int status = 0, failed, result;
    if(!video.pid) { errno = EINVAL; return -1; }
    pthread_mutex_lock(&video.lock);
    video.stopping = 1;
    pthread_mutex_unlock(&video.lock);
    pthread_join(video.thread, NULL);
    pthread_mutex_lock(&video.lock);
    failed = video.failed;
    free(video.latest); free(video.snapshot);
    video.latest = video.snapshot = NULL;
    pthread_mutex_unlock(&video.lock);
    result = reap_with_timeout(video.pid, &status, 2000);
    if(result < 0 && errno == ETIMEDOUT) {
        kill(video.pid, SIGKILL);
        while(waitpid(video.pid, &status, 0) < 0 && errno == EINTR) {}
    }
    video.pid = 0; video.fd = -1;
    if(result < 0 || failed || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        unlink(video.path); errno = EIO; return -1;
    }
    return 0;
}
