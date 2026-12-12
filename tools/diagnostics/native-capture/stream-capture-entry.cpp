#include <cstdlib>
#include <unistd.h>

int capture_main(int argc, char** argv);

// Use the installed service's Luna role for this test process.
__attribute__((constructor)) static void start_capture()
{
    if (char* ring = std::getenv("TVSTREAM_TEST_RING")) {
        char name[] = "tv-stream-capture";
        char rate[] = "30";
        char* args[] = {name, ring, rate, nullptr};
        _exit(capture_main(3, args));
    }
}
