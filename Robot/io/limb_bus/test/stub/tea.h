// Host-test stub for TimbreOS tea.h: just the scheduler surface limb_bus uses,
// backed by the virtual-time event queue in limb_bus_sim_test.c.
#ifndef STUB_TEA_H
#define STUB_TEA_H
#include "ttypes.h"
#define ONE_SECOND 10000 // 100 us tick, same as the real boards
#define msec(t) ((Long)(((Octet)(t)*ONE_SECOND) / 1000))
#define to_msec(n) ((Long)((Octet)(n)*1000/ONE_SECOND))
#define safe(code) { code }
void no_action(void);
void later(vector action);
void after(Long t, vector action);
void stop_te(vector action);
#define when(ev, fn) ((ev)[0] = (vector)(fn))
#define never(ev) ((ev)[0] = (vector)no_action)
#endif
