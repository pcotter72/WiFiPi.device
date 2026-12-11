// SPDX-License-Identifier: MPL-2.0 OR GPL-2.0+
#ifndef __DEBUG_H
#define __DEBUG_H

#ifdef DEBUG
#include <stdarg.h>

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#ifndef EXEC_BASE_NAME
#define __NOLIBBASE__
#define EXEC_BASE_NAME (*(struct ExecBase **)4UL)
#endif
#include <proto/exec.h>
#endif

#define Kprintf PrintPistorm

#ifdef DEBUG_HIGH
#define KprintfH PrintPistorm
#else
#define KprintfH(...)
#endif

#define KASSERT(cond, msg) do { if (!(cond)) KprintfH("[kassert] " msg "\n"); } while (0)

static void putch(UBYTE data asm("d0"), APTR dummy asm("a3"))
{
	/* Explicitly save/restore A6: the named-register approach lets GCC
	 * clobber A6 without saving it, corrupting the caller's library base. */
	(void)dummy; (void)data;
	asm volatile (
		"tst.b  d0\n\t"
		"beq.s  1f\n\t"
		"move.l a6,-(sp)\n\t"
		"move.l (4).w,a6\n\t"   /* ExecBase */
		"jsr    -516(a6)\n\t"   /* RawPutChar(d0) */
		"move.l (sp)+,a6\n\t"
		"1:"
		: : : "cc", "d0", "d1", "a0", "a1", "memory"
	);
}

/* noinline: static inline variadic functions miscompile with -fomit-frame-pointer —
 * va_start gets the wrong stack offset when inlined, feeding RawDoFmt a garbage
 * data pointer and crashing before a single character reaches Sashimi. */
static void __attribute__((noinline)) PrintPistorm(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
	RawDoFmt((CONST_STRPTR)fmt, args, (APTR)putch, NULL);
#pragma GCC diagnostic pop
	va_end(args);
}

#else
#define Kprintf(...)
#define KprintfH(...)
#define KASSERT(cond, msg) ((void)0)
#endif

#endif