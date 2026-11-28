// Accuracy harness and gates for TunerZero: sweeps clean synthetic tones and
// reject material through the YIN detector, prints per-band tables and exits
// 0 only when every accuracy gate from the plan holds. Desktop-only: not
// part of the shipped app.
//
// Timing model: no wall clock. Each case renders a stream of window +
// kMaxHops * kHop samples and the detector runs on sliding frames of the
// banded analysis window, advancing kHop samples per step. A reading that
// arrives with the frame covering samples [start, start + window) is stamped
// at elapsed = 1000 * (start + window) / rate ms from the stream's first
// sample: the frame can only be analysed once its last sample arrives. With
// kHop = 256 at 48 kHz that is a 5.33 ms hop, so reported times are floored
// by the window itself (170.7 / 85.3 / 42.7 ms per band) and quantised to
// the hop. That frame-level stamp is NOT what the app can show: the app
// feeds back-to-back non-overlapping windows through tz::Tuner::update and
// shows nothing valid until kStableFrames = 2 consecutive agreeing windows,
// so every band's app-visible time carries one extra full window (the
// app-ms column and the spec comparison below measure that honestly).
// Everything else is LCG noise with fixed per-case seeds, so runs are
// byte-for-byte reproducible.
#include "notes.hpp"
#include "pitch.hpp"
#include "test_signal.hpp"
#include "tuner.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int kRate = 48000;
constexpr double kA4 = tz::kDefaultA4Hz;

// Sweep range: the semitones whose base pitch falls in 65-1200 Hz
// (MIDI 36 = 65.4 Hz ... MIDI 94 = 1174.7 Hz).
constexpr int kSweepLowMidi = 36;
constexpr int kSweepHighMidi = 94;

constexpr double kOffsets[] = {-45.0, -25.0, -10.0, -3.0, 3.0, 10.0, 25.0, 45.0};
constexpr int kOffsetCount = 8;

constexpr size_t kHop = 256;    // 5.33 ms per hop at 48 kHz
constexpr size_t kMaxHops = 8;  // scanned frames beyond the first full window

constexpr double kCentGate = 1.0;         // accuracy gate: +/-1 cent
constexpr double kStackLimitCents = 50.0;  // Task 4 octave-error limit
constexpr double kAccuracyFloor = 95.0;    // percent of valid readings in gate

// Spec timing goal for the first stable reading, reported against the
// app-visible (two-window) measurement, not the frame-level one.
constexpr double kTimingGoalMs = 250.0;

constexpr size_t kBandCount = 3;
const char* kBandNames[kBandCount] = {"Low 65-130", "Mid 130-260", "High 260-1200"};

enum SetIndex { kSweep = 0, kHarmonic, kWeak, kSilence, kNoise, kClipped, kSetCount };
const char* kSetNames[kSetCount] = {"clean", "harmonic", "weak", "silence", "noise", "clipped"};

// Failure-note lists, one per gate so a G1 note can never print under G2
// (both gates read the sweep set). Indices align with the report_gate calls
// below: 0 = G1 sweep accuracy, 1 = G2 boundary, 2..6 = G3..G7.
enum GateIndex {
    kGateAccuracy = 0, kGateBoundary, kGateHarmonic, kGateWeak,
    kGateSilence, kGateNoise, kGateClipped, kGateCount
};

struct Row {
    int cases = 0;    // cases run in this band x set
    int valid = 0;    // cases that returned a valid reading (probability >= gate)
    int passed = 0;   // cases satisfying this set's gate
    int rejected = 0; // cases with no valid reading at all
    double worst = 0.0;  // worst |cents| among valid readings
    double stable_sum = 0.0;  // summed time-to-first-stable, ms (frame level)
    int stable_n = 0;         // cases with a first-stable reading
    double app_sum = 0.0;     // summed app-visible first-stable, ms
    int app_n = 0;            // cases with an app-visible first-stable reading
};

struct CaseRun {
    int frames = 0;
    int valid_frames = 0;
    bool first_valid = false;
    double first_valid_hz = 0.0;
    double worst_cents = 0.0;  // worst |cents| over valid frames vs the truth
    double stable_ms = -1.0;   // first frame within +/-1 cent of the truth
};

int band_of(double hz) { return hz < 130.0 ? 0 : (hz < 260.0 ? 1 : 2); }

