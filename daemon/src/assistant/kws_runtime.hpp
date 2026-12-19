#pragma once

#include <dlfcn.h>

#ifdef OPENSTATION_KWS_RUNTIME
#include "utils/logger.hpp"
#include <android/dlext.h>
#include <fcntl.h>
#include <link.h>
#include <unistd.h>
#include <cstdint>

// A read-only, page-aligned ELF asset in the OTA-verified executable.
// The Android linker maps it directly. No extraction or /data/lib writes.
asm(".pushsection .rodata.kws_runtime,\"a\",%progbits\n"
    ".balign 16384\n"
    ".hidden openstation_kws_elf\n"
    "openstation_kws_elf:\n"
    ".incbin \"" OPENSTATION_KWS_RUNTIME "\"\n"
    ".popsection\n");
extern "C" const unsigned char openstation_kws_elf[];
#endif

namespace openstation {
inline void* load_kws_runtime(const char* installed_path) {
#ifdef OPENSTATION_KWS_RUNTIME
    // File offsets and relocated virtual addresses can differ. Resolve
    // the containing LOAD segment instead of assuming a linker layout.
    off64_t offset = -1;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* result) {
        const auto addr = reinterpret_cast<uintptr_t>(openstation_kws_elf);
        for (size_t i = 0; i < info->dlpi_phnum; ++i) {
            const auto& segment = info->dlpi_phdr[i];
            const auto start = info->dlpi_addr + segment.p_vaddr;
            if (segment.p_type != PT_LOAD || addr < start || addr - start >= segment.p_filesz)
                continue;
            *static_cast<off64_t*>(result) = segment.p_offset + (addr - start);
            return 1;
        }
        return 0;
    }, &offset);
    if (offset > 0) {
        const int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            android_dlextinfo ext{};
            ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD | ANDROID_DLEXT_USE_LIBRARY_FD_OFFSET;
            ext.library_fd = fd;
            ext.library_fd_offset = offset;
            void* handle = android_dlopen_ext("libsherpa-onnx-c-api.so", RTLD_NOW | RTLD_LOCAL, &ext);
            close(fd);
            if (handle) {
                LOGI("WakeWord", "Using bundled KWS runtime");
                return handle;
            }
        }
    }
    LOGW("WakeWord", "Bundled KWS runtime unavailable, using installed library");
#endif
    return dlopen(installed_path, RTLD_NOW | RTLD_LOCAL);
}
} // namespace openstation
