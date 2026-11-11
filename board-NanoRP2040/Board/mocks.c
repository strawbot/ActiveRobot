// mocks.c — board glue every TimbreOS/Robot board port needs, regardless of
// what hardware it drives. See board-NanoR4/Board/mocks.c for the reference
// this was adapted from.

#include "ttypes.h"
#include "tea.h"
#include "cli.h"
#include "byteq.h"
#include "timeout.h"
#include "printers.h"
#include "cli_transport.h"

#include <reent.h>
#include <sys/types.h>
#include <stddef.h>

// Every black hole ends here. postmortem isn't wired up on this board yet
// (see board CLAUDE.md — RP2040's watchdog scratch registers are too few
// for POSTMORTEM_WORDS, needs its own design), so there is no record left
// behind; this just halts safely rather than spinning the motors/outputs
// this board doesn't drive yet either.
void system_failure(Long reason) {
    (void)reason;
    while (true) {}
}

// newlib's setjmp.o (used by cli.c's stack-fault recovery) carries an EHABI
// unwind entry naming this personality routine. Without a local definition
// the linker pulls libgcc's C++ unwinder -> abort -> raise -> _kill/_getpid
// (dead code plus "not implemented" link warnings). Pure C never unwinds.
void __aeabi_unwind_cpp_pr0(void) { system_failure(0); }

void show_cli(void) {
    print("\nActive transport: "); print(cli_transport_active_name()); printCr();
}

void output(void) {
    Timeout box;
    setTimeout(secs(1), &box);
    while (fullbq(emitq))
        if (checkTimeout(&box))
            pullbq(emitq);
        else
            action_slice();
}

// ── newlib reentrant syscall stubs ─────────────────────────────────────────
// Providing strong defs for the _r variants keeps libc's closer.o / lseekr.o /
// readr.o / writer.o out of the link, which silences the "not implemented"
// warnings embedded in their .gnu.warning.* sections.
int _close_r(struct _reent *r, int fd) {
    (void)r; (void)fd;
    return -1;
}

_off_t _lseek_r(struct _reent *r, int fd, _off_t off, int whence) {
    (void)r; (void)fd; (void)off; (void)whence;
    return (_off_t)-1;
}

_ssize_t _read_r(struct _reent *r, int fd, void *buf, size_t n) {
    (void)r; (void)fd; (void)buf; (void)n;
    return -1;
}

_ssize_t _write_r(struct _reent *r, int fd, const void *buf, size_t n) {
    (void)r; (void)fd; (void)buf;
    return (_ssize_t)n;   // pretend success so callers don't retry-loop
}
