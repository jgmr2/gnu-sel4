/*
 * threadtest: verifies pthreads (clone, futex, TLS, mutex, condvar, join).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/syscall.h>

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); return 1; } } while (0)

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int shared_counter;
static int ready_flag;
static __thread int tls_val = 42;

static void *worker_sum(void *arg)
{
    int id = (int)(long)arg;
    tls_val = 100 + id;
    for (int i = 0; i < 1000; i++) {
        pthread_mutex_lock(&mtx);
        shared_counter++;
        pthread_mutex_unlock(&mtx);
    }
    if (tls_val != 100 + id) return (void *)1L;
    return (void *)(long)(id * 10);
}

static void *worker_cond(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&mtx);
    while (!ready_flag)
        pthread_cond_wait(&cv, &mtx);
    pthread_mutex_unlock(&mtx);
    return (void *)77L;
}

static void *worker_pipe(void *arg)
{
    int *fds = (int *)arg;
    char msg[] = "ok";
    if (write(fds[1], msg, 2) != 2) return (void *)1L;
    return (void *)0L;
}

int main(void)
{
    pthread_t th[4];
    for (long i = 0; i < 4; i++)
        CHECK(pthread_create(&th[i], NULL, worker_sum, (void *)i) == 0, "pthread_create sum");

    for (long i = 0; i < 4; i++) {
        void *ret = NULL;
        CHECK(pthread_join(th[i], &ret) == 0, "pthread_join sum");
        CHECK((long)ret == i * 10, "thread return value");
    }
    CHECK(shared_counter == 4000, "mutex counter == 4000");
    CHECK(tls_val == 42, "main TLS untouched");

    /* condvar wait + signal */
    pthread_t ct;
    CHECK(pthread_create(&ct, NULL, worker_cond, NULL) == 0, "pthread_create cond");
    usleep(10000);
    pthread_mutex_lock(&mtx);
    ready_flag = 1;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mtx);
    void *cret = NULL;
    CHECK(pthread_join(ct, &cret) == 0 && (long)cret == 77, "condvar join");

    /* shared fd table across threads */
    int fds[2];
    CHECK(pipe(fds) == 0, "pipe");
    pthread_t pt;
    CHECK(pthread_create(&pt, NULL, worker_pipe, fds) == 0, "pthread_create pipe");
    char buf[4] = {0};
    CHECK(read(fds[0], buf, 2) == 2 && buf[0] == 'o' && buf[1] == 'k', "pipe read from thread");
    void *pret = NULL;
    CHECK(pthread_join(pt, &pret) == 0 && (long)pret == 0, "pipe thread join");
    close(fds[0]);
    close(fds[1]);

    printf("threadtest: all checks passed\n");
    return 0;
}
