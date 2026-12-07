/*
 * Copyright (C) 2026
 * OEM Factory CLI - CPU command handler
 *
 * Purpose : Display CPU information and CPU stress test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h>
#include <common.h>

#define MATRIX_SIZE 32
#define PERIOD_MS   100

/* -------------------------------------------------------------------------
 * Stress test types
 * ---------------------------------------------------------------------- */
typedef enum {
    CPU_STRESS_MODE_TIME = 0, /* Run for specified duration (seconds) */
    CPU_STRESS_MODE_LOOPS = 1 /* Run for specified loop count */
} cpu_stress_mode_t;

/* Worker thread arguments */
typedef struct {
    int id;
    cpu_stress_mode_t mode;
    int loading;
    union {
        int duration;               /* seconds (mode=TIME) */
        unsigned long target_loops; /* iterations (mode=LOOPS) */
    };
} worker_arg_t;

typedef struct {
    int           is_running; /* 1 = task is active in background */
    int           ncpu;       /* number of worker threads         */
    pthread_t    *threads;    /* worker thread handles (joinable) */
    worker_arg_t *args;       /* worker arguments                 */
} bg_stress_state_t;

static bg_stress_state_t g_bg_stress;

volatile int stop_flag = 0;

static void sigint_handler(int signum)
{
    stop_flag = 1;
}

static uint64_t get_time_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ========================================================================
 * CPU stress test helper functions
 * ======================================================================== */

/* Matrix multiply with verification */
static int matrix_test(void)
{
    double A[MATRIX_SIZE][MATRIX_SIZE];
    double B[MATRIX_SIZE][MATRIX_SIZE];
    double C[MATRIX_SIZE][MATRIX_SIZE];
    double sum;

    /* Initialize matrices */
    for (int i = 0; i < MATRIX_SIZE; i++) {
        for (int j = 0; j < MATRIX_SIZE; j++) {
            A[i][j] = 1.0;
            B[i][j] = 2.0;
        }
    }

    /* Matrix multiplication */
    for (int i = 0; i < MATRIX_SIZE; i++) {
        for (int j = 0; j < MATRIX_SIZE; j++) {
            sum = 0.0;
            for (int k = 0; k < MATRIX_SIZE; k++) {
                sum += A[i][k] * B[k][j];
            }
            C[i][j] = sum;
        }
    }

    /* Verify result: expected value = MATRIX_SIZE * 2.0 */
    for (int i = 0; i < MATRIX_SIZE; i++) {
        for (int j = 0; j < MATRIX_SIZE; j++) {
            if (fabs(C[i][j] - (MATRIX_SIZE * 2.0)) > 1e-6) {
                return OEM_ERR_FAIL; /* Computation error */
            }
        }
    }

    return OEM_ERR_OK;
}

/* Prime number calculation with verification */
static int prime_test(void)
{
    int count = 0;

    for (int i = 2; i < 10000; i++) {
        int is_prime = 1;

        for (int j = 2; j * j <= i; j++) {
            if (i % j == 0) {
                is_prime = 0;
                break;
            }
        }

        if (is_prime)
            count++;
    }

    /* Known result: number of primes below 10000 = 1229 */
    if (count != 1229)
        return OEM_ERR_FAIL; /* Computation error */

    return OEM_ERR_OK;
}

/* CPU worker thread */
static void *cpu_worker(void *arg)
{
    worker_arg_t *w = (worker_arg_t *)arg;
    unsigned long loops = 0;
    unsigned long errors = 0;
    int busy_ms, idle_ms;
    uint64_t start_ms;

    busy_ms = (w->loading * PERIOD_MS) / 100;
    idle_ms = PERIOD_MS - busy_ms;

    if (w->mode == CPU_STRESS_MODE_TIME) {
        /* Time-based mode: run until duration expires */
        time_t end = time(NULL) + w->duration;

        while (!stop_flag && time(NULL) < end) {
            start_ms = get_time_ms();

            /* Busy Phase */
            while ((get_time_ms() - start_ms) < busy_ms) {
                if (matrix_test() != 0) {
                    printf("[CPU%d] MATRIX VERIFY FAIL!\n", w->id);
                    errors++;
                }

                if (prime_test() != 0) {
                    printf("[CPU%d] PRIME VERIFY FAIL!\n", w->id);
                    errors++;
                }

                loops++;
            }

            /* Idle Phase */
            if (idle_ms > 0) {
                usleep(idle_ms * 1000);
            }
        }
    } else {
        /* Loop-based mode: run until target loop count reached */
        while (!stop_flag && loops < w->target_loops) {
            start_ms = get_time_ms();

            /* Busy Phase */
            while ((get_time_ms() - start_ms) < busy_ms && loops < w->target_loops) {
                if (matrix_test() != 0) {
                    printf("[CPU%d] MATRIX VERIFY FAIL!\n", w->id);
                    errors++;
                }

                if (prime_test() != 0) {
                    printf("[CPU%d] PRIME VERIFY FAIL!\n", w->id);
                    errors++;
                }

                loops++;
            }

            /* Idle Phase */
            if (idle_ms > 0) {
                usleep(idle_ms * 1000);
            }
        }
    }

    printf("[CPU%d] done: loops=%lu errors=%lu\n", w->id, loops, errors);

    return NULL;
}

