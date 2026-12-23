/*
INPUT-TO-PHOTON TIMESTAMPS (cl_lat_stats, default 0; lat19, 2026-12-22).

With cl_lat_stats 1 every rendered frame writes one line to cl_lat_stats_file
(default <homedir>/lat_frames.txt) with CLOCK_MONOTONIC microseconds (the clock
Sys_Microseconds and the test tools use) of each step from the input to the present:

  F <id> frame=<CL_Frame start> in=<first input given to the game since the last
    frame>/<k|m> etl0= etl1=<ET's Com_Frame> scr0=<SCR_UpdateScreen start>
    fence=<R_BeginFrame's frame fence waited> acq=<swapchain image acquired>
    sub=<frame's vkQueueSubmit returned> p0= p1=<vkQueuePresentKHR> w0= w1=<the
    pt_wait_gpu_before_input wait> gpu=<the GPU profiler's whole-frame ms, as it
    reports it this frame>
  G <id> done=<the frame's GPU work finished (a fence after its submit, waited by
    a thread)>

and draws the frame's id as 16 black/white squares 8x8 in the screen's bottom-left
row (x 0..127, the last 8 rows), so a screen grab says which frame it shows: the
photon time of every frame, compared with the lines above (scripts/photon.c).
0 = nothing timed, drawn or written; the frame is unchanged.
*/

#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    LAT_FRAME,
    LAT_INPUT,
    LAT_ETL0,
    LAT_ETL1,
    LAT_SCR0,
    LAT_FENCE,
    LAT_ACQ,
    LAT_SUBMIT,
    LAT_PRES0,
    LAT_PRES1,
    LAT_WAIT0,
    LAT_WAIT1,
    LAT_COUNT
} lat_mark_t;

extern int lat_stats_on;                 // cl_lat_stats, read once per CL_Frame

void        LAT_FrameStart(void);        // CL_Frame, first thing
void        LAT_Mark(lat_mark_t m);      // the step's time, this frame (last call wins)
void        LAT_Input(char kind);        // input handed to the game (first since the frame wins)
void        LAT_SetGpuMs(double ms);
unsigned    LAT_FrameId(void);
void        LAT_FrameEnd(void);          // SCR_UpdateScreen, after R_EndFrame: the line, next id
void        LAT_GpuDone(unsigned id, uint64_t t_us);   // any thread
