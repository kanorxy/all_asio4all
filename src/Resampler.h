// Resampler.h - band-limited resampler for the new_ASIO engine.
//
// Why this exists in this shape: the previous version used 4-point cubic
// Hermite interpolation and evaluated it on a 1-sample history window. That is
// not just "slightly worse than linear" - it is aliasing on every sample. A
// 1 kHz tone came out with THD+N of 0.0 dB, meaning as much noise energy as
// signal. On guitar it sounds like a wall of hiss over everything.
//
// The fix is a windowed-sinc polyphase filter with a proper cutoff:
//
//   * cutoff at the lower of the two Nyquist frequencies (0.5 * min(src,dst)),
//     so nothing above the destination Nyquist folds back as aliasing;
//   * a Kaiser-windowed sinc kernel, 32 taps per phase, which is enough for
//     better than -90 dB stopband on a 44.1 <-> 48 conversion;
//   * the kernel is built once in configure() and never touched again, so the
//     realtime path only does multiply-accumulate.
//
// When the rates match, passthrough() is true and the caller skips all of this.
#pragma once

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace new_asio {

class Resampler {
public:
    void configure(double srcRate, double dstRate, int channels) {
        srcRate_ = srcRate;
        dstRate_ = dstRate;
        channels_ = channels > 0 ? channels : 1;
        step_ = srcRate / dstRate;
        pos_ = 0.0;
        primed_ = false;

        // History: taps on each side of the interpolation point, per channel.
        hist_.assign(static_cast<size_t>(channels_) * kTaps, 0.0f);
        histPos_ = 0;

        buildKernel();
    }

    bool passthrough() const { return std::fabs(step_ - 1.0) < 1e-9; }

    int process(const float* in, int inFrames, float* out, int outCapacity) {
        if (inFrames <= 0 || outCapacity <= 0) return 0;

        if (passthrough()) {
            const int n = inFrames < outCapacity ? inFrames : outCapacity;
            std::memcpy(out, in, sizeof(float) * static_cast<size_t>(n) * channels_);
            return n;
        }

        int written = 0;

        for (int i = 0; i < inFrames; ++i) {
            pushFrame(in + static_cast<size_t>(i) * channels_);

            if (!primed_) {
                // Prime the history with the first real sample so the filter
                // does not start from a step of silence.
                for (int k = 0; k < kTaps; ++k) {
                    for (int c = 0; c < channels_; ++c) {
                        hist_[static_cast<size_t>(c) * kTaps + k] =
                            in[static_cast<size_t>(i) * channels_ + c];
                    }
                }
                primed_ = true;
            }

            while (pos_ < 1.0 && written < outCapacity) {
                for (int c = 0; c < channels_; ++c) {
                    out[static_cast<size_t>(written) * channels_ + c] =
                        interpolate(c, pos_);
                }
                ++written;
                pos_ += step_;
            }
            pos_ -= 1.0;
        }
        return written;
    }

    void reset() {
        std::fill(hist_.begin(), hist_.end(), 0.0f);
        histPos_ = 0;
        pos_ = 0.0;
        primed_ = false;
    }

private:
    static constexpr int kTaps = 32;      // taps per output sample
    static constexpr int kPhases = 512;   // kernel resolution

    // Kaiser-windowed sinc, cutoff at the lower Nyquist of the two rates.
    void buildKernel() {
        kernel_.assign(static_cast<size_t>(kPhases) * kTaps, 0.0f);

        // Normalised cutoff: 1.0 means the source Nyquist.
        const double nyqRatio = std::min(1.0, dstRate_ / srcRate_);
        const double fc = 0.5 * nyqRatio;   // in cycles per source sample

        const double beta = 8.0;            // Kaiser beta, ~ -90 dB stopband
        const double i0beta = besselI0(beta);

        for (int p = 0; p < kPhases; ++p) {
            const double frac = static_cast<double>(p) / kPhases;
            double sum = 0.0;

            for (int t = 0; t < kTaps; ++t) {
                // Distance from the interpolation point to this tap, in samples.
                const double x = static_cast<double>(t) - (kTaps / 2 - 1) - frac;

                const double sinc = (std::fabs(x) < 1e-12)
                                        ? 2.0 * fc
                                        : std::sin(2.0 * M_PI * fc * x) / (M_PI * x);

                // Kaiser window over the kernel support.
                const double r = x / (kTaps / 2.0);
                const double w = (std::fabs(r) >= 1.0)
                                     ? 0.0
                                     : besselI0(beta * std::sqrt(1.0 - r * r)) / i0beta;

                const double v = sinc * w;
                kernel_[static_cast<size_t>(p) * kTaps + t] = static_cast<float>(v);
                sum += v;
            }

            // Normalise each phase to unity DC gain, so no phase changes level.
            if (std::fabs(sum) > 1e-12) {
                const float g = static_cast<float>(1.0 / sum);
                for (int t = 0; t < kTaps; ++t) {
                    kernel_[static_cast<size_t>(p) * kTaps + t] *= g;
                }
            }
        }
    }

    static double besselI0(double x) {
        // Modified Bessel function of the first kind, order 0.
        double sum = 1.0, term = 1.0;
        const double q = x * x / 4.0;
        for (int k = 1; k < 32; ++k) {
            term *= q / (static_cast<double>(k) * k);
            sum += term;
            if (term < 1e-16 * sum) break;
        }
        return sum;
    }

    void pushFrame(const float* frame) {
        for (int c = 0; c < channels_; ++c) {
            hist_[static_cast<size_t>(c) * kTaps + histPos_] = frame[c];
        }
        histPos_ = (histPos_ + 1) % kTaps;
    }

    float interpolate(int c, double frac) const {
        const int phase = static_cast<int>(frac * kPhases);
        const int ph = phase < kPhases ? phase : kPhases - 1;
        const float* k = &kernel_[static_cast<size_t>(ph) * kTaps];
        const float* h = &hist_[static_cast<size_t>(c) * kTaps];

        // Walk the history backwards from the newest sample.
        double acc = 0.0;
        int idx = histPos_ - 1;
        if (idx < 0) idx += kTaps;
        for (int t = kTaps - 1; t >= 0; --t) {
            acc += static_cast<double>(h[idx]) * k[t];
            if (--idx < 0) idx += kTaps;
        }
        return static_cast<float>(acc);
    }

    double srcRate_ = 48000.0;
    double dstRate_ = 48000.0;
    double step_ = 1.0;
    double pos_ = 0.0;
    int channels_ = 2;
    bool primed_ = false;
    int histPos_ = 0;

    std::vector<float> hist_;
    std::vector<float> kernel_;
};

} // namespace new_asio
