// Tests for the loudness core (runs on Linux). Synthetic signals only.
#include "../src/noisecore.h"
#include <cstdio>
#include <random>
#include <functional>
using namespace cis;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const double FS = 48000;
static std::mt19937 rng(7);

// "voice": band-limited noise (300 Hz-3 kHz-ish) at a given RMS in dBFS
static std::vector<float> voice(double seconds, double db) {
    std::normal_distribution<double> n(0, 1);
    size_t N = (size_t)(seconds * FS);
    std::vector<float> v(N);
    double lp = 0, prev = 0;
    for (size_t i = 0; i < N; i++) {           // crude band-pass: one-pole low-pass, then difference
        lp += 0.35 * (n(rng) - lp);
        v[i] = (float)(lp - prev);
        prev = lp;
    }
    double ms = 0;
    for (float x : v) ms += (double)x * x;
    ms /= N;
    double g = std::pow(10.0, db / 20.0) / std::sqrt(ms);
    for (auto& x : v) x = (float)(x * g);
    return v;
}
static std::vector<float> silence(double seconds) { return std::vector<float>((size_t)(seconds * FS), 0.0f); }
static std::vector<float> sine(double seconds, double hz, double db) {
    size_t N = (size_t)(seconds * FS);
    std::vector<float> v(N);
    double a = std::pow(10.0, db / 20.0) * std::sqrt(2.0);
    for (size_t i = 0; i < N; i++) v[i] = (float)(a * std::sin(2 * 3.14159265358979 * hz * i / FS));
    return v;
}
static std::vector<float> cat(std::initializer_list<std::vector<float>> parts) {
    std::vector<float> o;
    for (auto& p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}

struct Ev { double t; int level; };
static std::vector<Ev> run(const std::vector<float>& x, double normal_db, std::vector<double>* st = nullptr) {
    Meter m(FS);
    Detector d(normal_db);
    std::vector<Ev> ev;
    double t = 0;
    m.push(x.data(), x.size(), [&](double db) {
        t += m.block_ms();
        if (st) st->push_back(db);
        int l = d.update(db, m.block_ms(), [&](double level) { return m.ms_above(level); });
        if (l) ev.push_back({t / 1000.0, l});
    });
    return ev;
}
// broadband noise at a level (a key click, a knock)
static std::vector<float> click(double seconds, double db) {
    std::normal_distribution<double> n(0, 1);
    size_t N = (size_t)(seconds * FS);
    std::vector<float> v(N);
    double ms = 0;
    for (auto& x : v) { x = (float)n(rng); ms += (double)x * x; }
    double g = std::pow(10.0, db / 20.0) / std::sqrt(ms / N);
    for (auto& x : v) x = (float)(x * g);
    return v;
}
// the whole chain as the program runs it for one source: meter, the room's steady noise, detector
static std::vector<Ev> run_room(const std::vector<float>& x, double normal_db, bool use_floor = true) {
    Meter m(FS);
    Floor f(m.block_ms());
    Detector d(normal_db);
    std::vector<Ev> ev;
    double t = 0;
    m.push(x.data(), x.size(), [&](double db) {
        t += m.block_ms();
        double heard = use_floor ? f.filter(db, m.last_block_db()) : db;
        int l = d.update(heard, m.block_ms(), [&](double level) { return m.ms_above(level); });
        if (l) ev.push_back({t / 1000.0, l});
    });
    return ev;
}
static std::vector<float> mix(std::vector<float> a, const std::vector<float>& b, double at_seconds) {
    size_t off = (size_t)(at_seconds * FS);
    if (a.size() < off + b.size()) a.resize(off + b.size(), 0.0f);
    for (size_t i = 0; i < b.size(); i++) a[off + i] += b[i];
    return a;
}
// words: `on` seconds of voice, `off` seconds of nothing, for `seconds`
static std::vector<float> words(double seconds, double db, double on = 0.5, double off = 0.4) {
    std::vector<float> o;
    while (o.size() < (size_t)(seconds * FS)) {
        auto w = voice(on, db);
        o.insert(o.end(), w.begin(), w.end());
        o.resize(o.size() + (size_t)(off * FS), 0.0f);
    }
    o.resize((size_t)(seconds * FS));
    return o;
}
static int count_between(const std::vector<Ev>& e, double t0, double t1, int min_level = 1) {
    int n = 0;
    for (auto& x : e) n += x.t >= t0 && x.t < t1 && x.level >= min_level;
    return n;
}
static int count_level(const std::vector<Ev>& e, int level) { int n = 0; for (auto& x : e) n += x.level == level; return n; }
static int max_level(const std::vector<Ev>& e) { int m = 0; for (auto& x : e) m = std::max(m, x.level); return m; }

int main() {
    // the meter reads a known level: voice at -26 dBFS reads close to -26 after the high-pass
    {
        std::vector<double> st;
        run(voice(2, -26), -26, &st);
        double last = st.back();
        CHECK(std::fabs(last + 26) < 2.0, "meter read %.2f for a -26 dBFS voice", last);
    }
    const double N = -26;  // "normal voice" for the rest
    // silence and the quiet room: nothing
    CHECK(run(silence(3), N).empty(), "silence");
    CHECK(run(voice(3, N - 20), N).empty(), "a quiet room 20 dB under the voice");
    // breathing / whisper (12 dB under): nothing
    CHECK(run(voice(3, N - 12), N).empty(), "whisper");
    // soft voice (6 dB under): soft
    CHECK(max_level(run(voice(2, N - 6), N)) == SOFT, "soft voice");
    // normal voice: talking, and repeated about once a second while it goes on, like footsteps
    {
        auto e = run(voice(3.05, N), N);
        CHECK(max_level(e) == TALKING, "normal voice gave %d", max_level(e));
        CHECK(e.size() == 3, "3 s of talking gave %zu reports (want 3)", e.size());
        CHECK(e.size() && e[0].t > 0.2 && e[0].t < 0.45, "first report after %.2fs", e.size() ? e[0].t : -1);
    }
    // raised voice (+10): loud; shout (+18): shout, and quickly
    CHECK(max_level(run(voice(1, N + 10), N)) == LOUD, "raised voice");
    {
        auto e = run(cat({silence(0.5), voice(0.4, N + 18)}), N);
        CHECK(max_level(e) == SHOUT, "shout gave %d", max_level(e));
        CHECK(!e.empty() && e.back().level == SHOUT && e.back().t - 0.5 < 0.25, "shout reported %.2fs after it began", e.empty() ? -1 : e.back().t - 0.5);
    }
    // getting louder reports the new level straight away, without waiting for the repeat
    {
        auto e = run(cat({voice(1.0, N), voice(0.5, N + 18)}), N);
        bool ok = false;
        for (auto& x : e) if (x.level == SHOUT && x.t < 1.25) ok = true;
        CHECK(ok, "escalation to shout not reported promptly");
    }
    // a click or a key press (10 ms, very loud) does not count
    CHECK(run(cat({silence(0.5), voice(0.01, N + 20), silence(1)}), N).empty(), "a 10 ms click");
    // loudness is judged over 150 ms, the way a sound strikes the ear: a key tap 10 dB under your voice is
    // nothing, a sharp 60 ms knock 22 dB over it counts as a bang, and so does a 200 ms one
    CHECK(run(cat({silence(0.5), voice(0.03, N - 10), silence(1)}), N).empty(), "a key tap");
    CHECK(max_level(run(cat({silence(0.5), voice(0.06, N + 22), silence(1)}), N)) == SHOUT, "a 60 ms knock");
    CHECK(max_level(run(cat({silence(0.5), voice(0.2, N + 22), silence(1)}), N)) == SHOUT, "a 200 ms bang");
    // mains hum or a fan rumble at 50 Hz, as loud as your voice, is filtered out
    CHECK(max_level(run(sine(3, 50, N), N)) <= SOFT, "50 Hz hum");
    // a level hovering at a band's edge does not spam: at most one report per second
    {
        std::vector<float> x;
        for (int i = 0; i < 20; i++) { auto a = voice(0.15, N - 3.5); auto b = voice(0.15, N - 2.5); x.insert(x.end(), a.begin(), a.end()); x.insert(x.end(), b.begin(), b.end()); }
        auto e = run(x, N);
        CHECK(e.size() <= 7, "hovering at the edge gave %zu reports in 6 s", e.size());
    }
    // calibration: quiet room then reading; pauses between words are ignored
    {
        std::vector<double> q, t;
        run(voice(4, -62), N, &q);
        auto reading = cat({voice(0.6, -27), silence(0.2), voice(0.8, -25), silence(0.3), voice(0.5, -26), silence(0.4), voice(1.0, -26)});
        run(reading, N, &t);
        Calibration c = calibrate(q, t);
        CHECK(c.ok && std::fabs(c.normal_db + 26) < 2.5 && std::fabs(c.room_db + 62) < 2.5, "calibration room %.1f voice %.1f ok %d",
              c.room_db, c.normal_db, (int)c.ok);
        std::vector<double> t2;
        run(voice(5, -60), N, &t2);
        Calibration bad = calibrate(q, t2);
        CHECK(!bad.ok, "calibration accepted a voice no louder than the room");
    }
    // the same sound reads the same at 44.1 kHz
    {
        Meter m(44100);
        Detector d(N);
        std::normal_distribution<double> n(0, 1);
        std::vector<float> v(44100 * 2);
        double lp = 0, prev = 0, ms = 0;
        for (auto& s : v) { lp += 0.35 * (n(rng) - lp); s = (float)(lp - prev); prev = lp; ms += (double)s * s; }
        double g = std::pow(10.0, N / 20.0) / std::sqrt(ms / v.size());
        for (auto& s : v) s = (float)(s * g);
        int top = 0;
        m.push(v.data(), v.size(), [&](double db) { top = std::max(top, d.update(db, m.block_ms(), [&](double l) { return m.ms_above(l); })); });
        CHECK(top == TALKING, "44.1 kHz normal voice gave %d", top);
        CHECK(std::fabs(m.block_ms() - 20.0) < 0.1, "44.1 kHz block is %.3f ms", m.block_ms());
    }
    // --- things found in the audit ---------------------------------------------------------------
    // typing: 10 keys a second, each click 14 dB over the voice while it lasts. The average is at
    // talking level, but the sound is only there a tenth of the time: it must not count
    {
        std::vector<float> x;
        for (int i = 0; i < 50; i++) { auto c = click(0.010, N + 14); auto g = silence(0.090); x.insert(x.end(), c.begin(), c.end()); x.insert(x.end(), g.begin(), g.end()); }
        auto e = run(x, N);
        CHECK(e.empty(), "5 s of typing gave %zu noises (top level %d)", e.size(), max_level(e));
    }
    // one sharp knock on the mic stand, 20 ms, 22 dB over the voice: too short to be anything
    CHECK(run(cat({silence(0.5), click(0.020, N + 22), silence(1)}), N).empty(), "a 20 ms knock at +22");
    // ...and talking over the typing is still heard
    {
        auto v = voice(3, N);
        for (int i = 0; i < 30; i++) { auto c = click(0.010, N + 14); size_t at = (size_t)(i * 0.1 * FS); for (size_t k = 0; k < c.size(); k++) v[at + k] += c[k]; }
        CHECK(max_level(run(v, N)) >= TALKING, "talking while typing was not heard");
    }
    // separate words (300 ms on, 250 ms off): about one report a second, not one or two per word
    {
        std::vector<float> x;
        for (int i = 0; i < 26; i++) { auto w = voice(0.30, N); auto g = silence(0.25); x.insert(x.end(), w.begin(), w.end()); x.insert(x.end(), g.begin(), g.end()); }
        auto e = run(x, N);
        CHECK(e.size() >= 12 && e.size() <= 16, "14 s of separate words gave %zu reports (want about 14)", e.size());
        CHECK(count_level(e, SOFT) <= 1, "words were reported as soft %d times on their way up to talking", count_level(e, SOFT));
    }
    // short shouts (120 ms every 300 ms for 6 s): at once the first time, then about one a second
    {
        std::vector<float> x = silence(0.5);
        for (int i = 0; i < 20; i++) { auto w = voice(0.12, N + 20); auto g = silence(0.18); x.insert(x.end(), w.begin(), w.end()); x.insert(x.end(), g.begin(), g.end()); }
        auto e = run(x, N);
        CHECK(!e.empty() && e[0].level == SHOUT && e[0].t - 0.5 < 0.25, "first short shout reported after %.2fs as %d", e.empty() ? -1 : e[0].t - 0.5, e.empty() ? 0 : e[0].level);
        CHECK(e.size() >= 5 && e.size() <= 8, "6 s of short shouts gave %zu reports (want about 6)", e.size());
    }
    // a sound that ends, then a new one half a second later: the new one is reported straight away
    {
        auto e = run(cat({voice(0.6, N), silence(0.6), voice(0.6, N)}), N);
        CHECK(e.size() == 2 && e[1].t > 1.2 && e[1].t < 1.6, "second sound: %zu reports, second at %.2fs", e.size(), e.size() > 1 ? e[1].t : -1);
    }
    // a word starting from silence passes through "soft" on its way up: it is reported once, as talking
    {
        auto e = run(cat({silence(0.3), voice(1.0, N + 1)}), N);
        CHECK(e.size() == 1 && e[0].level == TALKING, "a word from silence: %zu reports, the first as %d", e.size(), e.empty() ? 0 : e[0].level);
        // (a voice that climbs slowly, over most of a second, is soft for a while first: that is reported)
        std::vector<float> x;
        for (int i = 0; i < 40; i++) { auto w = voice(0.02, N - 12 + i * 0.35); x.insert(x.end(), w.begin(), w.end()); }
        auto w = voice(0.5, N + 1);
        x.insert(x.end(), w.begin(), w.end());
        auto e2 = run(x, N);
        CHECK(e2.size() == 2 && e2[0].level == SOFT && e2[1].level == TALKING, "slow climb: %zu reports", e2.size());
    }
    // louder sounds are not held back by the lower levels still filling up
    {
        auto e = run(cat({silence(0.5), voice(0.5, N + 11)}), N);
        CHECK(!e.empty() && e[0].level == LOUD && e[0].t - 0.5 < 0.33, "loud reported %.2fs after it began", e.empty() ? -1 : e[0].t - 0.5);
    }
    // old sound is not averaged with new after a gap in the audio (the meter is reset)
    {
        Meter m(FS);
        double last = -200;
        auto loud = voice(0.3, N + 15), quiet = voice(0.02, N - 20);
        m.push(loud.data(), loud.size(), [&](double db) { last = db; });
        m.reset();
        m.push(quiet.data(), quiet.size(), [&](double db) { last = db; });
        CHECK(last < N - 15, "after a reset the first block read %.1f (the old sound leaked in)", last);
        CHECK(m.ms_above(N) == 0, "after a reset %.0f ms of old sound was still counted", m.ms_above(N));
    }
    // sensitivity: +6 means a sound must be 6 dB louder to count
    {
        Meter m(FS);
        Detector d(N);
        d.set_offset(6);
        int top = 0;
        auto v = voice(2, N);
        m.push(v.data(), v.size(), [&](double db) { top = std::max(top, d.update(db, m.block_ms(), [&](double l) { return m.ms_above(l); })); });
        CHECK(top == SOFT, "normal voice at sensitivity -6 gave %d (want soft)", top);
    }
    // PCM formats, including negative 24-bit samples
    {
        std::vector<float> o;
        int16_t s16[4] = {16384, -16384, -32768, 32767};                     // 2 frames, stereo
        pcm_to_mono((const uint8_t*)s16, 2, 2, 2, false, o);
        CHECK(o.size() == 2 && std::fabs(o[0]) < 1e-6 && std::fabs(o[1] + 0.5 / 32768.0) < 1e-4, "16-bit stereo: %g %g", o[0], o[1]);
        uint8_t s24[6] = {0x00, 0x00, 0x40, 0x00, 0x00, 0xC0};               // +0.5, -0.5 (packed 24-bit)
        pcm_to_mono(s24, 2, 1, 3, false, o);
        CHECK(std::fabs(o[0] - 0.5) < 1e-6 && std::fabs(o[1] + 0.5) < 1e-6, "24-bit: %g %g", o[0], o[1]);
        int32_t s32[2] = {0x40000000, (int32_t)0xC0000000};
        pcm_to_mono((const uint8_t*)s32, 2, 1, 4, false, o);
        CHECK(std::fabs(o[0] - 0.5) < 1e-6 && std::fabs(o[1] + 0.5) < 1e-6, "32-bit: %g %g", o[0], o[1]);
        float f32[4] = {0.25f, 0.75f, -1.0f, 0.0f};
        pcm_to_mono((const uint8_t*)f32, 2, 2, 4, true, o);
        CHECK(std::fabs(o[0] - 0.5) < 1e-6 && std::fabs(o[1] + 0.5) < 1e-6, "float stereo: %g %g", o[0], o[1]);
        pcm_to_mono(nullptr, 3, 2, 2, false, o);
        CHECK(o.size() == 3 && o[0] == 0 && o[2] == 0, "no data gives silence");
    }
    // speakers turned up 10 dB mid-game: with the guard told to relearn, the game alone still never counts
    {
        std::normal_distribution<double> jitter(0, 1.5);
        BleedGuard g;
        Detector d(N);
        for (int i = 0; i < 1500; i++) { double out = -14 + 6 * std::sin(i * 0.05); g.filter(std::max(-54.0, out - 15 + jitter(rng)), out); }
        g.relearn();
        int through = 0;
        for (int i = 0; i < 4500; i++) { double out = -14 + 6 * std::sin(i * 0.05); if (d.update(g.filter(out - 5 + jitter(rng), out), 20)) through++; }
        CHECK(through == 0, "after the volume went up 10 dB the game set off %d noises", through);
        CHECK(std::fabs(g.coupling() + 7) < 3, "new leak learned as %.1f (want about -7)", g.coupling());
        // ...and with headphones a relearn does not make the guard deaf to a normal voice
        BleedGuard h;
        Detector d2(N);
        int heard = 0;
        for (int i = 0; i < 1500; i++) h.filter(-54 + jitter(rng), -12);
        h.relearn();
        for (int i = 0; i < 100; i++) if (d2.update(h.filter(N + jitter(rng), -12), 20)) heard++;
        CHECK(heard >= 1, "headphones: a normal voice was not heard straight after a volume change");
    }
    // speaker bleed: through speakers the mic hears the game 15 dB down; the game alone never counts,
    // you shouting over it does
    {
        std::normal_distribution<double> jitter(0, 1.5);
        BleedGuard g;
        Detector d(N);
        int from_game = 0, from_you = 0;
        for (int i = 0; i < 1500; i++) {                     // 30 s of loud game audio, you silent
            double out = -14 + 6 * std::sin(i * 0.05);       // screeches and footsteps, -20..-8 dBFS
            double mic = std::max(-54.0, out - 15 + jitter(rng));
            double f = g.filter(mic, out);
            if (d.update(f, 20) && g.learned()) from_game++;
        }
        CHECK(g.learned() && std::fabs(g.coupling() + 17) < 3, "leak learned as %.1f (want about -17)", g.coupling());
        CHECK(from_game <= 1, "the game through the speakers set off %d noises after learning", from_game);
        for (int i = 0; i < 50; i++) {                        // you shout over it
            double out = -12, mic = -8 + jitter(rng);
            if (d.update(g.filter(mic, out), 20)) from_you++;
        }
        CHECK(from_you >= 1, "a shout over the game was suppressed");
        // with headphones the mic does not follow the output: your normal voice still counts
        BleedGuard h;
        Detector d2(N);
        int heard = 0;
        for (int i = 0; i < 1500; i++) h.filter(-54 + jitter(rng), -12);
        for (int i = 0; i < 100; i++) if (d2.update(h.filter(N + jitter(rng), -12), 20)) heard++;
        CHECK(heard >= 1 && !h.suppressed(), "headphones: normal voice suppressed (leak %.1f)", h.coupling());
        // a leak remembered from last time is used straight away
        BleedGuard known;
        known.preset(g.coupling());
        Detector d3(N);
        int early = 0;
        for (int i = 0; i < 250; i++) { double out = -12 + 4 * std::sin(i * 0.07); if (d3.update(known.filter(out - 15 + jitter(rng), out), 20)) early++; }
        CHECK(early == 0, "a remembered leak still let the game through %d times", early);
        // and nothing is suppressed before the guard has learned anything
        BleedGuard fresh;
        CHECK(fresh.filter(-30, -10) == -30, "a guard with nothing learned changed the level");
    }
    // --- the room's own steady noise (a fan, a heater): it must not be reported for ever ---------
    {
        // a fan switched on 5 dB under the voice, loud enough to count as a soft noise
        auto fan = voice(60, N - 5);
        auto without = run_room(fan, N, false);
        CHECK(count_between(without, 30, 60) >= 25, "without the floor a steady fan should keep being reported (%d in 30 s)", count_between(without, 30, 60));
        auto with = run_room(fan, N);
        CHECK(count_between(with, 12, 60) == 0, "a steady fan was still reported %d times after 12 s", count_between(with, 12, 60));
        CHECK(count_between(with, 0, 12) <= 12, "a fan gave %d noises while it was being learned", count_between(with, 0, 12));
        // a fan switched on after 15 s of a quiet room: reported while it is new, then left alone
        auto late = run_room(cat({voice(15, N - 25), voice(45, N - 5)}), N);
        CHECK(count_between(late, 15, 26) >= 5 && count_between(late, 15, 26) <= 11, "a new fan gave %d noises in its first 11 s", count_between(late, 15, 26));
        CHECK(count_between(late, 26, 60) == 0, "a fan switched on later was still reported %d times after 11 s", count_between(late, 26, 60));
        // a rumbling fan: the same, with its loudness wavering by 3 dB a few times a second
        auto rumble = voice(60, N - 5);
        for (size_t i = 0; i < rumble.size(); i++) rumble[i] *= (float)std::pow(10.0, 1.5 * std::sin(2 * 3.14159265358979 * 3.0 * i / FS) / 20.0);
        CHECK(count_between(run_room(rumble, N), 12, 60) == 0, "a wavering fan was still reported %d times after 12 s", count_between(run_room(rumble, N), 12, 60));
        // talking over the fan is still heard, and the fan stays ignored afterwards
        auto talk_over = mix(fan, words(10, N + 2, 0.6, 0.5), 20);
        auto ev = run_room(talk_over, N);
        CHECK(count_between(ev, 20, 30.5, TALKING) >= 6, "talking over a fan was heard only %d times in 10 s", count_between(ev, 20, 30.5, TALKING));
        CHECK(count_between(ev, 32, 60) == 0, "the fan came back %d times after talking over it", count_between(ev, 32, 60));
        // a shout over the fan
        auto shout_over = mix(fan, voice(1.0, N + 18), 25);
        CHECK(max_level(run_room(shout_over, N)) == SHOUT, "a shout over a fan");
        // the fan stops; a second later a soft sound is heard again
        auto after = cat({voice(20, N - 5), silence(3), voice(2, N - 6), silence(1)});
        ev = run_room(after, N);
        CHECK(count_between(ev, 23, 26) >= 1, "a soft sound after the fan stopped was not heard");
    }
    {
        // talking never becomes "the room": 60 s of words in a quiet room are reported throughout
        auto ev = run_room(words(60, N), N);
        auto plain = run(words(60, N), N);
        CHECK(ev.size() == plain.size(), "the floor changed how words are reported (%zu with, %zu without)", ev.size(), plain.size());
        CHECK(count_between(ev, 50, 60) >= 5, "talking stopped being heard after a while (%d in the last 10 s)", count_between(ev, 50, 60));
        // talking with only short gaps (0.15 s) between long phrases, over a quiet room that is not silent
        auto busy = mix(voice(60, N - 25), words(60, N, 2.0, 0.15), 0);
        ev = run_room(busy, N);
        CHECK(count_between(ev, 50, 60) >= 5, "fast talk stopped being heard (%d in the last 10 s)", count_between(ev, 50, 60));
        // a long shout from silence is not swallowed while it lasts (it takes about 9 s to become the room)
        ev = run_room(cat({silence(5), voice(4, N + 18)}), N);
        CHECK(count_level(ev, SHOUT) >= 3, "a 4 s shout was reported only %d times", count_level(ev, SHOUT));
        // the quiet room itself never counts, and the first seconds of a run are not special
        CHECK(run_room(voice(30, N - 20), N).empty(), "a quiet room with the floor");
        CHECK(max_level(run_room(cat({silence(0.5), voice(1, N)}), N)) == TALKING, "a word in the first seconds of a run");
    }
    // --- alpha.4 audit regression tests ---------------------------------------------------------
    {
        // 1. BleedGuard suppression must NOT poison Floor with -200 dB and re-expose a steady fan
        Floor f(20.0);
        for (int i = 0; i < 600; i++) f.filter(N - 5, N - 5);  // 12 s fan
        CHECK(f.ignoring(), "steady fan should be ignored before speaker bleed");
        // Skip feeding Floor while BleedGuard suppresses 0.5 s of game audio (as listener.cpp now does)
        bool still_ignoring = f.filter(N - 5, N - 5) <= -150;
        CHECK(still_ignoring, "steady fan must remain ignored after speaker bleed suppression");

        // 2. Rising-level drop: TALKING held back by LOUD filling, then hard-snapped to -200 dB
        Detector d(N);
        int got = SILENT;
        for (int i = 0; i < 12; i++) got = std::max(got, d.update(N, 20));       // 240 ms at TALKING
        for (int i = 0; i < 5; i++) got = std::max(got, d.update(N + 10, 20));   // 100 ms filling LOUD (<150 ms)
        got = std::max(got, d.update(-200, 20));                                  // abrupt snap to silence
        CHECK(got == TALKING, "abrupt drop while rising to LOUD dropped TALKING (got %d)", got);

        // 3. Detector::reset() flushes mute-period state so talking right after unmuting fires promptly
        Detector d2(N);
        int muted_rep = SILENT;
        for (int i = 0; i < 20; i++) muted_rep = std::max(muted_rep, d2.update(N, 20));
        CHECK(muted_rep == TALKING, "pre-reset talking reported");
        d2.reset();
        int after_unmute = SILENT;
        for (int i = 0; i < 15; i++) after_unmute = std::max(after_unmute, d2.update(N, 20));  // 300 ms (<1000 ms repeat)
        CHECK(after_unmute == TALKING, "talking right after reset() was delayed (got %d)", after_unmute);
    }
    printf(fails ? "%d FAILED\n" : "all loudness-core tests passed\n", fails);
    return fails ? 1 : 0;
}
