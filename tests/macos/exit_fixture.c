// Stands in for steam_osx in runtime_exit.sh: loads the bootstrap like the loader does, then calls exit().
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char** environ;
static int hang;

// Registered after the bootstrap was loaded, as Steam's and OpenSSL's handlers are.
static void late_handler(void)
{
    puts("atexit");
    fflush(stdout);
    while (hang) pause();
}

static void* exit_from_thread(void* unused)
{
    (void)unused;
    exit(0);
}

// usage: steam_osx <bootstrap> <plugin host> <main|thread|hang>
int main(int argc, char* argv[])
{
    if (argc != 4 || !dlopen(argv[1], RTLD_NOW)) {
        fprintf(stderr, "could not load the bootstrap: %s\n", dlerror());
        return 1;
    }
    hang = strcmp(argv[3], "hang") == 0;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.3, false);  // runs what the bootstrap queued on the main queue

    pid_t host;
    char* args[] = { argv[2], NULL };
    if (posix_spawn(&host, args[0], NULL, NULL, args, environ) != 0) return 1;
    printf("host %d\n", host);
    fflush(stdout);

    atexit(late_handler);
    if (strcmp(argv[3], "thread") == 0) {
        pthread_t thread;
        pthread_create(&thread, NULL, exit_from_thread, NULL);
        for (;;) pause();
    }
    exit(0);
}