double cents_from(double measured, double target) {
    return 1200.0 * std::log2(measured / target);
}

// Collects all output so it can be written to stdout and, with --out, a file.
std::string g_out;

void emit(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    g_out += buf;
    g_out += '\n';
}

// Sliding-frame scan of one rendered stream. `truth_hz` is the sounded
// frequency; readings are matched against it for worst-case deviation and the
// first-stable stamp. With `stop_on_stable` the scan stops as soon as a frame
// reads within +/-1 cent (the clean-sweep case); reject material scans every
// frame.
CaseRun scan_stream(const std::vector<int16_t>& stream, size_t window,
                    double truth_hz, bool stop_on_stable) {
    CaseRun run;
    for (size_t h = 0; h <= kMaxHops; ++h) {
        const size_t start = h * kHop;
        if (start + window > stream.size()) {
            break;
        }
        ++run.frames;
        const tz::PitchResult r =
            tz::detect_pitch(stream.data() + start, window, kRate);
        if (r.probability < tz::kDefaultProbabilityThreshold ||
            r.frequency_hz <= 0.0) {
            continue;
        }
        ++run.valid_frames;
        if (!run.first_valid) {
            run.first_valid = true;
            run.first_valid_hz = r.frequency_hz;
        }
        if (truth_hz > 0.0) {
            const double dev = std::fabs(cents_from(r.frequency_hz, truth_hz));
            if (dev > run.worst_cents) {
                run.worst_cents = dev;
            }
            if (run.stable_ms < 0.0 && dev <= kCentGate) {
                run.stable_ms =
                    1000.0 * static_cast<double>(start + window) /
                    static_cast<double>(kRate);
                if (stop_on_stable) {
                    break;
                }
            }
        }
    }
    return run;
}

void record_stable(Row& row, const CaseRun& run) {
    if (run.stable_ms >= 0.0) {
        row.stable_sum += run.stable_ms;
        ++row.stable_n;
    }
}

// The app-visible timing pass: the same material fed through a real
// tz::Tuner::update sequence exactly the way the app feeds it — back-to-back
// non-overlapping windows of the band's analysis window (see App::tick) —
// with the stability filter requiring kStableFrames = 2 consecutive agreeing
// frames before any reading is valid. Returns the elapsed ms from the
// stream's first sample to the first valid reading, or -1 when no valid
// reading lands in the rendered stream. This is what the screen can show;
// it is one full window later than the frame-level stamp above.
double app_first_stable_ms(const std::vector<int16_t>& stream, size_t window) {
    tz::Tuner tuner;  // default chromatic state, A4 440.0
    const size_t windows = stream.size() / window;
    for (size_t w = 0; w < windows; ++w) {
        const tz::Reading reading =
            tuner.update(stream.data() + w * window, window, kRate);
        if (reading.status == tz::Status::valid) {
            // The window's frame can only be analysed once its last sample
            // has arrived, so the valid reading is stamped at its end.
            return 1000.0 * static_cast<double>((w + 1) * window) /
                   static_cast<double>(kRate);
        }
    }
    return -1.0;
}

size_t stream_length(size_t window) { return window + kMaxHops * kHop; }

// Failure details, so a failing gate can say which cases broke it. One list
// per gate (see GateIndex): a G1 note must never surface under G2.
std::vector<std::string> g_gate_notes[kGateCount];

void note_failure(int gate, const std::string& text) {
    if (g_gate_notes[gate].size() < 8) {
        g_gate_notes[gate].push_back(text);
    }
}

Row g_rows[kBandCount][kSetCount];

// ---- Set runners -----------------------------------------------------------

// Gate state collected while a set runs, in the order gates are printed.
int g_boundary_cases = 0;
int g_boundary_ok = 0;
int g_stack_cases[kSetCount] = {};   // per set, indexed by kHarmonic/kWeak
int g_stack_passed[kSetCount] = {};

bool run_set(int set, const std::string& only) {
    return only.empty() || only == kSetNames[set];
}

