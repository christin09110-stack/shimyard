/* qnx_epoll.c: the epoll-on-poll() table for the mavlink-router QNX port (see sys/epoll.h).
 * One table per process, shared by every translation unit. Written by hand. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/epoll.h>

#define MAX_SETS 8

struct entry { int fd; uint32_t events; epoll_data_t data; };
struct set { int epfd; int n, cap, next; struct entry *e; struct pollfd *p; };
static struct set sets[MAX_SETS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static struct set *find(int epfd)
{
    for (int i = 0; i < MAX_SETS; i++)
        if (sets[i].epfd == epfd && sets[i].e)
            return &sets[i];
    errno = EBADF;
    return NULL;
}

int epoll_create1(int flags)
{
    /* a real descriptor, so the number is unique and close() is harmless */
    int fd = open("/dev/null", O_RDONLY | ((flags & EPOLL_CLOEXEC) ? O_CLOEXEC : 0));
    if (fd < 0)
        return -1;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_SETS; i++)
        if (!sets[i].e) {
            sets[i].epfd = fd;
            sets[i].cap = 16;
            sets[i].n = sets[i].next = 0;
            sets[i].e = calloc(16, sizeof(struct entry));
            sets[i].p = calloc(16, sizeof(struct pollfd));
            pthread_mutex_unlock(&lock);
            return fd;
        }
    pthread_mutex_unlock(&lock);
    close(fd);
    errno = EMFILE;
    return -1;
}

int epoll_create(int size)
{
    if (size <= 0) {
        errno = EINVAL;
        return -1;
    }
    return epoll_create1(0);
}

static short to_poll(uint32_t ev)
{
    return (short)(((ev & EPOLLIN) ? POLLIN : 0) | ((ev & EPOLLPRI) ? POLLPRI : 0) | ((ev & EPOLLOUT) ? POLLOUT : 0));
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event *ev)
{
    int rc = -1;
    pthread_mutex_lock(&lock);
    struct set *s = find(epfd);
    if (!s)
        goto out;
    int i = 0;
    while (i < s->n && s->e[i].fd != fd)
        i++;
    if (op == EPOLL_CTL_ADD) {
        if (i < s->n) { errno = EEXIST; goto out; }
        if (s->n == s->cap) {
            struct entry *e = realloc(s->e, 2 * s->cap * sizeof *e);
            struct pollfd *p = e ? realloc(s->p, 2 * s->cap * sizeof *p) : NULL;
            if (e) s->e = e;
            if (!p) { errno = ENOMEM; goto out; }
            s->p = p;
            s->cap *= 2;
        }
        s->e[s->n].fd = fd;
        s->e[s->n].events = ev->events;
        s->e[s->n].data = ev->data;
        s->n++;
        rc = 0;
    } else if (i == s->n) {
        errno = ENOENT;
    } else if (op == EPOLL_CTL_MOD) {
        s->e[i].events = ev->events;
        s->e[i].data = ev->data;
        rc = 0;
    } else if (op == EPOLL_CTL_DEL) {
        s->e[i] = s->e[--s->n];
        rc = 0;
    } else {
        errno = EINVAL;
    }
out:
    pthread_mutex_unlock(&lock);
    return rc;
}

int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
    pthread_mutex_lock(&lock);
    struct set *s = find(epfd);
    if (!s || maxevents <= 0) {
        if (s) errno = EINVAL;
        pthread_mutex_unlock(&lock);
        return -1;
    }
    int n = s->n;
    struct entry *snap = malloc((n ? n : 1) * sizeof *snap);
    struct pollfd *p = malloc((n ? n : 1) * sizeof *p);
    for (int i = 0; i < n; i++) {
        snap[i] = s->e[i];
        p[i].fd = snap[i].fd;
        p[i].events = to_poll(snap[i].events);
        p[i].revents = 0;
    }
    int start = n ? s->next % n : 0;
    s->next++;          /* rotate where reporting starts, so one busy fd cannot starve the rest */
    pthread_mutex_unlock(&lock);   /* poll without the lock: handlers call epoll_ctl */

    int r = poll(p, (nfds_t)n, timeout);
    int out = 0;
    for (int k = 0; r > 0 && k < n && out < maxevents; k++) {
        int i = (start + k) % n;
        short re = p[i].revents;
        if (!re)
            continue;
        uint32_t ev = ((re & POLLIN) ? EPOLLIN : 0) | ((re & POLLPRI) ? EPOLLPRI : 0)
                    | ((re & POLLOUT) ? EPOLLOUT : 0) | ((re & (POLLERR | POLLNVAL)) ? EPOLLERR : 0)
                    | ((re & POLLHUP) ? EPOLLHUP : 0);
        events[out].events = ev;
        events[out].data = snap[i].data;
        out++;
    }
    free(snap);
    free(p);
    return r < 0 ? -1 : out;
}
