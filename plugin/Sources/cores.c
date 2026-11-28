// Keeps the game's second CPU core free for the game (issue #6).
//
// While it starts, CTRPluginFramework 0.8.0 makes the worker threads of its
// task scheduler, and one of them sits on core 1, the system core. Some early
// games (Ocarina of Time 3D, Ridge Racer 3D, Pac-Man & Galaga Dimensions) start
// their sound thread on core 1 a moment later, the kernel refuses a second
// application thread there (0xE0A01839) and the game closes with an ErrDisp.
// gionko's 3DS Link plugin tracked this down first; see its core_plan.hpp.
//
// Mole never schedules a task, so the workers only wait on an event, and core 0
// does them just as well. Two linker wraps (Makefile) move every thread the
// scheduler asks for on core 1 over to core 0, in every game. The plugin's main
// thread, the game's own threads and anything made later are left alone.
#include <3ds.h>

static volatile int moving;
int cmThreadsMoved;  // read by main.cpp for plugin.log

Result __real_svcCreateThread(Handle* thread, ThreadFunc entry, u32 arg, u32* stackTop, s32 prio, s32 core);
Result __wrap_svcCreateThread(Handle* thread, ThreadFunc entry, u32 arg, u32* stackTop, s32 prio, s32 core) {
  if (moving && core == 1) core = 0, cmThreadsMoved++;
  return __real_svcCreateThread(thread, entry, arg, stackTop, prio, core);
}

// CTRPluginFramework::Scheduler::Initialize()
void __real__ZN18CTRPluginFramework9Scheduler10InitializeEv(void);
void __wrap__ZN18CTRPluginFramework9Scheduler10InitializeEv(void) {
  moving = 1;
  __real__ZN18CTRPluginFramework9Scheduler10InitializeEv();
  moving = 0;
}