void run_sweep() {
    for (int midi = kSweepLowMidi; midi <= kSweepHighMidi; ++midi) {
        const double base = tz::midi_to_hz(midi, kA4);
        const int band = band_of(base);
        const size_t window = tz::analysis_window(kRate, base);
        Row& row = g_rows[band][kSweep];
        for (int o = 0; o < kOffsetCount; ++o) {
            const double offset = kOffsets[o];
            const double target = base * std::pow(2.0, offset / 1200.0);
            // The stream covers both passes: the frame-level scan reads the
            // first window + kMaxHops hops, and the app-visible pass needs
            // enough back-to-back windows for kStableFrames agreeing frames.
            const size_t app_windows = static_cast<size_t>(tz::kStableFrames) + 1;
            const size_t length = std::max(stream_length(window),
                                           app_windows * window);
            const auto stream = tz_test::make_sine(target, length, kRate);
            const CaseRun run = scan_stream(stream, window, target, true);
            ++row.cases;
            if (!run.first_valid) {
                ++row.rejected;
                if (std::fabs(offset) == 45.0) {
                    ++g_boundary_cases;
                    note_failure(kGateAccuracy, "rejected boundary case");
                }
                continue;
            }
            ++row.valid;
            const double dev = std::fabs(cents_from(run.first_valid_hz, target));
            if (dev > row.worst) {
                row.worst = dev;
            }
            if (dev <= kCentGate) {
                ++row.passed;
            } else {
                note_failure(kGateAccuracy, std::string(tz::note_name(midi)) +
                             std::string(" ") + std::to_string(static_cast<int>(offset)) +
                             "c: " + std::to_string(dev) + "c off");
            }
            if (std::fabs(offset) == 45.0) {
                ++g_boundary_cases;
                if (tz::nearest_midi(run.first_valid_hz, kA4) == midi) {
                    ++g_boundary_ok;
                } else {
                    note_failure(kGateBoundary, std::string(tz::note_name(midi)) + " boundary semitone wrong");
                }
            }
            record_stable(row, run);
            const double app_ms = app_first_stable_ms(stream, window);
            if (app_ms >= 0.0) {
                row.app_sum += app_ms;
                ++row.app_n;
            }
        }
    }
}

// Harmonic-stack and weak-fundamental sets: the gate is the Task 4 documented
// limit - every valid frame on the case stays within 50 cents of the sounded
// fundamental (a half-period "octave" reading cannot).
void run_stack_set(int set, std::initializer_list<double> weights) {
    static const int kNotes[kBandCount][9] = {
        {36, 41, 45, 47},
        {48, 52, 55, 59},
        {60, 64, 67, 71, 74, 77, 82, 88, 94},
    };
    static const double kSecondOffsets[] = {0.0, 10.0};
    // This runner serves two gates (G3 harmonic, G4 weak); each keeps its own
    // failure-note list.
    const int gate = set == kHarmonic ? static_cast<int>(kGateHarmonic)
                                      : static_cast<int>(kGateWeak);
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        Row& row = g_rows[band][set];
        for (int n = 0; n < 9 && kNotes[band][n] > 0; ++n) {
            const int midi = kNotes[band][n];
            const double base = tz::midi_to_hz(midi, kA4);
            const size_t window = tz::analysis_window(kRate, base);
            const size_t length = stream_length(window);
            for (const double extra : kSecondOffsets) {
                const double target = base * std::pow(2.0, extra / 1200.0);
                std::vector<int16_t> stream = tz_test::make_harmonic(
                    target, weights, length, kRate);
                const CaseRun run = scan_stream(stream, window, target, false);
                ++row.cases;
                ++g_stack_cases[set];
                if (run.first_valid && run.worst_cents > kStackLimitCents) {
                    note_failure(gate, std::string(tz::note_name(midi)) + " stack: " +
                                 std::to_string(run.worst_cents) + "c off");
                } else {
                    ++row.passed;
                    ++g_stack_passed[set];
                }
                if (run.first_valid) {
                    ++row.valid;
                    if (run.worst_cents > row.worst) {
                        row.worst = run.worst_cents;
                    }
                } else {
                    ++row.rejected;
                }
                record_stable(row, run);
            }
        }
    }
}

