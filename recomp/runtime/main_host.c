/* Development host entry point (Windows). The iOS app calls xr_main from its own thread. */
#include "rt.h"
int xr_main(int argc, char **argv);
#ifdef _WIN32
__declspec(dllimport) unsigned __stdcall timeBeginPeriod(unsigned);
#endif
int main(int argc, char **argv)
{
#ifdef _WIN32
    timeBeginPeriod(1);   /* 1 ms sleep granularity for frame pacing */
#endif
    return xr_main(argc, argv);
}
