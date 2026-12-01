/* glextra.c - GL ES 2 entry points that the card's libraries import and that
 * the GL bridge (spike2-vpx's glbridge.c) and the rasteriser (glraster.c) do
 * not have. UnSpike's own file, linked into libGLESv2.so.2 beside them.
 *
 * libcairo.so.2 links its GL backend against libGLESv2 and needs these five
 * symbols at load time. GStreamer's cairo plugin loads libcairo, and the
 * missing glStencilOp made that plugin fail on every start; GStreamer then
 * rewrote its registry and tried its external plugin scanner again. The
 * game never draws through cairo's GL backend (the plugin renders into
 * memory images), and the bridge's protocol has no stencil, depth-mask or
 * colour-mask opcodes, so they are no-ops here, logged once.
 *
 * Weak, so a backend that implements one later takes precedence. */

extern long write(int, const void *, unsigned long);

static void once(const char *msg, unsigned long len, int *said)
{
    if (!*said) { *said = 1; write(2, msg, len); }
}
#define SAY(s) do { static int said_; once(s, sizeof s - 1, &said_); } while (0)

__attribute__((weak)) void glClearStencil(int s)
{ (void)s; SAY("[glextra] glClearStencil: no-op\n"); }

__attribute__((weak)) void glColorMask(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{ (void)r; (void)g; (void)b; (void)a; SAY("[glextra] glColorMask: no-op\n"); }

__attribute__((weak)) void glDepthMask(unsigned char flag)
{ (void)flag; SAY("[glextra] glDepthMask: no-op\n"); }

__attribute__((weak)) void glStencilFunc(unsigned int func, int ref, unsigned int mask)
{ (void)func; (void)ref; (void)mask; SAY("[glextra] glStencilFunc: no-op\n"); }

/* the rasteriser (glraster.c, no screen) reads tightly packed rows only */
__attribute__((weak)) void glPixelStorei(unsigned int pname, int param)
{ (void)pname; (void)param; }

__attribute__((weak)) void glStencilOp(unsigned int fail, unsigned int zfail, unsigned int zpass)
{ (void)fail; (void)zfail; (void)zpass; SAY("[glextra] glStencilOp: no-op\n"); }
