/*
 * Copyright (C) 2026
 * OEM Factory CLI - Memory command handler
 *
 * Purpose : Display memory information from /proc/meminfo
 *           Run memtester for memory stress testing
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/wait.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h>
#include <common.h>

#define OEM_MEMORY_SAFETY_BUFFER_PERCENT 1U

/* ========================================================================
 * Background stress state
 * ======================================================================== */

typedef struct {
    int is_running;        /* 1 = memtester is active in background */
    pid_t pid;             /* memtester child process PID           */
    pthread_t monitor_tid; /* detached monitor thread               */
} bg_memory_state_t;

static bg_memory_state_t g_bg_memory;

/* =========================================================================
 * Monitor thread: waits for memtester child process to finish, then resets
 * the background task state so the command can be re-issued.
 * The monitor thread itself is detached.
 * ========================================================================= */
static void *_bg_memory_monitor_thread(void *arg)
{
    bg_memory_state_t *state = (bg_memory_state_t *)arg;
    int status;

    /* Wait for memtester child process to finish */
    waitpid(state->pid, &status, 0);

    if (WIFEXITED(status))
        printf("[diag] memory stress test finished.\n");
    else if (WIFSIGNALED(status))
        printf("[diag] Memory stress test stop requested. Terminated by signal %d.\n", WTERMSIG(status));

    /* Reset state; must be last */
    state->pid = -1;
    state->is_running = 0;

    return NULL;
}

/* =========================================================================
 * Internal helper: fork a child to exec memtester, then launch a detached
 * monitor thread that cleans up when the child finishes.
 *
 * @cmd_args : NULL-terminated argv array passed to execvp()
 *
 * On success returns OEM_ERR_OK and sets state->pid / state->is_running.
 * On failure returns OEM_ERR_FAIL.
 * ========================================================================= */
static int _memory_stress_start_background(char *const cmd_args[], bg_memory_state_t *state)
{
    pid_t pid;
    int devnull_fd;

    pid = fork();
    if (pid < 0) {
        printf("Error: fork() failed\n");
        return OEM_ERR_FAIL;
    }

    if (pid == 0) {
        devnull_fd = open("/dev/null", O_WRONLY);
        if (devnull_fd >= 0) {
            dup2(devnull_fd, STDOUT_FILENO);
            dup2(devnull_fd, STDERR_FILENO);
            close(devnull_fd);
        }
        /* stdin 也關掉，避免子程序意外讀取終端機輸入 */
        close(STDIN_FILENO);

        /* Child process: exec memtester */
        execvp(cmd_args[0], cmd_args);
        /* execvp() only returns on error */
        _exit(127);
    }

    /* Parent process: store child PID */
    state->pid = pid;
    state->is_running = 1;

    /* Launch detached monitor thread */
    if (pthread_create(&state->monitor_tid, NULL, _bg_memory_monitor_thread, state) != 0) {
        printf("Error: failed to create monitor thread\n");
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        state->pid = -1;
        state->is_running = 0;
        return OEM_ERR_FAIL;
    }
    pthread_detach(state->monitor_tid);

    return OEM_ERR_OK;
}

/* ========================================================================
 * CLI handlers
 * ======================================================================== */

/*
 * oem-memory show
 *   - Display memory usage from /proc/meminfo
 */
