#pragma once

#include "app/reverse_restore.h"

#include <condition_variable>
#include <mutex>
#include <thread>

namespace carplay {

// Runs ReverseRestore: asks the car twice a second while that has something to decide, else sleeps.
class ReverseWatch {
public:
    ~ReverseWatch() { stop(); }

    void start();
    void stop();
    void set_enabled(bool on);
    void window_visible(bool visible); // any thread, returns at once

private:
    void run();

    std::mutex mu_;
    std::condition_variable cv_;
    ReverseRestore logic_;
    bool enabled_ = true;
    bool stop_ = false;
    std::thread worker_;
};

} // namespace carplay