// Reject sets: silence and white noise must produce no valid reading on any
// scanned frame, per band.
void run_reject_set(int set, bool silence) {
    static const int kNotes[kBandCount][3] = {
        {40, 47, -1},
        {52, 59, -1},
        {64, 88, -1},
    };
    const int gate = set == kSilence ? static_cast<int>(kGateSilence)
                                     : static_cast<int>(kGateNoise);
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        Row& row = g_rows[band][set];
        for (int n = 0; n < 3 && kNotes[band][n] > 0; ++n) {
            const int midi = kNotes[band][n];
            const double base = tz::midi_to_hz(midi, kA4);
            const size_t window = tz::analysis_window(kRate, base);
            const size_t length = stream_length(window);
            std::vector<int16_t> stream;
            if (silence) {
                stream.assign(length, 0);
            } else {
                // Fixed per-case seed: deterministic across runs.
                stream = tz_test::make_noise(length, 0x5eed1234u + static_cast<uint32_t>(midi));
            }
            const CaseRun run =
                scan_stream(stream, window, 0.0, false);
            ++row.cases;
            if (run.first_valid) {
                ++row.valid;
                note_failure(gate, std::string(tz::note_name(midi)) + " produced a reading");
            } else {
                ++row.rejected;
                ++row.passed;
            }
        }
    }
}

// Clipped set: a hard-clipped loud sine may read or be rejected, but it must
// never produce a confident reading away from the sounded fundamental.
void run_clipped() {
    static const int kNotes[kBandCount][3] = {
        {36, 45, -1},
        {50, 59, -1},
        {60, 84, -1},
    };
    static const double kClipOffsets[] = {0.0, 25.0};
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        Row& row = g_rows[band][kClipped];
        for (int n = 0; n < 3 && kNotes[band][n] > 0; ++n) {
            const int midi = kNotes[band][n];
            const double base = tz::midi_to_hz(midi, kA4);
            const size_t window = tz::analysis_window(kRate, base);
            const size_t length = stream_length(window);
            for (const double extra : kClipOffsets) {
                const double freq = base * std::pow(2.0, extra / 1200.0);
                auto stream = tz_test::make_sine(freq, length, kRate, 0.9);
                tz_test::clip(stream, 0.4 * tz_test::kFullScale);
                const CaseRun run = scan_stream(stream, window, freq, false);
                ++row.cases;
                if (run.first_valid) {
                    ++row.valid;
                    if (run.worst_cents > row.worst) {
                        row.worst = run.worst_cents;
                    }
                    if (run.worst_cents > kStackLimitCents) {
                        note_failure(kGateClipped, std::string(tz::note_name(midi)) + " clipped: " +
                                     std::to_string(run.worst_cents) + "c off");
                    } else {
                        ++row.passed;
                    }
                } else {
                    ++row.rejected;
                    ++row.passed;  // declining to answer is not a false in-tune
                }
                record_stable(row, run);
            }
        }
    }
}

// ---- Gate reporting --------------------------------------------------------

struct GateLine {
    bool ran;
    bool pass;
};

