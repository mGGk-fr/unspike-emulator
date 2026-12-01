/* setjmp.h - the declarations the guest-side shims need from glibc's
 * <setjmp.h>, for building them without a glibc sysroot (clang + the card's
 * own libc.so.6). Written from the glibc 2.21 ARM ABI, not copied: jmp_buf is
 * 64 ints, 8-byte aligned, followed by the saved-mask flag and a 1024-bit
 * sigset, and sigsetjmp is the macro over __sigsetjmp. */
#ifndef UNSPIKE_GUEST_SETJMP_H
#define UNSPIKE_GUEST_SETJMP_H

typedef int __jmp_buf[64] __attribute__((__aligned__(8)));
typedef struct { unsigned long __val[1024 / (8 * sizeof(unsigned long))]; } __sigset_t;
struct __jmp_buf_tag {
    __jmp_buf __jmpbuf;
    int __mask_was_saved;
    __sigset_t __saved_mask;
};
typedef struct __jmp_buf_tag jmp_buf[1];
typedef struct __jmp_buf_tag sigjmp_buf[1];

extern int setjmp(jmp_buf env);
extern int _setjmp(struct __jmp_buf_tag env[1]);
extern int __sigsetjmp(struct __jmp_buf_tag env[1], int savemask);
extern void longjmp(struct __jmp_buf_tag env[1], int val) __attribute__((__noreturn__));
extern void siglongjmp(sigjmp_buf env, int val) __attribute__((__noreturn__));
#define sigsetjmp(env, savemask) __sigsetjmp(env, savemask)

#endif
