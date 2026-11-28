#include "pitch.hpp"

#include <cmath>

namespace tz {
namespace {

// YIN difference function over the integration window `w`:
// d(tau) = sum_{j=0}^{w-1} (x[j] - x[j+tau])^2. The DC component cancels
// exactly, so an offset signal diffs the same as its centred version.
// Requires w + tau <= count so every access stays in bounds.
double difference(const int16_t* x, size_t w, size_t tau) {
    double sum = 0.0;
    for (size_t j = 0; j < w; ++j) {
        const double delta =
            static_cast<double>(x[j]) - static_cast<double>(x[j + tau]);
        sum += delta * delta;
    }
    return sum;
}

// Sum pieces of the interpolated difference function over one lag bracket:
// for a fractional lag inside [t, t+1] the shifted sample is
// (1-a) x[j+t] + a x[j+t+1], making the difference sum an exact quadratic
// in a: see - 2a sef + a^2 sff. Its vertex gives the offset directly.
// Reads reach x[w + t], so t must satisfy w + t < count.
struct BracketFit {
    double see;  // sum of (x[j] - x[j+t])^2
    double sef;  // sum of (x[j] - x[j+t]) * (x[j+t+1] - x[j+t])
    double sff;  // sum of (x[j+t+1] - x[j+t])^2
};

BracketFit bracket_fit(const int16_t* x, size_t w, size_t t) {
    BracketFit fit{0.0, 0.0, 0.0};
    for (size_t j = 0; j < w; ++j) {
        const double e = static_cast<double>(x[j]) - static_cast<double>(x[j + t]);
        const double f = static_cast<double>(x[j + t + 1]) - static_cast<double>(x[j + t]);
        fit.see += e * e;
        fit.sef += e * f;
        fit.sff += f * f;
    }
    return fit;
}

// Best fractional lag whose difference sum is minimal, searching the three
// one-lag brackets around the valley floor. Each bracket's quadratic vertex
// is clamped into the bracket, and the bracket keeping the sum smallest wins,
// so the result is the minimiser of the piecewise-quadratic difference over
// [tau_star - 1, tau_star + 2]. Falls back to tau_star when the brackets are
// flat (identical consecutive samples). Brackets above `tau_hi`, the largest
// lag that keeps bracket_fit's reads inside the frame, are skipped, which
// only bites on frames short enough to clamp tau_max to the window.
double refine_period(const int16_t* x, size_t w, size_t tau_star, size_t tau_hi) {
    double best_period = static_cast<double>(tau_star);
    double best_sum = 0.0;
    bool have_best = false;
    for (size_t base = tau_star - 1; base <= tau_star + 1 && base <= tau_hi; ++base) {
        const BracketFit fit = bracket_fit(x, w, base);
        if (fit.sff <= 0.0) {
            continue;
        }
        double a = fit.sef / fit.sff;
        if (a < 0.0) a = 0.0;
        if (a > 1.0) a = 1.0;
        const double sum = fit.see - 2.0 * a * fit.sef + a * a * fit.sff;
        if (!have_best || sum < best_sum) {
            best_sum = sum;
            best_period = static_cast<double>(base) + a;
            have_best = true;
        }
    }
    return best_period;
}

}  // namespace

PitchResult detect_pitch(const int16_t* samples, size_t count, int sample_rate,
                         double probability_threshold) {
    if (samples == nullptr || count < 32 || sample_rate <= 0) {
        return PitchResult{};
    }

    const double rate = static_cast<double>(sample_rate);
    // Integration window: the first half of the frame, leaving room for lags
    // up to the same length. Longer lags than w-1 would double-count data.
    const size_t w = count / 2;

    // Per-frame RMS after removing the frame's DC component, so offsets from
    // the capture path do not inflate the level the state machine gates on.
    double mean = 0.0;
    for (size_t i = 0; i < count; ++i) {
        mean += static_cast<double>(samples[i]);
    }
    mean /= static_cast<double>(count);
    double squared = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double centred = static_cast<double>(samples[i]) - mean;
        squared += centred * centred;
    }
    const double rms = std::sqrt(squared / static_cast<double>(count));
    if (rms <= 0.0) {
        // Silence or a pure DC level: nothing periodic to track.
        return PitchResult{0.0, 0.0, 0.0};
    }

