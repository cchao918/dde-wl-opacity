// SPDX-License-Identifier: MIT
// Executed by deepin-security-loader-exec as the dde-control-center target:
// the security loader drops LD_PRELOAD, so set it here and chain to the real
// binary with the same arguments (including the loader handshake fds).

#include <stdlib.h>
#include <unistd.h>

#ifndef DDE_WL_OPACITY_LIB
#define DDE_WL_OPACITY_LIB "/usr/local/lib/dde-wl-opacity/libdde-wl-opacity.so"
#endif

#define REAL_BINARY "/usr/libexec/deepin/dde-control-center"

int main(int argc, char **argv)
{
    (void)argc;
    setenv("LD_PRELOAD", DDE_WL_OPACITY_LIB, 1);
    argv[0] = REAL_BINARY;
    execv(REAL_BINARY, argv);
    return 1;
}
