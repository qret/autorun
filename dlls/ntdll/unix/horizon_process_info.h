/*
 * What the Horizon server answers about its process: get_process_info,
 * get_process_debug_info, get_process_image_name, get_process_vm_counters,
 * process_in_job.
 *
 * wineserver keeps an object for every process. On the Switch there is one
 * process and the server runs inside it, so it answers from what the process
 * knows of itself: its PEB, the image path in the PEB's parameters, its
 * machine and its memory. No handle to another process can exist, as
 * open_process refuses every other id. Without these answers
 * NtQueryInformationProcess on an opened handle of the process was
 * STATUS_NOT_IMPLEMENTED for its image name, debug port, priority, session,
 * times and memory, which Windows and Wine answer: Ultimate ASI Loader in
 * Stranglehold asked for one of them and read through the NULL it got.
 */

#ifndef __WINE_HORIZON_PROCESS_INFO_H
#define __WINE_HORIZON_PROCESS_INFO_H

/* The values wineserver gives a running process (server/process.c). */
#define HORIZON_PROCESS_STILL_ACTIVE     0x103
#define HORIZON_PROCESS_PRIOCLASS_NORMAL 2
#define HORIZON_PROCESS_BASE_PRIORITY    8
#define HORIZON_PROCESS_SESSION_ID       1

/* The wire layouts are those of include/wine/server_protocol.h, which
 * server/request_handlers.h asserts. */
struct horizon_get_process_info_request
{
    struct horizon_server_request_header header;
    unsigned int handle;
};

struct horizon_get_process_info_reply
{
    struct horizon_server_reply_header header;
    unsigned int pid;
    unsigned int ppid;
    unsigned long long affinity;
    unsigned long long peb;
    long long start_time;
    long long end_time;
    unsigned int session_id;
    int exit_code;
    unsigned short priority;
    unsigned short base_priority;
    unsigned short disable_boost;
    unsigned short machine;
};

struct horizon_get_process_debug_info_reply
{
    struct horizon_server_reply_header header;
    unsigned int debug;
    int debug_children;
};

struct horizon_get_process_image_name_request
{
    struct horizon_server_request_header header;
    unsigned int handle;
    unsigned int pid;
    int win32;
};

struct horizon_get_process_image_name_reply
{
    struct horizon_server_reply_header header;
    unsigned int len;
    char __pad_12[4];
};

/* process_in_job: no job objects exist on the Switch (create_job is not
 * answered), so the process is in none, and a job handle names no job. */
#define HORIZON_STATUS_PROCESS_NOT_IN_JOB 0x00000123u

struct horizon_process_in_job_request
{
    struct horizon_server_request_header header;
    unsigned int job;
    unsigned int process;
    char __pad_20[4];
};

struct horizon_get_process_vm_counters_reply
{
    struct horizon_server_reply_header header;
    unsigned long long peak_virtual_size;
    unsigned long long virtual_size;
    unsigned long long peak_working_set_size;
    unsigned long long working_set_size;
    unsigned long long pagefile_usage;
    unsigned long long peak_pagefile_usage;
};

static inline void horizon_process_fill_info( struct horizon_get_process_info_reply *reply, unsigned int pid,
                                              unsigned long long affinity, unsigned long long peb,
                                              long long start_time, unsigned short machine )
{
    reply->pid = pid;
    reply->ppid = 0; /* started by no Windows process */
    reply->affinity = affinity;
    reply->peb = peb;
    reply->start_time = start_time;
    reply->end_time = 0;
    reply->session_id = HORIZON_PROCESS_SESSION_ID;
    reply->exit_code = HORIZON_PROCESS_STILL_ACTIVE;
    reply->priority = HORIZON_PROCESS_PRIOCLASS_NORMAL;
    reply->base_priority = HORIZON_PROCESS_BASE_PRIORITY;
    reply->disable_boost = 0;
    reply->machine = machine;
}

/* The image's name as get_process_image_name gives it, from the DOS path in
 * the PEB (len characters). wineserver keeps the NT name, \??\Z:\...\x.exe,
 * and gives it as it is, or with win32 drops the \??\ of a drive path and
 * turns any other \??\ into \\?\. A path that is \\?\... already keeps its
 * body. Writes the name to out when it fits in max characters; returns its
 * length in characters, 0 for no path. */
static inline unsigned int horizon_process_image_name( const unsigned short *path, unsigned int len, int win32,
                                                       unsigned short *out, unsigned int max )
{
    static const unsigned short nt_prefix[4] = { '\\', '?', '?', '\\' };
    static const unsigned short win32_prefix[4] = { '\\', '\\', '?', '\\' };
    const unsigned short *body = path, *prefix;
    unsigned int body_len = len, prefix_len = 4, i;

    if (!len) return 0;
    if (len >= 4 && path[0] == '\\' && (path[1] == '\\' || path[1] == '?') && path[2] == '?' && path[3] == '\\')
    {
        body += 4;
        body_len -= 4;
    }
    prefix = win32 ? win32_prefix : nt_prefix;
    if (win32 && body_len > 2 && body[1] == ':') prefix_len = 0;
    if (prefix_len + body_len > max) return prefix_len + body_len;
    for (i = 0; i < prefix_len; i++) out[i] = prefix[i];
    for (i = 0; i < body_len; i++) out[prefix_len + i] = body[i];
    return prefix_len + body_len;
}

/* The highest figures seen, for the peak counters. */
struct horizon_process_memory_peaks
{
    unsigned long long virtual_size;
    unsigned long long working_set;
};

/* The memory counters from the program's own pages (Wine's page pools,
 * [MEMUSE]'s program_mb) and the process's use of the heap (used_mb): the
 * program's pages are its working set and its private memory, and the
 * process's whole use is its virtual size, never less than its pages. */
static inline void horizon_process_vm_counters( struct horizon_process_memory_peaks *peaks,
                                                unsigned long long program, unsigned long long used,
                                                struct horizon_get_process_vm_counters_reply *reply )
{
    unsigned long long virtual_size = used > program ? used : program;

    if (virtual_size > peaks->virtual_size) peaks->virtual_size = virtual_size;
    if (program > peaks->working_set) peaks->working_set = program;
    reply->virtual_size = virtual_size;
    reply->peak_virtual_size = peaks->virtual_size;
    reply->working_set_size = program;
    reply->peak_working_set_size = peaks->working_set;
    reply->pagefile_usage = program;
    reply->peak_pagefile_usage = peaks->working_set;
}

#endif /* __WINE_HORIZON_PROCESS_INFO_H */
