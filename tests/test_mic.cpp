// Microphone conditioning: gain, limiter, anti-aliased decimation, block continuity.
#include "audio/mic_conditioner.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

using namespace carplay;

namespace {

std::vector<int16_t> tone(double hz, double amp, size_t n) {
    std::vector<int16_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<int16_t>(std::lround(amp * std::sin(2 * std::acos(-1.0) * hz * i / 48000)));
    return v;
}

std::vector<int16_t> run(int decim, double db, const std::vector<int16_t>& in, size_t block) {
    MicConditioner mic(decim, db);
    std::vector<int16_t> out;
    for (size_t at = 0; at + block <= in.size(); at += block) {
        const auto& part = mic.process(in.data() + at, block);
        CHECK(part.size() == block / static_cast<size_t>(decim));
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

double rms(const std::vector<int16_t>& v) { // skips the filter's start-up
    double sum = 0;
    size_t n = 0;
    for (size_t i = 200; i < v.size(); ++i, ++n) sum += static_cast<double>(v[i]) * v[i];
    return std::sqrt(sum / static_cast<double>(n));
}

} // namespace

int main() {
    const auto quiet = tone(1000, 1000, 9600);
    CHECK(run(1, 0, quiet, 960) == quiet); // older firmware at 48 kHz: untouched
    CHECK(run(1, 0, {32767, -32768}, 2) == (std::vector<int16_t>{32767, -32768}));

    for (int decim : {1, 2, 3, 6}) {
        const double ratio = rms(run(decim, 18, quiet, 960)) / rms(quiet);
        CHECK(std::fabs(20 * std::log10(ratio) - 18) < 0.3); // speech band gets the full gain
        CHECK(run(decim, 18, quiet, 960) == run(decim, 18, quiet, 1920)); // no seams between blocks
    }
    // A tone above the new Nyquist frequency must not fold back into the speech band.
    CHECK(rms(run(2, 0, tone(17000, 10000, 9600), 960)) < 10000 * 0.707 * 0.01);
    CHECK(rms(run(3, 0, tone(11000, 10000, 9600), 960)) < 10000 * 0.707 * 0.01);

    // Loud input bends towards full scale: no wrap-around, still increasing.
    int last = 0;
    for (int s = 0; s <= 32767; s += 97) {
        const int out = run(1, 18, {static_cast<int16_t>(s)}, 1)[0];
        CHECK(out >= last);
        CHECK(run(1, 18, {static_cast<int16_t>(-s)}, 1)[0] <= 0);
        last = out;
    }
    CHECK(last > 32000);
    std::printf("ALL MIC UNIT TESTS PASSED!\n");
    return 0;
}
