// Claude is Listening: the part of the detector that turns audio into noise levels.
// Plain C++, no Windows code, so it can be tested anywhere.
//
// Nothing here keeps audio. Each 5 ms of sound is reduced to one energy number as it arrives and
// the samples are dropped; only the last 160 ms of those numbers is held.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstddef>
#include <vector>
#include <algorithm>

namespace cis {

// The noise levels the detector reports, and the in-game sound each one stands for.
// They are pinned to how loud you are against your own normal speaking voice, because
// that is the one real-world level everyone can produce on demand.
enum Level : int {
    SILENT = 0,
    SOFT = 1,      // speaking softly, close to the mic   ~ Ripley crouch-walking
    TALKING = 2,   // normal speaking voice               ~ Ripley walking
    LOUD = 3,      // raised voice, laughing, a cough     ~ Ripley running
    SHOUT = 4,     // shouting, screaming, a dropped mug   ~ a gunshot or a noisemaker
};
static const int LEVELS = 5;
inline const char* level_name(int l) {
    static const char* n[] = {"silent", "soft", "talking", "loud", "shout"};
    return (l >= 0 && l < LEVELS) ? n[l] : "?";
}
inline const char* level_game_name(int l) {
    static const char* n[] = {"-", "like crouch-walking", "like walking", "like running", "like a gunshot"};
    return (l >= 0 && l < LEVELS) ? n[l] : "?";
}

// --- a second-order high-pass filter, to keep desk thumps, fans and mains hum out ---------------
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static Biquad highpass(double fs, double fc, double q = 0.70710678) {
        Biquad f;
        double w = 2.0 * 3.14159265358979 * fc / fs, c = std::cos(w), s = std::sin(w), alpha = s / (2.0 * q);
        double a0 = 1.0 + alpha;
        f.b0 = ((1.0 + c) / 2.0) / a0;
        f.b1 = (-(1.0 + c)) / a0;
        f.b2 = ((1.0 + c) / 2.0) / a0;
        f.a1 = (-2.0 * c) / a0;
        f.a2 = (1.0 - alpha) / a0;
        return f;
    }
    inline double run(double x) {
        double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

inline double to_db(double mean_square) { return 10.0 * std::log10(mean_square + 1e-12); }

// --- PCM packets to mono floats ------------------------------------------------------------------
// bytes: container size per sample (2, 3 or 4). 24-bit samples in a 4-byte container read as 32-bit.
inline void pcm_to_mono(const uint8_t* data, size_t frames, int channels, int bytes, bool is_float,
                        std::vector<float>& out) {
    out.assign(frames, 0.0f);
    if (!data || channels <= 0) return;
    for (size_t f = 0; f < frames; f++) {
        double sum = 0;
        for (int c = 0; c < channels; c++) {
            const uint8_t* p = data + (f * channels + c) * bytes;
            double v = 0;
            if (is_float && bytes == 4) { float x; std::memcpy(&x, p, 4); v = x; }
            else if (is_float && bytes == 8) { double x; std::memcpy(&x, p, 8); v = x; }
            else if (bytes == 2) { int16_t x; std::memcpy(&x, p, 2); v = x / 32768.0; }
            else if (bytes == 3) {
                uint32_t u = ((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24);
                v = (double)((int32_t)u >> 8) / 8388608.0;   // sign-extended 24-bit
            }
            else if (bytes == 4) { int32_t x; std::memcpy(&x, p, 4); v = x / 2147483648.0; }
            else if (bytes == 1) v = ((int)p[0] - 128) / 128.0;
            sum += v;
        }
        out[f] = (float)(sum / channels);
    }
}

// --- short-term loudness -------------------------------------------------------------------------
// Sound is measured in 5 ms slices. Four slices make a 20 ms block, and the level reported for each
// block is the average over the last 160 ms: about how loud a sound seems, where a click barely
// registers and a word does. The slices are kept too, so the detector can ask how LONG the sound
// was really there (ms_above): that is what tells a word from a run of key clicks with the same average.
class Meter {
public:
    static const int SLICES_PER_BLOCK = 4, BLOCKS = 8, SLICES = SLICES_PER_BLOCK * BLOCKS;

    explicit Meter(double sample_rate, double highpass_hz = 100.0)
        : slice_n_(std::max(1, (int)std::lround(sample_rate * 0.005))),
          slice_ms_(slice_n_ * 1000.0 / sample_rate), hp_(Biquad::highpass(sample_rate, highpass_hz)) {
        reset();
    }

    double block_ms() const { return slice_ms_ * SLICES_PER_BLOCK; }

    // Forget what was heard (after a gap in the audio, old sound must not be averaged with new).
    void reset() {
        for (double& e : slice_) e = 0;
        for (double& e : block_) e = 0;
        slice_pos_ = block_pos_ = blocks_filled_ = slices_filled_ = 0;
        acc_ = block_acc_ = last_block_ = 0;
        count_ = in_block_ = 0;
    }

    // Feed mono samples. `on_block(short_term_db)` runs once per finished 20 ms block.
    template <class F> void push(const float* x, size_t n, F&& on_block) {
        for (size_t i = 0; i < n; i++) {
            double y = hp_.run((double)x[i]);
            acc_ += y * y;
            if (++count_ < slice_n_) continue;
            double e = acc_ / count_;
            acc_ = 0;
            count_ = 0;
            slice_[slice_pos_] = e;
            slice_pos_ = (slice_pos_ + 1) % SLICES;
            if (slices_filled_ < SLICES) slices_filled_++;
            block_acc_ += e;
            if (++in_block_ < SLICES_PER_BLOCK) continue;
            block_[block_pos_] = last_block_ = block_acc_ / SLICES_PER_BLOCK;
            block_pos_ = (block_pos_ + 1) % BLOCKS;
            if (blocks_filled_ < BLOCKS) blocks_filled_++;
            block_acc_ = 0;
            in_block_ = 0;
            double sum = 0;
            for (int k = 0; k < blocks_filled_; k++) sum += block_[k];
            on_block(to_db(sum / blocks_filled_));
        }
    }

    // The level of the latest 20 ms block on its own, not averaged with the ones before it.
    double last_block_db() const { return to_db(last_block_); }

    // For how many of the last 160 ms was the sound itself at or above this level (dBFS)?
    double ms_above(double db) const {
        double e = std::pow(10.0, db / 10.0);
        int n = 0;
        for (int k = 0; k < slices_filled_; k++) if (slice_[k] >= e) n++;
        return n * slice_ms_;
    }

private:
    int slice_n_;
    double slice_ms_;
    Biquad hp_;
    double slice_[SLICES], block_[BLOCKS];
    int slice_pos_ = 0, block_pos_ = 0, blocks_filled_ = 0, slices_filled_ = 0;
    double acc_ = 0, block_acc_ = 0, last_block_ = 0;
    int count_ = 0, in_block_ = 0;
};

// --- turning loudness into levels --------------------------------------------------------------
struct Bands {
    // dB against your normal speaking voice at which each level starts (index = level).
    // Vocal effort goes up in steps of about 6 dB (normal, raised, very loud, shouting), so "loud"
    // sits a little above a raised voice and "shout" a little below a full shout.
    double start_db[LEVELS] = {0, -8, -3, 8, 16};
    // how long the average must stay at the level before it counts, in ms
    double hold_ms[LEVELS] = {0, 250, 250, 150, 80};
    // how much of the last 160 ms the sound itself must have been there (within 6 dB of the level):
    // a word or a cough is, a key click or a tap on the mic is not. A bang only needs 30 ms.
    double present_ms[LEVELS] = {0, 80, 80, 80, 30};
    double hysteresis_db = 3;  // must fall this far below a band before that band resets
    double repeat_ms = 1000;   // a sustained sound is reported again this often, like footsteps
    double gap_ms = 400;       // quiet for this long ends a sound; the next one is reported at once
};

class Detector {
public:
    Detector(double normal_db, Bands b = Bands()) : normal_(normal_db), b_(b) {}
    void set_normal(double db) { normal_ = db; }
    double normal() const { return normal_; }
    // Sensitivity: + makes it harder to set off (the sound must be this much louder).
    void set_offset(double db) { offset_ = db; }
    const Bands& bands() const { return b_; }
    void reset() {
        for (double& a : above_) a = 0;
        current_ = reported_ = peak_ = held_ = SILENT;
        since_ = 1e9;
        quiet_ = 0;
        last_rel_ = -200;
    }

    // One call per block. `ms_above(dbfs)` says for how much of the last 160 ms the sound was at or
    // above a level (Meter::ms_above). Returns the level to report now, or SILENT for nothing new.
    template <class Above> int update(double short_term_db, double dt_ms, Above&& ms_above) {
        last_rel_ = short_term_db - offset_ - normal_;
        bool filling[LEVELS] = {false, false, false, false, false};
        for (int k = 1; k < LEVELS; k++) {
            bool loud_enough = last_rel_ >= b_.start_db[k];
            bool there = loud_enough && ms_above(normal_ + offset_ + b_.start_db[k] - 6.0) >= b_.present_ms[k];
            if (there) above_[k] += dt_ms;
            else if (last_rel_ < b_.start_db[k] - b_.hysteresis_db) above_[k] = 0;
            filling[k] = there && above_[k] < b_.hold_ms[k];
        }
        int active = SILENT;
        for (int k = LEVELS - 1; k >= 1; k--)
            if (above_[k] >= b_.hold_ms[k]) { active = k; break; }
        // a sound that is still getting louder: wait for the higher level instead of reporting twice
        bool rising = false;
        for (int k = active + 1; k < LEVELS; k++) rising = rising || filling[k];
        current_ = active;
        since_ += dt_ms;
        // a sound is over once it has been properly quiet for a while (not merely between two words)
        if (last_rel_ < b_.start_db[1] - b_.hysteresis_db) quiet_ += dt_ms;
        else quiet_ = 0;
        // If a lower level was held back while a higher band was filling, and the sound then dropped
        // abruptly (e.g. BleedGuard or Floor snapping to -200 dB) before the higher band completed,
        // emit the held level instead of dropping the whole sound.
        if (held_ > reported_ && active < held_ && !rising) {
            int level = held_;
            reported_ = level;
            since_ = 0;
            peak_ = held_ = SILENT;
            if (quiet_ >= b_.gap_ms) reported_ = SILENT;
            return level;
        }
        if (quiet_ >= b_.gap_ms) reported_ = peak_ = held_ = SILENT;
        peak_ = std::max(peak_, active);
        if (active == SILENT) return SILENT;
        if (active > reported_) {              // louder than what was last reported: say so at once
            if (rising) {
                held_ = std::max(held_, active);
                return SILENT;
            }
            int level = std::max(active, held_);
            reported_ = level;
            since_ = 0;
            peak_ = held_ = SILENT;
            return level;
        }
        if (since_ >= b_.repeat_ms) {          // still going: report the loudest it has been since last time
            int level = std::max(peak_, active);
            reported_ = level;
            since_ = 0;
            peak_ = held_ = SILENT;
            return level;
        }
        return SILENT;
    }
    // Without slice information (silence, or tests of the level logic alone).
    int update(double short_term_db, double dt_ms) {
        return update(short_term_db, dt_ms, [](double) { return 1e9; });
    }
    int current() const { return current_; }   // the level being heard right now (for the meter)
    double relative_db() const { return last_rel_; }
    // Where a level in dBFS sits against your normal voice, with the sensitivity setting applied.
    double relative_of(double dbfs) const { return dbfs - offset_ - normal_; }

private:
    double normal_, offset_ = 0;
    Bands b_;
    double above_[LEVELS] = {0, 0, 0, 0, 0};
    int current_ = SILENT, reported_ = SILENT, peak_ = SILENT, held_ = SILENT;
    double since_ = 1e9, quiet_ = 0;
    double last_rel_ = -200;
};

// --- speaker bleed guard ----------------------------------------------------------------------
// If you play through speakers, the mic also hears the game (and Discord). Without this, the
// alien's own screech coming out of your speakers would tell the alien where you are.
// The guard learns how much of what the PC plays reaches the mic: whenever the PC is playing
// something, (mic - output) is noted, and its low end is the leak. Your own voice only ever adds to
// the mic, so it never drags that estimate up. A mic level the leak explains is treated as silence.
// With headphones the leak is tiny and the guard never gets in the way.
class BleedGuard {
public:
    double margin_db = 6;      // the mic must beat the expected leak by this much to count
    double playing_db = -40;   // the output counts as "playing" above this
    size_t learn_after = 250;  // blocks of playing output before the guard trusts itself (5 s)

    // One call per mic block. out_db: the loudest the PC's output was over the last ~200 ms.
    // 3000-block (60 s) ring keeps enough history so sustained talking cannot drag the 10th percentile up.
    static const size_t WINDOW = 3000;
    double filter(double mic_db, double out_db) {
        if (out_db > playing_db) {
            if (diffs_.size() < WINDOW) diffs_.push_back(mic_db - out_db);
            else { diffs_[pos_] = mic_db - out_db; pos_ = (pos_ + 1) % diffs_.size(); }
            if (++since_ >= 50 && diffs_.size() >= learn_after) {
                since_ = 0;
                coupling_ = percentile(diffs_, 0.10);
                learned_ = true;
                unsure_ = false;
            }
        }
        suppressed_ = false;
        if (!learned_ || out_db <= -150) return mic_db;
        if (mic_db < out_db + coupling_ + margin_db + (unsure_ ? unsure_extra_db : 0.0)) {
            suppressed_ = true;
            return -200;
        }
        return mic_db;
    }
    // The volume, the mute or the output device has just changed, so the leak may be different now.
    // Start measuring again from nothing; until there is a new figure (about 5 s of the PC playing),
    // allow for the leak having become a good deal stronger, so the game is not heard by mistake.
    void relearn() {
        diffs_.clear();
        pos_ = since_ = 0;
        unsure_ = learned_;
    }
    double unsure_extra_db = 12;
    // Start from a leak learned in an earlier session (it is relearned as you play).
    void preset(double coupling_db) {
        if (coupling_db > -150) { coupling_ = coupling_db; learned_ = true; }
    }
    bool learned() const { return learned_; }
    bool suppressed() const { return suppressed_; }
    double coupling() const { return coupling_; }

private:
    static double percentile(std::vector<double> v, double p) {
        std::sort(v.begin(), v.end());
        return v[(size_t)(p * (v.size() - 1))];
    }
    std::vector<double> diffs_;
    size_t pos_ = 0, since_ = 0;
    double coupling_ = -200;
    bool learned_ = false, suppressed_ = false, unsure_ = false;
};

// --- the room's own steady noise ---------------------------------------------------------------
// A sound that never lets up (a fan, a heater, rain on the window) is the room, not you making a
// noise. Without this it would be reported once a second for as long as it lasted. The room's
// steady level is taken as what the quietest twentieth of the last ten seconds reached, measured on
// single 20 ms blocks so that the short gaps inside speech show up. A sound has to stand clear of
// that level to count. Talking never becomes the room, because even fast speech is quiet for more
// than a twentieth of the time; a new steady noise does after about nine and a half seconds, and
// stops being the room half a second after it stops.
class Floor {
public:
    double margin_db = 5;      // a sound must be this far above the room's steady level to count

    explicit Floor(double block_ms = 20.0, double window_s = 10.0, double ready_s = 3.0)
        : ring_((size_t)std::max(8.0, window_s * 1000.0 / block_ms), -200.0),
          ready_((size_t)std::max(4.0, ready_s * 1000.0 / block_ms)) {}

    // One call per block. `db` is the short-term level the detector uses (Meter's 160 ms average),
    // `block_db` the latest 20 ms block on its own (Meter::last_block_db). Returns `db`, or -200
    // when the sound is no more than the room's steady noise.
    double filter(double db, double block_db) {
        ring_[pos_] = block_db;
        pos_ = (pos_ + 1) % ring_.size();
        if (count_ < ring_.size()) count_++;
        if (++since_ >= 5 || count_ == ready_) {     // ten times a second is plenty
            since_ = 0;
            scratch_.assign(ring_.begin(), ring_.begin() + (std::ptrdiff_t)count_);
            size_t k = (size_t)(0.05 * (count_ - 1));
            std::nth_element(scratch_.begin(), scratch_.begin() + (std::ptrdiff_t)k, scratch_.end());
            level_ = scratch_[k];
        }
        ignoring_ = count_ >= ready_ && level_ > -150 && db < level_ + margin_db;
        return ignoring_ ? -200.0 : db;
    }
    // The stream sent nothing for a while (a loopback stream does when nothing plays): that is quiet.
    void silence(int blocks) {
        for (int i = 0; i < blocks; i++) filter(-200.0, -200.0);
    }
    bool ignoring() const { return ignoring_; }   // the last block was put down to the room
    double level() const { return level_; }       // the room's steady level, dBFS (-200: none)

private:
    std::vector<double> ring_, scratch_;
    size_t ready_, pos_ = 0, count_ = 0, since_ = 0;
    double level_ = -200;
    bool ignoring_ = false;
};

// --- calibration -----------------------------------------------------------------------------
// The room is measured in silence, then the voice while you read a sentence at your normal volume.
// Pauses between words are left out by only counting blocks well above the room.
struct Calibration {
    double room_db = -200, normal_db = -200;
    bool ok = false;
    const char* problem = "";
};

inline double percentile(std::vector<double> v, double p) {
    if (v.empty()) return -200;
    std::sort(v.begin(), v.end());
    size_t i = (size_t)std::lround(p * (v.size() - 1));
    return v[std::min(i, v.size() - 1)];
}

inline Calibration calibrate(const std::vector<double>& quiet_db, const std::vector<double>& talk_db) {
    Calibration c;
    c.room_db = percentile(quiet_db, 0.5);
    std::vector<double> voiced;
    for (double d : talk_db) if (d > c.room_db + 10) voiced.push_back(d);
    if (voiced.size() < talk_db.size() / 5 || voiced.size() < 10) {
        c.problem = "your voice was not clearly louder than the room. Move closer to the mic or raise its level.";
        return c;
    }
    c.normal_db = percentile(voiced, 0.5);
    if (c.normal_db - c.room_db < 15) {
        c.problem = "the room is nearly as loud as your voice, so quiet sounds could set it off. Calibrated anyway.";
        c.ok = true;
        return c;
    }
    c.ok = true;
    return c;
}

}  // namespace cis
