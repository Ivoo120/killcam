// How much Killcam itself costs right now: every Killcam.exe process (recorder, window, blur) added up.
#pragma once
#include "common.h"

#include <memory>

struct Usage {
    double cpu = -1;       // percent of the whole processor
    double gpu = -1;       // percent of the busiest engine of the graphics card, as Task Manager shows it
    double encode = -1;    // percent of the video encoder chip (NVENC, AMF, Quick Sync)
    uint64_t ram = 0;      // bytes
    int processes = 0;
};

class UsageMeter {
public:
    UsageMeter();
    ~UsageMeter();
    Usage sample();  // call about once a second; the first answer has no processor or card figures yet

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
