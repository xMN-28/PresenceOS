#pragma once

#include "engine/local.hpp"
#include <memory>

namespace presence {
bool restoreAudioJournal();
class AudioLease {
public:
    AudioLease();
    ~AudioLease();
    bool acquire();
    bool refresh();
    void release();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
