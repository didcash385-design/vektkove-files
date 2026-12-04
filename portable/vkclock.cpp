#include "vkclock.h"

#include <chrono>
#include <ctime>

int vk_clock_now(double *epoch_seconds, char *utc, size_t utc_size) {
    const auto now = std::chrono::system_clock::now();
    const auto whole_seconds = std::chrono::floor<std::chrono::seconds>(now);
    const std::time_t timestamp = std::chrono::system_clock::to_time_t(whole_seconds);
    std::tm calendar = {};
#ifdef _WIN32
    if (gmtime_s(&calendar, &timestamp) != 0) return 0;
#else
    if (!gmtime_r(&timestamp, &calendar)) return 0;
#endif
    if (!std::strftime(utc, utc_size, "%Y-%m-%dT%H:%M:%SZ", &calendar)) return 0;
    *epoch_seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
    return 1;
}
