/* pt: poll's timeout and the clock on the browser port (a check, TODO item 24) */
#include <poll.h>
#include <stdio.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
static long ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000L; }
int main(void)
{
    for (int i = 0; i < 5; i++) { long a = ms(); int r = poll(NULL, 0, 100); printf("poll(100) = %d took %ld ms\n", r, ms() - a); }
    int kb = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    for (int i = 0; i < 3; i++) {
        struct pollfd p = { kb, POLLIN, 0 };
        long a = ms(); int r = poll(&p, 1, 100); printf("poll(kbd, 100) = %d took %ld ms\n", r, ms() - a);
    }
    return 0;
}
