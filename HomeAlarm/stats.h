// =============================================================================
// stats.h  -  per-task timing measurement, printed over Serial with 't'.
//
// A task calls timingBegin() as the first line of each run and timingEnd() as
// the last. We record period (start-to-start) and execution time (start-to-end)
// min / avg / max, plus overruns. This is the "measured timing of the 50 Hz
// task" for the report, and the before/after numbers for the live change.
// =============================================================================
#pragma once
#include <Arduino.h>

struct TaskTiming {
  const char  *name;
  uint32_t     expectedPeriodUs;
  // accumulated since the last report (guarded by mux; writer and reader are
  // on different cores, so a spinlock-based critical section is required)
  portMUX_TYPE mux;
  int64_t      lastStartUs;
  int64_t      curStartUs;
  uint32_t     n;
  uint32_t     pMin, pMax;
  uint64_t     pSum;
  uint32_t     eMin, eMax;
  uint64_t     eSum;
  uint32_t     overruns;     // runs whose exec time exceeded the period, or missed deadlines
  uint32_t     missed;       // beam only: timer ticks that arrived while still busy
};

void timingInit(TaskTiming &t, const char *name, uint32_t hz);
void timingBegin(TaskTiming &t);
void timingEnd(TaskTiming &t);
void timingAddOverrun(TaskTiming &t, uint32_t count = 1);
void timingAddMissed(TaskTiming &t, uint32_t count);
// Print and reset the window.
void timingReport(TaskTiming &t, Print &out);

extern TaskTiming g_timingBeam;   // 128 Hz task
extern TaskTiming g_timingFsm;    // 50 Hz task

// BLE latency: notifyQ enqueue -> notify() returned
struct LatencyStat { portMUX_TYPE mux; uint32_t n, minUs, maxUs; uint64_t sumUs; };
extern LatencyStat g_bleLatency;
void latencyAdd(LatencyStat &s, uint32_t us);
void latencyReport(LatencyStat &s, const char *name, Print &out);
