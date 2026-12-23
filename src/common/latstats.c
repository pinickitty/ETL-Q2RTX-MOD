// cl_lat_stats: per-frame input-to-present timestamps (common/latstats.h)

#include "shared/shared.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/latstats.h"
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
static SRWLOCK lat_srw = SRWLOCK_INIT;
#define LAT_LOCK()   AcquireSRWLockExclusive(&lat_srw)
#define LAT_UNLOCK() ReleaseSRWLockExclusive(&lat_srw)
#else
#include <pthread.h>
static pthread_mutex_t lat_lock = PTHREAD_MUTEX_INITIALIZER;
#define LAT_LOCK()   pthread_mutex_lock(&lat_lock)
#define LAT_UNLOCK() pthread_mutex_unlock(&lat_lock)
#endif

uint64_t Sys_Microseconds(void);

int lat_stats_on;

static cvar_t          *cl_lat_stats;
static cvar_t          *cl_lat_stats_file;
static FILE            *lat_file;
static uint64_t         lat_t[LAT_COUNT];
static char             lat_in_kind;
static double           lat_gpu_ms;
static unsigned         lat_id = 1;

static void lat_open(void)
{
    char path[MAX_OSPATH];
    if (cl_lat_stats_file->string[0])
        Q_strlcpy(path, cl_lat_stats_file->string, sizeof(path));
    else
        Q_snprintf(path, sizeof(path), "%s/lat_frames.txt", Cvar_VariableString("homedir"));
    lat_file = fopen(path, "a");
    if (!lat_file)
        Com_WPrintf("cl_lat_stats: cannot open %s\n", path);
    else
        Com_Printf("cl_lat_stats: frames to %s\n", path);
}

void LAT_FrameStart(void)
{
    if (!cl_lat_stats) {
        cl_lat_stats = Cvar_Get("cl_lat_stats", "0", 0);
        cl_lat_stats_file = Cvar_Get("cl_lat_stats_file", "", 0);
    }
    int on = cl_lat_stats->integer != 0;
    if (on && !lat_file)
        lat_open();
    if (!on && lat_file) {
        LAT_LOCK();
        fclose(lat_file);
        lat_file = NULL;
        LAT_UNLOCK();
    }
    lat_stats_on = on && lat_file;
    if (lat_stats_on)
        lat_t[LAT_FRAME] = Sys_Microseconds();
}

void LAT_Mark(lat_mark_t m)
{
    if (lat_stats_on)
        lat_t[m] = Sys_Microseconds();
}

void LAT_Input(char kind)
{
    if (lat_stats_on && !lat_t[LAT_INPUT]) {
        lat_t[LAT_INPUT] = Sys_Microseconds();
        lat_in_kind = kind;
    }
}

void LAT_SetGpuMs(double ms)
{
    lat_gpu_ms = ms;
}

unsigned LAT_FrameId(void)
{
    return lat_id;
}

void LAT_FrameEnd(void)
{
    if (!lat_stats_on)
        return;
    LAT_LOCK();
    if (lat_file) {
        const uint64_t *t = lat_t;
        fprintf(lat_file, "F %u frame=%llu in=%llu/%c etl0=%llu etl1=%llu scr0=%llu fence=%llu acq=%llu sub=%llu p0=%llu p1=%llu"
                " w0=%llu w1=%llu gpu=%.3f\n", lat_id,
                (unsigned long long)t[LAT_FRAME], (unsigned long long)t[LAT_INPUT], lat_in_kind ? lat_in_kind : '-',
                (unsigned long long)t[LAT_ETL0], (unsigned long long)t[LAT_ETL1], (unsigned long long)t[LAT_SCR0],
                (unsigned long long)t[LAT_FENCE], (unsigned long long)t[LAT_ACQ], (unsigned long long)t[LAT_SUBMIT],
                (unsigned long long)t[LAT_PRES0], (unsigned long long)t[LAT_PRES1],
                (unsigned long long)t[LAT_WAIT0], (unsigned long long)t[LAT_WAIT1], lat_gpu_ms);
    }
    LAT_UNLOCK();
    for (int i = 0; i < LAT_COUNT; i++)
        if (i != LAT_FRAME)
            lat_t[i] = 0;
    lat_in_kind = 0;
    lat_id = (lat_id + 1) & 0xffff;
    if (!lat_id)
        lat_id = 1;
}

void LAT_GpuDone(unsigned id, uint64_t t_us)
{
    LAT_LOCK();
    if (lat_file)
        fprintf(lat_file, "G %u done=%llu\n", id, (unsigned long long)t_us);
    LAT_UNLOCK();
}
