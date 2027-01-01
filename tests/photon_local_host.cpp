// Standalone host for plugins/photon_universal/photon_local_server.h.
// Runs the local Photon server in the console so a real Photon client can be pointed at it.
#include "../plugins/photon_universal/photon_local_server.h"
static void Log(const char* s) { printf("%s\n", s); fflush(stdout); }
int main(int argc, char** argv)
{
    UcoPhotonLocal::g_Log = Log;
    UcoPhotonLocal::g_Verbose = argc > 1 && !strcmp(argv[1], "-v");
    UcoPhotonLocal::Server s;
    if (!s.Start()) return 1;
    printf("running -- Ctrl+C to stop\n"); fflush(stdout);
    for (;;) Sleep(1000);
}
