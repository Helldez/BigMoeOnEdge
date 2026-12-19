// A real module load that never returns, on a machine with no GPU. Closing the
// streams first catches a parent that mistakes EOF for the end of the process.
#include <chrono>
#include <cstdio>
#include <thread>

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

struct ggml_backend_reg;
extern "C" TEST_EXPORT ggml_backend_reg * ggml_backend_init() {
    std::fclose(stdout);
    std::fclose(stderr);
    for (;;)
        std::this_thread::sleep_for(std::chrono::hours(1));
}