/* =========================================================================
 * CLI command handlers
 * ========================================================================= */

/*
 * oem-cpu show
 */
cparser_result_t cparser_cmd_oem_cpu_show(cparser_context_t *context)
{
    FILE *fp;
    char line[256];
    int ret = CPARSER_NOT_OK;

    if (NULL == context)
        goto end;

    fp = fopen("/proc/cpuinfo", "r");
    if (NULL == fp) {
        printf("Error: cannot open /proc/cpuinfo\n");
        goto end;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        printf("%s", line);
    }

    fclose(fp);
    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-cpu usage
 *   - Show overall CPU usage (sampled over 500ms)
 */
cparser_result_t cparser_cmd_oem_cpu_usage(cparser_context_t *context)
{
    FILE        *fp;
    char         line[256];
    unsigned long user1, nice1, sys1, idle1, iowait1, irq1, softirq1;
    unsigned long user2, nice2, sys2, idle2, iowait2, irq2, softirq2;
    unsigned long work1, total1, work2, total2;
    unsigned long delta_work, delta_total;
    int          ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    /* First sample */
    fp = fopen("/proc/stat", "r");
    if (NULL == fp) {
        printf("Error: cannot open /proc/stat\n");
        goto end;
    }
    if (NULL == fgets(line, sizeof(line), fp)) {
        fclose(fp);
        goto end;
    }
    fclose(fp);
    if (sscanf(line, "cpu %lu %lu %lu %lu %lu %lu %lu",
               &user1, &nice1, &sys1, &idle1, &iowait1, &irq1, &softirq1) < 4) {
        printf("Error: failed to parse /proc/stat\n");
        goto end;
    }
    work1  = user1 + nice1 + sys1;
    total1 = work1 + idle1 + iowait1 + irq1 + softirq1;

    /* Wait 500ms */
    usleep(500 * 1000);

    /* Second sample */
    fp = fopen("/proc/stat", "r");
    if (NULL == fp) {
        printf("Error: cannot open /proc/stat\n");
        goto end;
    }
    if (NULL == fgets(line, sizeof(line), fp)) {
        fclose(fp);
        goto end;
    }
    fclose(fp);
    if (sscanf(line, "cpu %lu %lu %lu %lu %lu %lu %lu",
               &user2, &nice2, &sys2, &idle2, &iowait2, &irq2, &softirq2) < 4) {
        printf("Error: failed to parse /proc/stat\n");
        goto end;
    }
    work2  = user2 + nice2 + sys2;
    total2 = work2 + idle2 + iowait2 + irq2 + softirq2;

    delta_work  = work2  - work1;
    delta_total = total2 - total1;

    if (delta_total == 0) {
        printf("CPU Usage: 0%%\n");
    } else {
        printf("CPU Usage: %lu%%\n", delta_work * 100 / delta_total);
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-cpu stress duration <UINT:duration> load <UINT:loading>
 *   - Run CPU stress test for specified duration (seconds) and loading (%)
 */
cparser_result_t cparser_cmd_oem_cpu_stress_duration_duration_load_loading(cparser_context_t *context,
                                                                           uint32_t *duration_ptr,
                                                                           uint32_t *loading_ptr)
{
    int ncpu;
    int duration;
    int loading;
    pthread_t *threads = NULL;
    worker_arg_t *args = NULL;
    int ret = OEM_ERR_FAIL;

    if (NULL == context || NULL == duration_ptr)
        goto end;

    /* Get duration from parameter */
    duration = (int)*duration_ptr;

    /* Get loading from parameter */
    loading = (int)*loading_ptr;

    if (loading < 0 || loading > 100) {
        printf("Error: loading must be between 0 and 100\n");
        goto end;
    }

    /* Get number of CPUs */
    ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu <= 0)
        ncpu = 1;

    printf("CPU stress test start: cores=%d duration=%ds mode=TIME\n", ncpu, duration);

    /* Allocate thread arrays */
    threads = (pthread_t *)malloc(ncpu * sizeof(pthread_t));
    args = (worker_arg_t *)malloc(ncpu * sizeof(worker_arg_t));
    if (threads == NULL || args == NULL) {
        printf("Error: memory allocation failed\n");
        if (threads)
            free(threads);
        if (args)
            free(args);
        goto end;
    }

    /* Reset stop flag */
    stop_flag = 0;

    signal(SIGINT, sigint_handler);

    /* Create worker threads */
    for (int i = 0; i < ncpu; i++) {
        args[i].id = i;
        args[i].mode = CPU_STRESS_MODE_TIME;
        args[i].duration = duration;
        args[i].loading = loading;
        if (pthread_create(&threads[i], NULL, cpu_worker, &args[i]) != 0) {
            printf("Error: failed to create thread %d\n", i);
            stop_flag = 1;
            /* Wait for already-created threads */
            for (int j = 0; j < i; j++) {
                pthread_join(threads[j], NULL);
            }
            free(threads);
            free(args);
            goto end;
        }
    }

    /* Wait for all threads to complete */
    for (int i = 0; i < ncpu; i++) {
        pthread_join(threads[i], NULL);
    }

    free(threads);
    free(args);

    printf("CPU stress test done\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/* =========================================================================
 * Monitor thread: waits for all worker threads to finish, then resets
 * the background task state so the command can be re-issued.
 * The monitor thread itself is detached.
 * ========================================================================= */
static void *_bg_monitor_thread(void *arg)
{
    bg_stress_state_t *state = (bg_stress_state_t *)arg;

    /* Wait for all worker threads to finish */
    for (int i = 0; i < state->ncpu; i++)
        pthread_join(state->threads[i], NULL);

    /* Clean up */
    free(state->threads);
    free(state->args);
    state->threads    = NULL;
    state->args       = NULL;
    state->ncpu       = 0;
    stop_flag         = 0;
    state->is_running = 0; /* Must be last: signals the task is available again */

    return NULL;
}

/* =========================================================================
 * Internal helper: launch worker threads (joinable) and a detached monitor
 * thread that cleans up when all workers finish.
 *
 * @tmpl : prototype worker_arg_t; id is overwritten per thread, all other
 *         fields (mode, loading, duration/target_loops) are copied as-is.
 *
 * On failure, already-created threads are stopped via stop_flag and
 * memory is freed internally.
 * ========================================================================= */
static int _cpu_stress_start_background(const worker_arg_t *tmpl,
                                        bg_stress_state_t  *state)
{
    int           ncpu;
    pthread_t    *threads = NULL;
    worker_arg_t *args    = NULL;
    pthread_t     monitor_tid;

    ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu <= 0)
        ncpu = 1;

    threads = (pthread_t *)malloc(ncpu * sizeof(pthread_t));
    args    = (worker_arg_t *)malloc(ncpu * sizeof(worker_arg_t));
    if (threads == NULL || args == NULL) {
        printf("Error: memory allocation failed\n");
        free(threads);
        free(args);
        return OEM_ERR_FAIL;
    }

    stop_flag = 0;
    signal(SIGINT, sigint_handler);

    /* Launch joinable worker threads */
    for (int i = 0; i < ncpu; i++) {
        args[i]    = *tmpl; /* copy mode / loading / duration / target_loops */
        args[i].id = i;
        if (pthread_create(&threads[i], NULL, cpu_worker, &args[i]) != 0) {
            printf("Error: failed to create thread %d\n", i);
            stop_flag = 1;
            for (int j = 0; j < i; j++)
                pthread_join(threads[j], NULL);
            free(threads);
            free(args);
            return OEM_ERR_FAIL;
        }
    }

    /* Store state so monitor thread can clean up */
    state->ncpu    = ncpu;
    state->threads = threads;
    state->args    = args;

    /* Launch detached monitor thread */
    if (pthread_create(&monitor_tid, NULL, _bg_monitor_thread, state) != 0) {
        printf("Error: failed to create monitor thread\n");
        stop_flag = 1;
        for (int i = 0; i < ncpu; i++)
            pthread_join(threads[i], NULL);
        free(threads);
        free(args);
        state->threads = NULL;
        state->args    = NULL;
        state->ncpu    = 0;
        return OEM_ERR_FAIL;
    }
    pthread_detach(monitor_tid);

    return OEM_ERR_OK;
}

/*
 * oem-cpu stress duration <UINT:duration> load <UINT:loading> background ( on | off )
 *   - on  : launch CPU stress in background; shell returns immediately.
 *   - off : stop background CPU stress by setting stop_flag.
 */
cparser_result_t cparser_cmd_oem_cpu_stress_duration_duration_load_loading_background_on_off(
    cparser_context_t *context,
    uint32_t *duration_ptr,
    uint32_t *loading_ptr)
{
    int is_on = (TOKEN_CHAR(7, 1) == 'n'); /* 'on'->index1='n'; 'off'->index1='f' */
    int ret   = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    if (is_on) {
        if (NULL == duration_ptr || NULL == loading_ptr)
            goto end;

        if (g_bg_stress.is_running) {
            printf("Error: CPU stress is already running in background\n");
            goto end;
        }

        printf("CPU stress test start (background): duration=%ds loading=%d%%\n",
               (int)*duration_ptr, (int)*loading_ptr);

        worker_arg_t tmpl = {
            .mode     = CPU_STRESS_MODE_TIME,
            .duration = (int)*duration_ptr,
            .loading  = (int)*loading_ptr,
        };
        if (_cpu_stress_start_background(&tmpl, &g_bg_stress) != OEM_ERR_OK)
            goto end;

        g_bg_stress.is_running = 1;
    } else {
        if (!g_bg_stress.is_running) {
            printf("Error: no CPU stress task is running in background\n");
            goto end;
        }

        /* Signal all workers to stop; monitor thread will clean up and
         * reset is_running=0 once all workers have actually exited. */
        stop_flag = 1;
        printf("CPU stress test stop requested\n");
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-cpu stress loops <UINT:loops> load <UINT:loading> background ( on | off )
 *   - on  : launch CPU stress in background; shell returns immediately.
 *   - off : stop background CPU stress by setting stop_flag.
 */
cparser_result_t cparser_cmd_oem_cpu_stress_loops_loops_load_loading_background_on_off(
    cparser_context_t *context,
    uint32_t *loops_ptr,
    uint32_t *loading_ptr)
{
    int is_on = (TOKEN_CHAR(7, 1) == 'n'); /* 'on'->index1='n'; 'off'->index1='f' */
    int ret   = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    if (is_on) {
        if (NULL == loops_ptr || NULL == loading_ptr)
            goto end;

        if (g_bg_stress.is_running) {
            printf("Error: CPU stress is already running in background\n");
            goto end;
        }

        printf("CPU stress test start (background): loops=%lu loading=%d%%\n",
               (unsigned long)*loops_ptr, (int)*loading_ptr);

        worker_arg_t tmpl = {
            .mode         = CPU_STRESS_MODE_LOOPS,
            .target_loops = (unsigned long)*loops_ptr,
            .loading      = (int)*loading_ptr,
        };
        if (_cpu_stress_start_background(&tmpl, &g_bg_stress) != OEM_ERR_OK)
            goto end;

        g_bg_stress.is_running = 1;
    } else {
        if (!g_bg_stress.is_running) {
            printf("Error: no CPU stress task is running in background\n");
            goto end;
        }

        /* Signal all workers to stop; monitor thread will clean up and
         * reset is_running=0 once all workers have actually exited. */
        stop_flag = 1;
        printf("CPU stress test stop requested\n");
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-cpu stress loops <UINT:loops> load <UINT:loading>
 *   - Run CPU stress test for specified loop count per CPU and loading (%)
 */
cparser_result_t cparser_cmd_oem_cpu_stress_loops_loops_load_loading(cparser_context_t *context, uint32_t *loops_ptr,
                                                                     uint32_t *loading_ptr)
{
    int ncpu;
    unsigned long loop_count;
    int loading;
    pthread_t *threads = NULL;
    worker_arg_t *args = NULL;
    int ret = OEM_ERR_FAIL;

    if (NULL == context || NULL == loops_ptr)
        goto end;

    loop_count = (unsigned long)*loops_ptr;
    loading = (int)*loading_ptr;

    if (loading < 1 || loading > 100) {
        printf("Error: loading must be between 1 and 100\n");
        goto end;
    }

    /* Get number of CPUs */
    ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu <= 0)
        ncpu = 1;

    printf("CPU stress test start: cores=%d loops=%lu mode=LOOPS\n", ncpu, loop_count);

    /* Allocate thread arrays */
    threads = (pthread_t *)malloc(ncpu * sizeof(pthread_t));
    args = (worker_arg_t *)malloc(ncpu * sizeof(worker_arg_t));
    if (threads == NULL || args == NULL) {
        printf("Error: memory allocation failed\n");
        if (threads)
            free(threads);
        if (args)
            free(args);
        goto end;
    }

    /* Reset stop flag */
    stop_flag = 0;

    signal(SIGINT, sigint_handler);

    /* Create worker threads */
    for (int i = 0; i < ncpu; i++) {
        args[i].id = i;
        args[i].mode = CPU_STRESS_MODE_LOOPS;
        args[i].target_loops = loop_count;
        args[i].loading = loading;
        if (pthread_create(&threads[i], NULL, cpu_worker, &args[i]) != 0) {
            printf("Error: failed to create thread %d\n", i);
            stop_flag = 1;
            /* Wait for already-created threads */
            for (int j = 0; j < i; j++) {
                pthread_join(threads[j], NULL);
            }
            free(threads);
            free(args);
            goto end;
        }
    }

    /* Wait for all threads to complete */
    for (int i = 0; i < ncpu; i++) {
        pthread_join(threads[i], NULL);
    }

    free(threads);
    free(args);

    printf("CPU stress test done\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