cparser_result_t cparser_cmd_oem_memory_show(cparser_context_t *context)
{
    FILE *fp;
    char line[256];
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    fp = fopen("/proc/meminfo", "r");
    if (NULL == fp) {
        printf("Error: cannot open /proc/meminfo\n");
        goto end;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        printf("%s", line);
    }

    fclose(fp);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-memory stress size <STRING:size> loops <UINT:loops>
 *
 * Wrapper for memtester command. Parses size string (e.g., "20M"),
 * checks available memory, and executes memtester.
 */
cparser_result_t cparser_cmd_oem_memory_stress_size_size_loops_loops(cparser_context_t *context, char **size_ptr,
                                                                     uint32_t *loops_ptr)
{
    uint64_t requested_bytes;
    uint64_t available_kb;
    uint64_t available_bytes;
    uint64_t buffer_kb;
    uint64_t safe_max_kb;
    uint64_t safe_max_bytes;
    char cmd[512];
    FILE *fp;
    char line[1024];
    int status;
    int ret = OEM_ERR_FAIL;

    if (!context || !size_ptr || !*size_ptr || !loops_ptr)
        goto end;

    if (oem_parse_size(*size_ptr, &requested_bytes) != OEM_ERR_OK) {
        printf("Error: invalid size format\n");
        goto end;
    }

    /* Check available memory */
    if (oem_get_available_memory_kb(&available_kb) != OEM_ERR_OK) {
        printf("Error: Cannot read available memory from /proc/meminfo\n");
        goto end;
    } else {
        available_bytes = available_kb * 1024ULL;
        buffer_kb = available_kb * (uint64_t)OEM_MEMORY_SAFETY_BUFFER_PERCENT / 100ULL;
        safe_max_kb = available_kb - buffer_kb;
        safe_max_bytes = safe_max_kb * 1024ULL;

        if (requested_bytes > available_bytes) {
            printf("Error: Requested size (%lu bytes) exceeds available memory (%lu KB = %lu bytes)\n", requested_bytes,
                   available_kb, available_bytes);
            printf("       Reduce test size to avoid Out of Memory (OOM)\n");
            goto end;
        }
        if (requested_bytes > safe_max_bytes) {
            printf("Error: Requested size (%lu bytes) exceeds mlock safe limit (%lu KB = %lu bytes)\n", requested_bytes,
                   safe_max_kb, safe_max_bytes);
            printf("       Reduce test size to avoid Out of Memory (OOM)\n");
            goto end;
        }
        if (requested_bytes < 8192) { /* Minimum 8 KB for memtester */
            printf("Error: Only %s is available for testing; at least 8 KB is required\n", *size_ptr);
            goto end;
        }
    }

    /* Build memtester command */
    snprintf(cmd, sizeof(cmd), "memtester %s %u", *size_ptr, *loops_ptr);

    /* Execute memtester via popen */
    fp = popen(cmd, "r");
    if (!fp) {
        printf("Error: Failed to execute memtester\n");
        goto end;
    }

    /* Stream output line by line */
    while (fgets(line, sizeof(line), fp)) {
        printf("%s", line);
    }

    /* Close pipe and check exit status */
    status = pclose(fp);
    if (status == OEM_ERR_FAIL) {
        printf("Error: pclose() failed\n");
        goto end;
    }

    if (WIFEXITED(status)) {
        int exit_code = WEXITSTATUS(status);
        if (exit_code != OEM_ERR_OK) {
            printf("memtester exited with code %d\n", exit_code);
            goto end;
        }
    } else if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        printf("memtester terminated by signal %d\n", sig);
        goto end;
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-memory stress size <STRING:size> loops <UINT:loops> background ( on | off )
 *   - on  : launch memtester in background; shell returns immediately.
 *   - off : stop background memtester by sending SIGTERM.
 */
cparser_result_t cparser_cmd_oem_memory_stress_size_size_loops_loops_background_on_off(cparser_context_t *context,
                                                                                       char **size_ptr,
                                                                                       uint32_t *loops_ptr)
{
    int is_on = (TOKEN_CHAR(7, 1) == 'n'); /* 'on'->index1='n'; 'off'->index1='f' */
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    if (is_on) {
        uint64_t requested_bytes;
        uint64_t available_kb;
        uint64_t available_bytes;
        uint64_t buffer_kb;
        uint64_t safe_max_kb;
        uint64_t safe_max_bytes;
        char size_arg[64];
        char loops_arg[32];
        char *cmd_args[] = {"memtester", size_arg, loops_arg, NULL};

        if (!size_ptr || !*size_ptr || !loops_ptr)
            goto end;

        if (g_bg_memory.is_running) {
            printf("Error: memory stress is already running in background\n");
            goto end;
        }

        if (oem_parse_size(*size_ptr, &requested_bytes) != OEM_ERR_OK) {
            printf("Error: invalid size format\n");
            goto end;
        }

        if (oem_get_available_memory_kb(&available_kb) != OEM_ERR_OK) {
            printf("Error: Cannot read available memory from /proc/meminfo\n");
            goto end;
        }

        available_bytes = available_kb * 1024ULL;
        buffer_kb = available_kb * (uint64_t)OEM_MEMORY_SAFETY_BUFFER_PERCENT / 100ULL;
        safe_max_kb = available_kb - buffer_kb;
        safe_max_bytes = safe_max_kb * 1024ULL;

        if (requested_bytes > available_bytes) {
            printf("Error: Requested size (%lu bytes) exceeds available memory (%lu KB = %lu bytes)\n", requested_bytes,
                   available_kb, available_bytes);
            printf("       Reduce test size to avoid Out of Memory (OOM)\n");
            goto end;
        }
        if (requested_bytes > safe_max_bytes) {
            printf("Error: Requested size (%lu bytes) exceeds mlock safe limit (%lu KB = %lu bytes)\n", requested_bytes,
                   safe_max_kb, safe_max_bytes);
            printf("       Reduce test size to avoid Out of Memory (OOM)\n");
            goto end;
        }
        if (requested_bytes < 8192) { /* Minimum 8 KB for memtester */
            printf("Error: Only %s is available for testing; at least 8 KB is required\n", *size_ptr);
            goto end;
        }

        snprintf(size_arg, sizeof(size_arg), "%luB", requested_bytes);
        snprintf(loops_arg, sizeof(loops_arg), "%u", *loops_ptr);

        printf("Memory stress test start (background): size=%lu bytes loops=%u\n", requested_bytes, *loops_ptr);

        if (_memory_stress_start_background(cmd_args, &g_bg_memory) != OEM_ERR_OK)
            goto end;

    } else {
        if (!g_bg_memory.is_running) {
            printf("Error: no memory stress task is running in background\n");
            goto end;
        }

        /* Send SIGTERM to memtester child; monitor thread will clean up */
        kill(g_bg_memory.pid, SIGTERM);
        printf("Memory stress test stop requested\n");
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-memory stress percentage <UINT:percentage> loops <UINT:loops>
 *
 * Wrapper for memtester command. Uses percentage of available memory,
 * calculates available memory, and executes memtester.
 */
cparser_result_t cparser_cmd_oem_memory_stress_percentage_percentage_loops_loops(cparser_context_t *context,
                                                                                 uint32_t *percentage_ptr,
                                                                                 uint32_t *loops_ptr)
{

    uint64_t available_kb;
    uint64_t total_kb;
    uint64_t requested_kb;
    uint64_t buffer_kb;
    uint64_t safe_max_kb;
    uint64_t inused_kb;
    uint64_t target_kb;

    char cmd[512];
    FILE *fp;
    char line[1024];
    int status;
    int percent;
    int ret = OEM_ERR_FAIL;

    if (!context || !percentage_ptr || !loops_ptr)
        goto end;

    percent = *percentage_ptr;
    if (percent == 0 || percent > 100) {
        printf("Error: Percentage must be between 1 and 100\n");
        goto end;
    }

    /* Check available memory */
    if (oem_get_available_memory_kb(&available_kb) != OEM_ERR_OK || oem_get_total_memory_kb(&total_kb) != OEM_ERR_OK) {
        printf("Error: Cannot read available memory from /proc/meminfo\n");
        goto end;
    }

    requested_kb = (total_kb * (uint64_t)percent) / 100ULL;
    inused_kb = total_kb - available_kb;
    buffer_kb = available_kb * (uint64_t)OEM_MEMORY_SAFETY_BUFFER_PERCENT / 100ULL;
    safe_max_kb = available_kb - buffer_kb;

    printf("Safety buffer: %lu KB (%u%% of available)\n", buffer_kb, OEM_MEMORY_SAFETY_BUFFER_PERCENT);
    printf("Trying to test %u%% of total memory (%lu KB)\n", percent, requested_kb);
    printf("Total memory: %lu KB, Available memory: %lu KB, In-use memory: %lu KB\n", total_kb, available_kb,
           inused_kb);

    /*Requested memory is less than or equal to in-use memory*/
    if (requested_kb <= inused_kb) {
        printf("Error: Current memory usage (%lu KB) already exceeds target percentage usage (%d%%, %lu KB)\n",
               inused_kb, percent, requested_kb);
        goto end;
    }

    target_kb = (requested_kb - inused_kb <= safe_max_kb) ? (requested_kb - inused_kb) : safe_max_kb;

    /* Minimum 8 KB for memtester */
    if (target_kb < 8) {
        printf("Error: Only %lu KB is available for testing; at least 8 KB is required\n", target_kb);
        goto end;
    }

    /* Build memtester command */
    snprintf(cmd, sizeof(cmd), "memtester %luK %u", target_kb, *loops_ptr);

    /* Execute memtester via popen */
    fp = popen(cmd, "r");
    if (!fp) {
        printf("Error: Failed to execute memtester\n");
        goto end;
    }

    /* Stream output line by line */
    while (fgets(line, sizeof(line), fp)) {
        printf("%s", line);
    }

    /* Close pipe and check exit status */
    status = pclose(fp);
    if (status == OEM_ERR_FAIL) {
        printf("Error: pclose() failed\n");
        goto end;
    }

    if (WIFEXITED(status)) {
        int exit_code = WEXITSTATUS(status);
        if (exit_code != OEM_ERR_OK) {
            printf("memtester exited with code %d\n", exit_code);
            goto end;
        }
    } else if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        printf("memtester terminated by signal %d\n", sig);
        goto end;
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-memory stress percentage <UINT:percentage> loops <UINT:loops> background ( on | off )
 *   - on  : launch memtester in background; shell returns immediately.
 *   - off : stop background memtester by sending SIGTERM.
 */
cparser_result_t cparser_cmd_oem_memory_stress_percentage_percentage_loops_loops_background_on_off(
    cparser_context_t *context, uint32_t *percentage_ptr, uint32_t *loops_ptr)
{
    int is_on = (TOKEN_CHAR(7, 1) == 'n'); /* 'on'->index1='n'; 'off'->index1='f' */
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    if (is_on) {
        uint64_t available_kb;
        uint64_t total_kb;
        uint64_t requested_kb;
        uint64_t buffer_kb;
        uint64_t safe_max_kb;
        uint64_t inused_kb;
        uint64_t target_kb;
        int percent;
        char size_arg[64];
        char loops_arg[32];
        char *cmd_args[] = {"memtester", size_arg, loops_arg, NULL};

        if (!percentage_ptr || !loops_ptr)
            goto end;

        percent = (int)*percentage_ptr;
        if (percent == 0 || percent > 100) {
            printf("Error: Percentage must be between 1 and 100\n");
            goto end;
        }

        if (g_bg_memory.is_running) {
            printf("Error: memory stress is already running in background\n");
            goto end;
        }

        if (oem_get_available_memory_kb(&available_kb) != OEM_ERR_OK ||
            oem_get_total_memory_kb(&total_kb) != OEM_ERR_OK) {
            printf("Error: Cannot read available memory from /proc/meminfo\n");
            goto end;
        }

        requested_kb = (total_kb * (uint64_t)percent) / 100ULL;
        inused_kb = total_kb - available_kb;
        buffer_kb = available_kb * (uint64_t)OEM_MEMORY_SAFETY_BUFFER_PERCENT / 100ULL;
        safe_max_kb = available_kb - buffer_kb;

        printf("Safety buffer: %lu KB (%u%% of available)\n", buffer_kb, OEM_MEMORY_SAFETY_BUFFER_PERCENT);
        printf("Trying to test %d%% of total memory (%lu KB)\n", percent, requested_kb);
        printf("Total memory: %lu KB, Available memory: %lu KB, In-use memory: %lu KB\n", total_kb, available_kb,
               inused_kb);

        if (requested_kb <= inused_kb) {
            printf("Error: Current memory usage (%lu KB) already exceeds target percentage usage (%d%%, %lu KB)\n",
                   inused_kb, percent, requested_kb);
            goto end;
        }

        target_kb = (requested_kb - inused_kb <= safe_max_kb) ? (requested_kb - inused_kb) : safe_max_kb;

        if (target_kb < 8) {
            printf("Error: Only %lu KB is available for testing; at least 8 KB is required\n", target_kb);
            goto end;
        }

        snprintf(size_arg, sizeof(size_arg), "%luK", target_kb);
        snprintf(loops_arg, sizeof(loops_arg), "%u", *loops_ptr);

        printf("Memory stress test start (background): size=%luK loops=%u\n", target_kb, *loops_ptr);

        if (_memory_stress_start_background(cmd_args, &g_bg_memory) != OEM_ERR_OK)
            goto end;

    } else {
        if (!g_bg_memory.is_running) {
            printf("Error: no memory stress task is running in background\n");
            goto end;
        }

        /* Send SIGTERM to memtester child; monitor thread will clean up */
        kill(g_bg_memory.pid, SIGTERM);
        printf("Memory stress test stop requested\n");
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}