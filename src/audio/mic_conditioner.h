#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace carplay {

// Prepares 48 kHz mono microphone samples for the phone: anti-aliased decimation, then a fixed
// gain with a soft limiter. Keeps filter state, so feed consecutive blocks of one capture.
class MicConditioner {
public:
    MicConditioner(int decimation, double gain_db)
        : decim_(decimation < 1 ? 1 : decimation), gain_(std::pow(10.0, gain_db / 20.0)) {
        if (decim_ == 1) return;
        // Windowed-sinc low-pass just below the output Nyquist frequency.
        const double pi = std::acos(-1.0);
        const double cutoff = 0.42 / decim_; // cycles per input sample
        const int taps = 24 * decim_ + 1;
        double sum = 0;
        for (int i = 0; i < taps; ++i) {
            const double t = i - (taps - 1) / 2.0;
            const double sinc = t == 0 ? 2 * cutoff : std::sin(2 * pi * cutoff * t) / (pi * t);
            const double window = 0.54 - 0.46 * std::cos(2 * pi * i / (taps - 1));
            taps_.push_back(sinc * window);
            sum += taps_.back();
        }
        for (double& t : taps_) t /= sum;
        history_.assign(taps_.size() - 1, 0);
    }

    // `n` must be a multiple of the decimation factor. The result is valid until the next call.
    const std::vector<int16_t>& process(const int16_t* in, size_t n) {
        out_.clear();
        if (decim_ == 1) {
            for (size_t i = 0; i < n; ++i) out_.push_back(amplify(in[i]));
            return out_;
        }
        history_.insert(history_.end(), in, in + n);
        const size_t step = static_cast<size_t>(decim_);
        for (size_t at = 0; at + step <= n; at += step) {
            double acc = 0;
            for (size_t i = 0; i < taps_.size(); ++i) acc += taps_[i] * history_[at + i];
            out_.push_back(amplify(acc));
        }
        history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(n));
        return out_;
    }

private:
    int16_t amplify(double sample) const {
        constexpr double kKnee = 0.7; // linear up to here, then bends smoothly towards full scale
        const double x = sample / 32768.0 * gain_;
        const double mag = std::fabs(x);
        const double y = gain_ <= 1.0 || mag <= kKnee
            ? mag : kKnee + (1 - kKnee) * std::tanh((mag - kKnee) / (1 - kKnee));
        const double v = std::copysign(y, x) * 32768.0;
        return static_cast<int16_t>(std::lround(v > 32767 ? 32767 : v < -32768 ? -32768 : v));
    }

    int decim_;
    double gain_;
    std::vector<double> taps_;
    std::vector<int16_t> history_;
    std::vector<int16_t> out_;
};

} // namespace carplay
