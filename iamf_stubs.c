/*
 *  What the library needs and the module gets here:
 *   - its messages, sent to GPAC's log instead of the standard error, which also
 *     avoids the clock functions that no solver exports;
 *   - the float functions of libm that mm_solver_minimal_1.0.1 does not export
 *     (asinf, fmaxf and fminf are missing from the full solvers too). Compiled
 *     with -fno-builtin, so that the compiler does not turn them back into calls
 *     to themselves.
 */

#include <emscripten/emscripten.h>
#include <gpac/filters.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>

/* levels of clog.h: 0 fatal, 1 error, 2 warning, 3 and more for details */
void log_impl(const char *tag, int level, const char *module, const char *function, int line, const char *fmt, ...);
void set_log_level(int level);

void log_impl(const char *tag, int level, const char *module, const char *function, int line, const char *fmt, ...)
{
	char text[256];
	va_list ap;
	(void)tag, (void)module, (void)function, (void)line;
	if (level > 2)
		return;
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	GF_LOG(GF_LOG_INFO, GF_LOG_CODEC, ("[IAMFDec] %s\n", text));
}

void set_log_level(int level)
{
	(void)level;
}

#ifdef __EMSCRIPTEN__

/* the FDK AAC library prints through it, in functions that decoding never calls */
int vsprintf(char *out, const char *format, va_list args)
{
	(void)format;
	(void)args;
	if (out) out[0] = 0;
	return 0;
}
float sinf(float x) { return (float)sin((double)x); }
float cosf(float x) { return (float)cos((double)x); }
float tanf(float x) { return (float)tan((double)x); }
float asinf(float x) { return (float)asin((double)x); }
float acosf(float x) { return (float)acos((double)x); }
float atanf(float x) { return (float)atan((double)x); }
float atan2f(float y, float x) { return (float)atan2((double)y, (double)x); }
float fmaxf(float a, float b) { return a != a || a < b ? b : a; }
float fminf(float a, float b) { return a != a || a > b ? b : a; }
#endif
