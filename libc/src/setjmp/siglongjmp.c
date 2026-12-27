#include <setjmp.h>
#include <signal.h>

void siglongjmp(sigjmp_buf env, int val) {
    if (env->__saved) {
        sigset_t mask = {{env->__mask}};
        sigprocmask(SIG_SETMASK, &mask, nullptr);
    }
    longjmp(env, val);
}
