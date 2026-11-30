#include "exec_memory.h"
#include "common/log.h"
#include <sys/mman.h>

#if defined(__ORBIS__) || defined(__PS4__) || defined(PS4)
#include <orbis/libkernel.h>
// Signatures as documented by the PS4 homebrew community (the SDK header declares them as void()).
typedef int (*JitCreateShared)(const char* name, size_t len, int max_prot, int* fd);
typedef int (*JitCreateAlias)(int fd, int max_prot, int* alias_fd);

// The JIT calls live in libkernel_sys, which the OpenOrbis stub libkernel doesn't export,
// so resolve them at runtime. Any failure leaves the emulator on the interpreter.
static bool resolve_jit_api(JitCreateShared& create, JitCreateAlias& alias) {
    static const char* kModules[] = {"libkernel_sys.sprx", "/system/common/lib/libkernel_sys.sprx",
                                     "libkernel.sprx", "/system/common/lib/libkernel.sprx"};
    for (const char* m : kModules) {
        int h = (int)sceKernelLoadStartModule(m, 0, nullptr, 0, nullptr, nullptr);
        if (h <= 0) continue;
        void* a = nullptr;
        void* b = nullptr;
        if (sceKernelDlsym(h, "sceKernelJitCreateSharedMemory", &a) == 0 && a &&
            sceKernelDlsym(h, "sceKernelJitCreateAliasOfSharedMemory", &b) == 0 && b) {
            create = (JitCreateShared)a;
            alias = (JitCreateAlias)b;
            return true;
        }
    }
    return false;
}

bool ExecMemory::allocate(size_t bytes) {
    int fd = -1, alias_fd = -1;
    JitCreateShared create = nullptr;
    JitCreateAlias create_alias = nullptr;
    if (!resolve_jit_api(create, create_alias)) {
        LOGW("jit", "PS4 JIT API not found");
        return false;
    }
    if (create(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, &fd) < 0) return false;
    if (create_alias(fd, PROT_READ | PROT_WRITE, &alias_fd) < 0) return false;
    void* x = mmap(nullptr, bytes, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    void* w = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, alias_fd, 0);
    if (x == MAP_FAILED || w == MAP_FAILED) return false;
    rx = (u8*)x;
    rw = (u8*)w;
    size = bytes;
    return true;
}
#else
bool ExecMemory::allocate(size_t bytes) {
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
    rw = rx = (u8*)p;
    size = bytes;
    return true;
}
#endif

void ExecMemory::release() {
    if (rx) munmap(rx, size);
    if (rw && rw != rx) munmap(rw, size);
    rw = rx = nullptr;
    size = 0;
}
