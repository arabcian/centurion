#pragma once

namespace health {
// One job at a time. A newer request invalidates the running result, even
// when the user navigates A -> B -> A or clears a log on the same date.
class Refresh {
public:
    enum class Result { Publish, Restart, Discard };

    bool request(bool wanted = true) {
        wanted_ = wanted;
        if (running_) {
            obsolete_ = true;
            return false;
        }
        running_ = wanted;
        return running_;
    }

    Result finish() {
        running_ = false;
        const bool obsolete = obsolete_;
        obsolete_ = false;
        if (!wanted_) return Result::Discard;
        return obsolete ? Result::Restart : Result::Publish;
    }

    bool pending() const { return running_ && wanted_; }

private:
    bool running_ = false;
    bool wanted_ = false;
    bool obsolete_ = false;
};
} // namespace health