GateLine report_gate(const char* name, bool ran, bool pass, const std::string& detail,
                     int gate) {
    if (!ran) {
        emit("%-46s SKIP  (set not run)", name);
        return GateLine{false, true};
    }
    emit("%-46s %s  %s", name, pass ? "PASS" : "FAIL", detail.c_str());
    for (const std::string& note : g_gate_notes[gate]) {
        emit("    - %s", note.c_str());
    }
    return GateLine{true, pass};
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string only;
    std::string out_path;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (!arg.empty() && arg[0] != '-') {
            if (!only.empty()) {
                std::fprintf(stderr,
                             "tuner-accuracy: one case set at a time; "
                             "'%s' follows '%s'\n",
                             arg.c_str(), only.c_str());
                return 2;
            }
            only = arg;
        } else {
            std::fprintf(stderr,
                         "usage: tuner-accuracy [clean|harmonic|weak|silence|noise|clipped] "
                         "[--out <path>]\n");
            return 2;
        }
    }

    if (!only.empty()) {
        bool known = false;
        for (int s = 0; s < kSetCount; ++s) {
            known = known || only == kSetNames[s];
        }
        if (!known) {
            std::fprintf(stderr,
                         "tuner-accuracy: unknown case set '%s' (expected one of "
                         "clean, harmonic, weak, silence, noise, clipped)\n",
                         only.c_str());
            return 2;
        }
    }

    if (run_set(kSweep, only)) run_sweep();
    static const std::initializer_list<double> kHarmonicWeights = {1.0, 0.5, 2.0, 0.3};
    static const std::initializer_list<double> kWeakWeights = {0.1, 1.0, 1.0};
    if (run_set(kHarmonic, only)) {
        run_stack_set(kHarmonic, kHarmonicWeights);
    }
    if (run_set(kWeak, only)) {
        run_stack_set(kWeak, kWeakWeights);
    }
    if (run_set(kSilence, only)) run_reject_set(kSilence, true);
    if (run_set(kNoise, only)) run_reject_set(kNoise, false);
    if (run_set(kClipped, only)) run_clipped();

    emit("TunerZero accuracy harness (48 kHz desktop reference, hop %zu samples = %.2f ms)",
         kHop, 1000.0 * static_cast<double>(kHop) / kRate);
    emit("");
    emit("%-14s %-8s %6s %6s %6s %8s %9s %10s %9s",
         "band", "set", "cases", "valid", "passed", "worst-c", "rejected",
         "stable-ms", "app-ms");
    emit("worst-c is per set: worst |cents| among valid readings (sweep: first valid "
         "frame; stack/clipped: any valid frame).");
    emit("stable-ms is the frame-level time to the first detector frame within +/-1 "
         "cent (sliding hops).");
    emit("app-ms is the app-visible time: real tz::Tuner::update on back-to-back "
         "windows, valid only after %d agreeing frames.", tz::kStableFrames);
    emit("");
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        for (int set = 0; set < kSetCount; ++set) {
            const Row& row = g_rows[band][set];
            if (row.cases == 0) {
                continue;
            }
            char worst[16];
            if (row.valid > 0) {
                std::snprintf(worst, sizeof(worst), "%.2f", row.worst);
            } else {
                std::snprintf(worst, sizeof(worst), "-");
            }
            char stable[16];
            if (row.stable_n > 0) {
                std::snprintf(stable, sizeof(stable), "%.1f",
                              row.stable_sum / row.stable_n);
            } else {
                std::snprintf(stable, sizeof(stable), "-");
            }
            char app[16];
            if (row.app_n > 0) {
                std::snprintf(app, sizeof(app), "%.1f", row.app_sum / row.app_n);
            } else {
                std::snprintf(app, sizeof(app), "-");
            }
            emit("%-14s %-8s %6d %6d %6d %8s %9d %10s %9s",
                 kBandNames[band], kSetNames[set], row.cases, row.valid, row.passed,
                 worst, row.rejected, stable, app);
        }
    }
    emit("");

    // Spec comparison: the goal is stated against what the app can show, so
    // the app-visible column is the one it is judged on. The frame-level
    // column was the old headline and it underreports by exactly one window.
    emit("Spec comparison - time to first stable reading (goal %.0f ms):",
         kTimingGoalMs);
    bool band_exceeds[kBandCount] = {false, false, false};
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        const Row& row = g_rows[band][kSweep];
        const char* verdict = "no sweep cases";
        double frame_ms = 0.0;
        double app_ms = 0.0;
        if (row.app_n > 0) {
            frame_ms = row.stable_n > 0 ? row.stable_sum / row.stable_n : 0.0;
            app_ms = row.app_sum / row.app_n;
            band_exceeds[band] = app_ms > kTimingGoalMs;
            verdict = band_exceeds[band] ? "EXCEEDS goal" : "within goal";
        }
        emit("  %-14s frame-level %7.1f ms | app-visible %7.1f ms | %s",
             kBandNames[band], frame_ms, app_ms, verdict);
    }
    if (band_exceeds[0]) {
        const size_t low_window = tz::analysis_window(kRate, 65.0);
        emit("  Trade-off: the low band's %zu-sample analysis window is %.1f ms at "
             "%d Hz, and the",
             low_window, 1000.0 * static_cast<double>(low_window) / kRate, kRate);
        emit("  stability filter needs two consecutive agreeing windows before it "
             "shows anything,");
        emit("  so no low-band reading can be valid before roughly twice that; the "
             "spec accepts the");
        emit("  extra window as the cost of the +/-1 cent accuracy and octave-error "
             "immunity gates.");
    }
    emit("");

    int sweep_valid = 0;
    int sweep_passed = 0;
    double band_rates[kBandCount] = {0.0, 0.0, 0.0};
    char gate_detail[512];
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        sweep_valid += g_rows[band][kSweep].valid;
        sweep_passed += g_rows[band][kSweep].passed;
        band_rates[band] = g_rows[band][kSweep].valid > 0
            ? 100.0 * g_rows[band][kSweep].passed / g_rows[band][kSweep].valid : 0.0;
    }
    const double accuracy_rate =
        sweep_valid > 0 ? 100.0 * sweep_passed / sweep_valid : 0.0;
    const bool ran_sweep = sweep_valid + g_rows[0][kSweep].rejected +
                           g_rows[1][kSweep].rejected + g_rows[2][kSweep].rejected > 0;
    std::snprintf(gate_detail, sizeof(gate_detail),
                  "%.1f%% of %d valid readings within +/-1 cent "
                  "(low %.1f%% mid %.1f%% high %.1f%%)",
                  accuracy_rate, sweep_valid,
                  band_rates[0], band_rates[1], band_rates[2]);
    std::vector<GateLine> gates;
    gates.push_back(report_gate(
        "G1 clean sweep >=95% within +/-1c", ran_sweep,
        ran_sweep && accuracy_rate >= kAccuracyFloor, gate_detail, kGateAccuracy));

    const bool boundary_pass = ran_sweep && g_boundary_cases > 0 &&
                               g_boundary_ok == g_boundary_cases;
    std::snprintf(gate_detail, sizeof(gate_detail),
                  "%d/%d boundary (+/-45c) cases read the correct semitone",
                  g_boundary_ok, g_boundary_cases);
    gates.push_back(report_gate("G2 boundary semitone at +/-45c", ran_sweep,
                                boundary_pass, gate_detail, kGateBoundary));

    for (int g = 0; g < 2; ++g) {
        const int set = g == 0 ? kHarmonic : kWeak;
        bool ran = false;
        for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
            ran = ran || g_rows[band][set].cases > 0;
        }
        std::snprintf(gate_detail, sizeof(gate_detail),
                      "%d/%d cases with no valid frame beyond %.0f cents",
                      g_stack_passed[set], g_stack_cases[set], kStackLimitCents);
        gates.push_back(report_gate(g == 0
            ? "G3 harmonic stack no octave error"
            : "G4 weak fundamental no octave error",
            ran, ran && g_stack_passed[set] == g_stack_cases[set], gate_detail,
            g == 0 ? kGateHarmonic : kGateWeak));
    }

    const int silence_idx = kSilence;
    const char* kRejectNames[2] = {"G5 silence: no valid reading",
                                   "G6 noise: no valid reading"};
    for (int g = 0; g < 2; ++g) {
        const int set = g == 0 ? silence_idx : kNoise;
        bool ran = false;
        int cases = 0;
        int passed = 0;
        for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
            ran = ran || g_rows[band][set].cases > 0;
            cases += g_rows[band][set].cases;
            passed += g_rows[band][set].passed;
        }
        std::snprintf(gate_detail, sizeof(gate_detail),
                      "%d/%d streams produced no valid frame", passed, cases);
        gates.push_back(report_gate(kRejectNames[g], ran, ran && passed == cases,
                                    gate_detail,
                                    g == 0 ? kGateSilence : kGateNoise));
    }

    int clip_cases = 0;
    int clip_passed = 0;
    bool ran_clip = false;
    for (int band = 0; band < static_cast<int>(kBandCount); ++band) {
        ran_clip = ran_clip || g_rows[band][kClipped].cases > 0;
        clip_cases += g_rows[band][kClipped].cases;
        clip_passed += g_rows[band][kClipped].passed;
    }
    std::snprintf(gate_detail, sizeof(gate_detail),
                  "%d/%d clipped cases with no confident off-pitch frame",
                  clip_passed, clip_cases);
    gates.push_back(report_gate("G7 clipped: no false in-tune", ran_clip,
                                ran_clip && clip_passed == clip_cases, gate_detail,
                                kGateClipped));

    bool all_pass = true;
    for (const GateLine& g : gates) {
        if (g.ran && !g.pass) {
            all_pass = false;
        }
    }
    emit("");
    emit("RESULT: %s", all_pass ? "all gates pass" : "GATE FAILURE");

    if (!out_path.empty()) {
        FILE* file = std::fopen(out_path.c_str(), "w");
        if (file == nullptr) {
            std::fprintf(stderr, "tuner-accuracy: cannot write %s\n", out_path.c_str());
            std::fwrite(g_out.data(), 1, g_out.size(), stdout);
            return 2;
        }
        std::fwrite(g_out.data(), 1, g_out.size(), file);
        std::fclose(file);
    }
    std::fwrite(g_out.data(), 1, g_out.size(), stdout);
    return all_pass ? 0 : 1;
}
