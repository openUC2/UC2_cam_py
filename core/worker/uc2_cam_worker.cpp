// uc2_cam_worker - camera process of uc2_cam_py for the cameras that need no
// SDK: Simulated and V4L2 (USB webcams).
//
// Started by RemoteCamera (one process per camera) with its end of a
// SOCK_SEQPACKET socket pair on file descriptor 3. Not meant to be run by hand;
// everything it does is described in CamWorker.h. `uc2_cam_worker --version`
// prints the version it was built as.

#include "CamWorker.h"

int main(int argc, char** argv)
{
    return hik::cameraWorkerMain(argc, argv);
}
