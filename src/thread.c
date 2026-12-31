#include "thread.h"
#include <stdlib.h>

#ifndef PLATFORM_X86_64_WINDOWS
#include <unistd.h>
#endif // PLATFORM_X86_64_WINDOWS

typedef struct {
    Thread_Fn fn;
    void     *arg;
} Thread_Start;

#ifdef PLATFORM_X86_64_WINDOWS
void mutex_lock(Mutex *m) {
    AcquireSRWLockExclusive(m);
}

void mutex_unlock(Mutex *m) {
    ReleaseSRWLockExclusive(m);
}

void cond_wait(Cond *c, Mutex *m) {
    SleepConditionVariableSRW(c, m, INFINITE, 0);
}

void cond_signal(Cond *c) {
    WakeConditionVariable(c);
}

void cond_broadcast(Cond *c) {
    WakeAllConditionVariable(c);
}

static DWORD WINAPI thread_trampoline(LPVOID data) {
    const Thread_Start start = *(Thread_Start *) data;
    free(data);
    start.fn(start.arg);
    return 0;
}
#else
void mutex_lock(Mutex *m) {
    pthread_mutex_lock(m);
}

void mutex_unlock(Mutex *m) {
    pthread_mutex_unlock(m);
}

void cond_wait(Cond *c, Mutex *m) {
    pthread_cond_wait(c, m);
}

void cond_signal(Cond *c) {
    pthread_cond_signal(c);
}

void cond_broadcast(Cond *c) {
    pthread_cond_broadcast(c);
}

static void *thread_trampoline(void *data) {
    const Thread_Start start = *(Thread_Start *) data;
    free(data);
    start.fn(start.arg);
    return NULL;
}
#endif // PLATFORM_X86_64_WINDOWS

bool thread_start(Thread *t, Thread_Fn fn, void *arg, size_t stack_size) {
    Thread_Start *start = malloc(sizeof(*start));
    start->fn = fn;
    start->arg = arg;

#ifdef PLATFORM_X86_64_WINDOWS
    *t = CreateThread(NULL, stack_size, thread_trampoline, start, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    const bool ok = *t != NULL;
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    const bool ok = pthread_create(t, &attr, thread_trampoline, start) == 0;
    pthread_attr_destroy(&attr);
#endif // PLATFORM_X86_64_WINDOWS

    if (!ok) {
        free(start);
    }
    return ok;
}

void thread_join(Thread t) {
#ifdef PLATFORM_X86_64_WINDOWS
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
#else
    pthread_join(t, NULL);
#endif // PLATFORM_X86_64_WINDOWS
}

size_t thread_hardware_count(void) {
#ifdef PLATFORM_X86_64_WINDOWS
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
#else
    const long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count < 1 ? 1 : count;
#endif // PLATFORM_X86_64_WINDOWS
}
