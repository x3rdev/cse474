// =============================================================================
// stats.cpp  -  task timing statistics (see stats.h)
// =============================================================================
#include "stats.h"
#include "config.h"

TaskTiming  g_timingBeam;
TaskTiming  g_timingFsm;
LatencyStat g_bleLatency = { portMUX_INITIALIZER_UNLOCKED, 0, UINT32_MAX, 0, 0 };

static void resetWindow(TaskTiming &t) {
  t.n = 0;
  t.pMin = UINT32_MAX; t.pMax = 0; t.pSum = 0;
  t.eMin = UINT32_MAX; t.eMax = 0; t.eSum = 0;
  t.overruns = 0; t.missed = 0;
}

void timingInit(TaskTiming &t, const char *name, uint32_t hz) {
  t.mux = portMUX_INITIALIZER_UNLOCKED;
  t.name = name;
  t.expectedPeriodUs = 1000000UL / hz;
  t.lastStartUs = 0;
  t.curStartUs = 0;
  resetWindow(t);
}

void timingBegin(TaskTiming &t) {
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&t.mux);
  if (t.lastStartUs) {
    uint32_t p = (uint32_t)(now - t.lastStartUs);
    if (p < t.pMin) t.pMin = p;
    if (p > t.pMax) t.pMax = p;
    t.pSum += p;
  }
  t.lastStartUs = now;
  t.curStartUs = now;
  portEXIT_CRITICAL(&t.mux);
}

void timingEnd(TaskTiming &t) {
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&t.mux);
  uint32_t e = (uint32_t)(now - t.curStartUs);
  if (e < t.eMin) t.eMin = e;
  if (e > t.eMax) t.eMax = e;
  t.eSum += e;
  t.n++;
  if (e > t.expectedPeriodUs) t.overruns++;
  portEXIT_CRITICAL(&t.mux);
}

void timingAddOverrun(TaskTiming &t, uint32_t count) {
  portENTER_CRITICAL(&t.mux);
  t.overruns += count;
  portEXIT_CRITICAL(&t.mux);
}

void timingAddMissed(TaskTiming &t, uint32_t count) {
  portENTER_CRITICAL(&t.mux);
  t.missed += count;
  portEXIT_CRITICAL(&t.mux);
}

void timingReport(TaskTiming &t, Print &out) {
  TaskTiming c;
  portENTER_CRITICAL(&t.mux);
  c = t;                 // copy, then reset the live window
  resetWindow(t);
  portEXIT_CRITICAL(&t.mux);

  if (c.n < 2) { out.printf("%-9s no samples yet\n", c.name); return; }
  uint32_t periods = c.n - 1;   // first run of the window has no previous start in-window
  out.printf("%-9s n=%-5lu period us: min %lu avg %lu max %lu (target %lu, %.2f Hz)\n",
             c.name, (unsigned long)c.n, (unsigned long)c.pMin,
             (unsigned long)(c.pSum / (periods ? periods : 1)), (unsigned long)c.pMax,
             (unsigned long)c.expectedPeriodUs,
             c.pSum ? 1e6 * periods / (double)c.pSum : 0.0);
  uint32_t eAvg = (uint32_t)(c.eSum / c.n);
  out.printf("%-9s          exec us:  min %lu avg %lu max %lu  -> U = C/T = %.2f%%  overruns %lu  missed %lu\n",
             "", (unsigned long)c.eMin, (unsigned long)eAvg, (unsigned long)c.eMax,
             100.0 * eAvg / c.expectedPeriodUs, (unsigned long)c.overruns, (unsigned long)c.missed);
}

void latencyAdd(LatencyStat &s, uint32_t us) {
  portENTER_CRITICAL(&s.mux);
  s.n++;
  s.sumUs += us;
  if (us < s.minUs) s.minUs = us;
  if (us > s.maxUs) s.maxUs = us;
  portEXIT_CRITICAL(&s.mux);
}

void latencyReport(LatencyStat &s, const char *name, Print &out) {
  portENTER_CRITICAL(&s.mux);
  LatencyStat c = s;
  portEXIT_CRITICAL(&s.mux);
  if (!c.n) { out.printf("%s: no samples yet\n", name); return; }
  out.printf("%s: n=%lu min %lu us avg %lu us max %lu us\n", name, (unsigned long)c.n,
             (unsigned long)c.minUs, (unsigned long)(c.sumUs / c.n), (unsigned long)c.maxUs);
}
