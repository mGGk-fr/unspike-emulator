/* eglextra.c - EGL entry points that the card's libraries import and that
 * spike2-vpx's eglshim.c does not have. UnSpike's own file, linked into
 * libEGL.so.1 beside it.
 *
 * libcairo.so.2 imports these for its EGL device, which the game never
 * creates (GStreamer's cairo plugin draws into memory images); they only
 * have to exist for the library to load. Each answers "nothing": no pbuffer,
 * no current context or surface, and empty strings.
 *
 * Weak, so eglshim takes precedence if it implements one later. */

#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_CLIENT_APIS 0x308D

__attribute__((weak)) void *eglCreatePbufferSurface(void *dpy, void *cfg, const int *attr)
{ (void)dpy; (void)cfg; (void)attr; return 0; }

__attribute__((weak)) int eglDestroySurface(void *dpy, void *surf)
{ (void)dpy; (void)surf; return 1; }

__attribute__((weak)) void *eglGetCurrentContext(void) { return 0; }

__attribute__((weak)) void *eglGetCurrentSurface(int which) { (void)which; return 0; }

__attribute__((weak)) int eglQueryContext(void *dpy, void *ctx, int attr, int *value)
{ (void)dpy; (void)ctx; (void)attr; if (value) *value = 0; return 0; }

__attribute__((weak)) const char *eglQueryString(void *dpy, int name)
{
    (void)dpy;
    switch (name) {
    case EGL_VENDOR: return "UnSpike";
    case EGL_VERSION: return "1.4";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    case EGL_EXTENSIONS: return "";
    }
    return 0;
}