    size_t tau_min = static_cast<size_t>(
        std::llround(rate / kMaxFundamentalHz));
    if (tau_min < 2) {
        tau_min = 2;
    }
    size_t tau_max = static_cast<size_t>(std::llround(rate / kMinFundamentalHz));
    if (tau_max > w - 1) {
        tau_max = w - 1;
    }
    if (tau_min + 2 > tau_max) {
        // Too short a frame to hold a period and its valley.
        return PitchResult{0.0, 0.0, rms};
    }

    // Pass 1 over the cumulative-mean-normalised difference function:
    // cm(tau) = d(tau) * n / sum(d(tau_min..tau)), n lags so far. Take the
    // first lag under the absolute threshold, then follow that valley down to
    // its floor; a later valley is ignored even if it dips lower. Only the
    // floor's cm value is kept, so no per-lag buffer is needed.
    bool found = false;
    bool valley_open = false;
    size_t tau_star = 0;
    double cm_star = 0.0;  // cm at the valley floor
    double running = 0.0;
    size_t n = 0;

    for (size_t tau = tau_min; tau <= tau_max; ++tau) {
        const double d = difference(samples, w, tau);
        running += d;
        ++n;
        // While the running sum is exactly zero (a constant frame) no lag can
        // be judged; report it as unattractive rather than perfect.
        const double cm = running > 0.0 ? d * static_cast<double>(n) / running : 1.0;
        if (!found) {
            if (cm < kYinAbsoluteThreshold) {
                found = true;
                valley_open = true;
                tau_star = tau;
                cm_star = cm;
            }
        } else if (valley_open) {
            if (cm < cm_star) {
                tau_star = tau;
                cm_star = cm;
            } else {
                // First rise closes the valley.
                valley_open = false;
            }
        }
    }

    if (!found) {
        // Nothing periodic enough for the absolute threshold: reject with the
        // probability floor so callers gating on the default threshold see a
        // clear "no reading".
        return PitchResult{0.0, 0.0, rms};
    }

    // Sub-sample refinement of the lag: minimise the difference sum over the
    // three one-lag brackets around the valley floor. Unlike a parabolic fit
    // of the normalised curve, this makes no assumption about the dip's
    // shape, which keeps the period unbiased even at the shortest periods.
    // bracket_fit reads reach x[w + t], so the largest usable bracket base is
    // count - w - 1; on frames short enough to clamp tau_max to the window
    // this skips the bracket one lag past the top of the search.
    const double period = refine_period(samples, w, tau_star, count - w - 1);

    double probability = 1.0 - cm_star;
    if (probability > 1.0) probability = 1.0;
    if (probability < 0.0) probability = 0.0;

    if (probability < probability_threshold) {
        // Rejected by the caller's gate: frequency is only meaningful at or
        // above it, so zero the reading and let the probability speak.
        return PitchResult{0.0, probability, rms};
    }
    return PitchResult{rate / period, probability, rms};
}

size_t analysis_window(int sample_rate, double band_low_hz) {
    // 48 kHz reference sizes per band (band_low_hz < 65 falls into the
    // largest tier; only the band edges select the tier).
    double base = 2048.0;
    if (band_low_hz < 130.0) {
        base = 8192.0;
    } else if (band_low_hz < 260.0) {
        base = 4096.0;
    }
    const double rate = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
    size_t window = static_cast<size_t>(std::llround(base * rate / 48000.0));
    if (window < kMinAnalysisWindow) {
        window = kMinAnalysisWindow;
    }
    return window;
}

}  // namespace tz
