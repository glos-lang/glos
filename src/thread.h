#ifndef THREAD_H
#define THREAD_H

#include "basic.h"

#ifdef PLATFORM_X86_64_WINDOWS
typedef SRWLOCK            Mutex;
typedef CONDITION_VARIABLE Cond;
typedef HANDLE             Thread;
#define MUTEX_INIT SRWLOCK_INIT
#define COND_INIT  CONDITION_VARIABLE_INIT
#else
#include <pthread.h>
typedef pthread_mutex_t Mutex;
typedef pthread_cond_t  Cond;
typedef pthread_t       Thread;
#define MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define COND_INIT  PTHREAD_COND_INITIALIZER
#endif // PLATFORM_X86_64_WINDOWS

typedef void (*Thread_Fn)(void *arg);

void mutex_lock(Mutex *m);
void mutex_unlock(Mutex *m);
void cond_wait(Cond *c, Mutex *m);
void cond_signal(Cond *c);
void cond_broadcast(Cond *c);

bool thread_start(Thread *t, Thread_Fn fn, void *arg, size_t stack_size);
void thread_join(Thread t);

size_t thread_hardware_count(void);

#endif // THREAD_H
