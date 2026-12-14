// Claude is Listening: lets the alien in Alien: Isolation hear your microphone and the people
// talking to you on Discord.
//
// It measures loudness only. Audio is reduced to one number per 20 ms as it arrives and is never
// stored, saved or sent anywhere. The only thing that leaves this program is a noise level
// (soft / talking / loud / shout) in a small block of shared memory that the game hook reads.
//
// Build (from Linux): see build.sh.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "noisecore.h"
#include <sddl.h>
#include "shared.h"

#define CIS_VERSION CIS_REVISION " \"" CIS_REVISION_NAME "\""

// ------------------------------------------------------------------------------------------------
// process loopback (Windows 10 2004+ / 11): declared here because MinGW's headers predate it
// ------------------------------------------------------------------------------------------------
typedef enum { CIS_ACTIVATION_DEFAULT = 0, CIS_ACTIVATION_PROCESS_LOOPBACK = 1 } CIS_ACTIVATION_TYPE;
typedef enum { CIS_LOOPBACK_INCLUDE_TREE = 0, CIS_LOOPBACK_EXCLUDE_TREE = 1 } CIS_LOOPBACK_MODE;
typedef struct {
    CIS_ACTIVATION_TYPE ActivationType;
    struct { DWORD TargetProcessId; CIS_LOOPBACK_MODE ProcessLoopbackMode; } ProcessLoopbackParams;
} CIS_ACTIVATION_PARAMS;
static const wchar_t* PROCESS_LOOPBACK_DEVICE = L"VAD\\Process_Loopback";
// IAgileObject: activation requires the completion handler to be free-threaded
static const GUID CIS_IID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};

// ------------------------------------------------------------------------------------------------
// small helpers
// ------------------------------------------------------------------------------------------------
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_muted{false};

static std::wstring exe_dir() {
    wchar_t p[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p, n);
    size_t k = s.find_last_of(L"\\/");
    return k == std::wstring::npos ? L"." : s.substr(0, k);
}
static std::wstring ini_path() { return exe_dir() + L"\\listener.ini"; }

static std::wstring ini_get(const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[512];
    GetPrivateProfileStringW(sec, key, def, buf, 512, ini_path().c_str());
    return buf;
}
static double ini_num(const wchar_t* sec, const wchar_t* key, double def) {
    wchar_t d[64];
    swprintf(d, 64, L"%g", def);
    std::wstring v = ini_get(sec, key, d);
    wchar_t* end = nullptr;
    double x = wcstod(v.c_str(), &end);
    return (end && end != v.c_str()) ? x : def;
}
static bool ini_set(const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
    return WritePrivateProfileStringW(sec, key, v.c_str(), ini_path().c_str()) != 0;
}
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

// First run: write listener.ini with every setting explained. Never touches one that exists, so
// replacing the program with a newer copy keeps your calibration. Saved as UTF-16 so a microphone
// name in any language survives.
static const wchar_t DEFAULT_INI[] =
    L"; Claude is Listening - settings. Close the program before editing; it reads this when it starts.\r\n"
    L"; Audio is only measured for loudness. Nothing is recorded, saved or sent anywhere.\r\n"
    L"\r\n"
    L"[general]\r\n"
    L"; Key that stops and starts the alien hearing you. Examples: Ctrl+Alt+M, Ctrl+Shift+F9, ScrollLock, none\r\n"
    L"mute_hotkey=Ctrl+Alt+M\r\n"
    L"; 1 = a low beep when muted and a high beep when listening again, 0 = silent\r\n"
    L"mute_beep=1\r\n"
    L"\r\n"
    L"[mic]\r\n"
    L"enabled=1\r\n"
    L"; Part of a microphone's name (see --devices). Empty = whatever Windows uses by default.\r\n"
    L"device=\r\n"
    L"; Higher = the alien hears quieter sounds, lower = you can be louder. In dB, from -20 to 20.\r\n"
    L"sensitivity_db=0\r\n"
    L"; 1 = ignore keyboard clicks, mouse clicks and other very short taps\r\n"
    L"ignore_clicks=1\r\n"
    L"; 1 = a noise that never lets up (a fan, a heater) stops counting after about ten seconds\r\n"
    L"ignore_steady=1\r\n"
    L"; 1 = don't count the game's own sound coming out of your speakers as you making noise\r\n"
    L"speaker_guard=1\r\n"
    L"speaker_guard_margin_db=6\r\n"
    L"; normal_db, room_db, calibrated and speaker_leak_db are written by the program (--calibrate).\r\n"
    L"\r\n"
    L"[discord]\r\n"
    L"; Everything Discord plays counts: voices, and also its pings, soundboard and streams.\r\n"
    L"enabled=1\r\n"
    L"sensitivity_db=0\r\n"
    L"ignore_clicks=1\r\n"
    L"ignore_steady=1\r\n"
    L"\r\n"
    L"[levels]\r\n"
    L"; How far above (+) or below (-) your normal talking voice each level starts, in dB.\r\n"
    L"; They must rise from soft to shout.\r\n"
    L"soft=-8\r\n"
    L"talking=-3\r\n"
    L"loud=8\r\n"
    L"shout=16\r\n"
    L"; While a sound carries on, the alien is told again this often (milliseconds, 250 to 10000).\r\n"
    L"repeat_ms=1000\r\n";

static void ensure_ini() {
    HANDLE f = CreateFileW(ini_path().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;   // it exists already, or the folder can't be written
    DWORD w;
    const wchar_t bom = 0xFEFF;
    WriteFile(f, &bom, sizeof bom, &w, nullptr);
    WriteFile(f, DEFAULT_INI, (DWORD)(wcslen(DEFAULT_INI) * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(f);
}
static std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// Convert one capture packet to mono floats, whatever the device's format.
static void to_mono(const BYTE* data, UINT32 frames, const WAVEFORMATEX* wf, bool silent, std::vector<float>& out) {
    bool is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22)
        is_float = IsEqualGUID(((const WAVEFORMATEXTENSIBLE*)wf)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    // the container size (wBitsPerSample) decides the layout
    cis::pcm_to_mono(silent ? nullptr : data, frames, wf->nChannels, wf->wBitsPerSample / 8, is_float, out);
}

// ------------------------------------------------------------------------------------------------
// shared memory for the hook
// ------------------------------------------------------------------------------------------------
class SharedOut {
public:
    bool open() {
        // Windows' default would let only administrators write here if this program is run as
        // administrator, and the hook inside a game run normally could then never answer. So the
        // memory is opened to this user by name, whichever of the two is run as administrator.
        SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, FALSE};
        PSECURITY_DESCRIPTOR sd = user_only_descriptor();
        sa.lpSecurityDescriptor = sd;
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, sd ? &sa : nullptr, PAGE_READWRITE, 0, sizeof(CisShared), CIS_SHARED_NAME);
        if (sd) LocalFree(sd);
        if (!map_) return false;
        s_ = (CisShared*)MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CisShared));
        if (!s_) { CloseHandle(map_); map_ = nullptr; return false; }
        if (s_->magic != CIS_SHARED_MAGIC) {
            ZeroMemory((void*)s_, sizeof(CisShared));
            s_->version = CIS_SHARED_VERSION;
            s_->size = sizeof(CisShared);
            MemoryBarrier();
            s_->magic = CIS_SHARED_MAGIC;
            heard_base_ = 0;
        } else {
            if (cis_load64(&s_->seq) & 1) {
                // a detector that was killed mid-write left the count odd: make it whole again
                InterlockedIncrement64((volatile LONG64*)&s_->seq);
            }
            // Start counting "game used" from this session so restarting mid-game matches "Sent 0".
            heard_base_ = s_->hook_heard;
        }
        return true;
    }
    // False when a noise at least as loud is still waiting for the game to take it (see shared.h).
    bool publish(int level, int source, double rel) {
        if (!s_) return false;
        std::lock_guard<std::mutex> g(m_);
        return cis_publish(s_, level, source, (float)rel, GetTickCount64());
    }
    void beat(bool muted) {
        if (!s_) return;
        s_->muted = muted ? 1 : 0;
        cis_store_u64(&s_->heartbeat, GetTickCount64());
    }
    int hook_state() const {
        if (!s_) return 0;
        uint64_t hb = cis_load_u64(&s_->hook_heartbeat);
        if (!hb || (int64_t)(GetTickCount64() - hb) > 3000) return 0;
        return s_->hook_state;
    }
    int hook_heard() const {
        if (!s_) return 0;
        int cur = s_->hook_heard;
        return cur >= heard_base_ ? (cur - heard_base_) : cur;
    }
    ~SharedOut() {
        if (s_) { cis_store_u64(&s_->heartbeat, 0); UnmapViewOfFile((void*)s_); }
        if (map_) CloseHandle(map_);
    }
private:
    // Full access for this user, administrators and Windows itself, plus an explicit Medium
    // Mandatory Integrity Label so a Medium-IL game can open and write back to a section
    // created by an elevated (High-IL) detector. Note: elevating under a *different* Windows
    // admin account still produces a different TokenUser SID.
    static PSECURITY_DESCRIPTOR user_only_descriptor() {
        PSECURITY_DESCRIPTOR sd = nullptr;
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return nullptr;
        BYTE buf[256];
        DWORD len = 0;
        LPWSTR sid = nullptr;
        if (GetTokenInformation(tok, TokenUser, buf, sizeof buf, &len) && ConvertSidToStringSidW(((TOKEN_USER*)buf)->User.Sid, &sid)) {
            std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;" + std::wstring(sid) + L")S:(ML;;NW;;;ME)";
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) sd = nullptr;
            LocalFree(sid);
        }
        CloseHandle(tok);
        return sd;
    }
    HANDLE map_ = nullptr;
    CisShared* s_ = nullptr;
    int heard_base_ = 0;
    std::mutex m_;
};

// ------------------------------------------------------------------------------------------------
// one audio source (the mic, or Discord)
// ------------------------------------------------------------------------------------------------
enum SrcStatus { ST_OFF, ST_STARTING, ST_RUNNING, ST_WAITING, ST_ERROR };

struct Source {
    const char* name;
    int id;
    bool enabled = true;
    std::atomic<int> status{ST_OFF};
    std::atomic<double> st_db{-200}, rel_db{-200};
    std::atomic<int> current{0};
    std::mutex text_m;
    std::string label, problem;
    cis::Detector det{-26};
    std::atomic<double> new_normal{NAN};  // set by the main thread, applied by the capture thread
    cis::BleedGuard* guard = nullptr;      // the mic only: ignores what the speakers put into it (mic thread only)
    std::atomic<bool> suppressed{false};
    bool ignore_steady = true;             // leave out the room's own steady noise (a fan, a heater)
    std::atomic<bool> steady{false};       // ...which is being left out right now
    bool is_output = false;                // the PC's own output, measured only for the guard
    // calibration capture
    std::atomic<bool> recording{false};
    std::mutex rec_m;
    std::vector<double> rec;
    std::thread th;

    void set_label(const std::string& s) { std::lock_guard<std::mutex> g(text_m); label = s; }
    void set_problem(const std::string& s) { std::lock_guard<std::mutex> g(text_m); problem = s; }
    std::string get_label() { std::lock_guard<std::mutex> g(text_m); return label; }
    std::string get_problem() { std::lock_guard<std::mutex> g(text_m); return problem; }
};

static Source g_mic{"MIC", CIS_SRC_MIC};
static Source g_discord{"DISCORD", CIS_SRC_DISCORD};
static Source g_speakers{"SPEAKERS", 0};
static cis::BleedGuard g_guard;                    // touched by the mic thread only
static std::atomic<bool> g_guard_learned{false};   // ...which publishes its state here for the screen
static std::atomic<double> g_guard_leak{-200};
static std::atomic<bool> g_guard_relearn{false};   // set by the speakers thread: volume, mute or device changed
static std::atomic<double> g_out_recent_db{-200};  // loudest the PC played over the last ~200 ms
static SharedOut g_out;
static std::atomic<bool> g_publish{true};
static std::atomic<int> g_last_level{0}, g_last_src{0};
static std::atomic<uint64_t> g_last_tick{0};
static std::atomic<int> g_sent{0};

static void on_noise(Source& s, int level) {
    if (!g_publish || g_muted) return;
    g_last_level = level;
    g_last_src = s.id;
    g_last_tick = GetTickCount64();
    if (g_out.publish(level, s.id, s.rel_db.load())) g_sent++;
}

// The ID of the current default endpoint, to notice when Windows switches device.
static std::wstring default_id(EDataFlow flow) {
    std::wstring out;
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) {
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &dev))) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(dev->GetId(&id)) && id) { out = id; CoTaskMemFree(id); }
            dev->Release();
        }
        en->Release();
    }
    return out;
}

// Runs an initialised capture client until stopped, feeding the meter and detector. Returns when
// the program stops, the device stops working (unplugged), the watched process closes, or
// `keep_going` (asked every 2 seconds) says no.
static void pump(Source& s, IAudioClient* client, const WAVEFORMATEX* wf, HANDLE wake, HANDLE quit_when_signalled,
                 const std::function<bool()>& keep_going = nullptr) {
    IAudioCaptureClient* cap = nullptr;
    if (FAILED(client->GetService(__uuidof(IAudioCaptureClient), (void**)&cap))) {
        s.set_problem("could not open the capture stream");
        s.status = ST_ERROR;
        return;
    }
    if (FAILED(client->Start())) {
        s.set_problem("the capture stream would not start");
        s.status = ST_ERROR;
        cap->Release();
        return;
    }
    cis::Meter meter(wf->nSamplesPerSec);
    cis::Floor room(meter.block_ms());
    std::vector<float> mono;
    double recent[10];
    unsigned rpos = 0;
    for (double& r : recent) r = -200;
    s.status = ST_RUNNING;
    HANDLE waits[2] = {wake, quit_when_signalled};
    DWORD nwait = quit_when_signalled ? 2 : 1;
    uint64_t next_check = GetTickCount64() + 2000;
    bool broken = false;
    bool was_muted = false;
    while (g_running && !broken) {
        DWORD r = WaitForMultipleObjects(nwait, waits, FALSE, 200);
        if (r == WAIT_OBJECT_0 + 1) break;  // the process we listen to has closed
        if (keep_going && GetTickCount64() >= next_check) {
            next_check = GetTickCount64() + 2000;
            if (!keep_going()) break;
        }
        bool got_audio = false;
        UINT32 packet = 0;
        for (;;) {
            HRESULT hr = cap->GetNextPacketSize(&packet);
            if (FAILED(hr)) { broken = true; break; }   // unplugged or reset: reopen
            if (packet == 0) break;
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) { broken = true; break; }
            to_mono(data, frames, wf, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0, mono);
            cap->ReleaseBuffer(frames);
            got_audio = true;
            meter.push(mono.data(), mono.size(), [&](double db) {
                s.st_db = db;
                if (s.is_output) {
                    recent[rpos] = db;
                    rpos = (rpos + 1) % 10;
                    double m = -200;
                    for (double x : recent) m = std::max(m, x);
                    g_out_recent_db = m;
                    return;
                }
                double nn = s.new_normal.exchange(NAN);
                if (!std::isnan(nn)) s.det.set_normal(nn);
                if (s.recording) {
                    std::lock_guard<std::mutex> g(s.rec_m);
                    s.rec.push_back(db);
                }
                double heard = db;
                bool bled = false;
                if (s.guard) {
                    if (g_guard_relearn.exchange(false)) s.guard->relearn();
                    heard = s.guard->filter(db, g_out_recent_db.load());
                    bled = s.guard->suppressed();
                    s.suppressed = bled;
                    g_guard_learned = s.guard->learned();
                    g_guard_leak = s.guard->coupling();
                }
                // the bar on screen shows what the mic hears; only what counts as a noise is filtered
                double shown = heard;
                // Do not feed BleedGuard-suppressed blocks as -200 dB into Floor: 0.5 s of game
                // audio on speakers would push the 5th-percentile floor to -200 and break fan rejection.
                if (s.ignore_steady && !bled) {
                    heard = room.filter(heard, meter.last_block_db());
                    // worth a line on screen only when the steady noise would otherwise have counted
                    s.steady = room.ignoring() && s.det.relative_of(shown) >= s.det.bands().start_db[1];
                } else if (bled) {
                    s.steady = false;
                }
                if (g_muted && !s.recording) {
                    was_muted = true;
                    s.rel_db = s.det.relative_of(shown);
                    s.current = 0;
                    return;
                }
                if (was_muted) {
                    // Flush speech made while muted and any unmute beep tail from the meter/detector.
                    was_muted = false;
                    meter.reset();
                    s.det.reset();
                    s.rel_db = -200;
                    s.current = 0;
                    return;
                }
                int lv = s.det.update(heard, meter.block_ms(), [&](double level) { return meter.ms_above(level); });
                s.rel_db = s.det.relative_of(shown);
                s.current = s.det.current();
                if (lv) on_noise(s, lv);
            });
        }
        if (r == WAIT_TIMEOUT && !got_audio && !broken) {
            // nothing at all for 200 ms (a loopback stream sends nothing while nothing plays): that
            // is silence, and what was heard before it must not be averaged with what comes next
            meter.reset();
            s.st_db = -200;
            if (s.is_output) {
                for (double& x : recent) x = -200;
                g_out_recent_db = -200;
            } else {
                room.silence(10);   // 200 ms of nothing
                s.steady = false;
                s.det.update(-200, 200);
                s.rel_db = s.det.relative_db();
                s.current = s.det.current();
            }
        }
    }
    client->Stop();
    cap->Release();
}

// --- microphone ---------------------------------------------------------------------------------
static IMMDevice* find_capture_device(const std::wstring& want, std::string& name_out, bool* matched = nullptr) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    if (matched) *matched = false;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en)))
        return nullptr;
    if (!want.empty()) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))) {
            UINT n = 0;
            col->GetCount(&n);
            for (UINT i = 0; i < n && !dev; i++) {
                IMMDevice* d = nullptr;
                if (FAILED(col->Item(i, &d))) continue;
                IPropertyStore* ps = nullptr;
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
                    std::wstring nm = pv.pwszVal;
                    if (lower(nm).find(lower(want)) != std::wstring::npos) {
                        dev = d;
                        d = nullptr;
                        name_out = narrow(nm);
                        if (matched) *matched = true;
                    }
                }
                PropVariantClear(&pv);
                if (ps) ps->Release();
                if (d) d->Release();
            }
            col->Release();
        }
    }
    if (!dev && SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev))) {
        IPropertyStore* ps = nullptr;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
            name_out = narrow(pv.pwszVal);
        PropVariantClear(&pv);
        if (ps) ps->Release();
        if (!want.empty()) name_out += " (no device matched '" + narrow(want) + "', using the default)";
    }
    en->Release();
    return dev;
}

static void mic_thread(std::wstring want) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Source& s = g_mic;
    while (g_running) {
        s.status = ST_STARTING;
        std::string name;
        bool matched = false;
        IMMDevice* dev = find_capture_device(want, name, &matched);
        if (!dev) {
            s.set_label("no microphone found");
            s.status = ST_WAITING;
            for (int i = 0; i < 25 && g_running; i++) Sleep(200);
            continue;
        }
        s.set_label(name);
        LPWSTR idp = nullptr;
        std::wstring opened;
        if (SUCCEEDED(dev->GetId(&idp)) && idp) { opened = idp; CoTaskMemFree(idp); }
        IAudioClient* client = nullptr;
        WAVEFORMATEX* wf = nullptr;
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
        if (SUCCEEDED(hr)) hr = client->GetMixFormat(&wf);
        if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, wf, nullptr);
        if (SUCCEEDED(hr)) hr = client->SetEventHandle(ev);
        if (SUCCEEDED(hr)) {
            s.set_problem("");
            pump(s, client, wf, ev, nullptr, [&]() {
                // the default mic follows Windows' choice; a mic chosen by name stays put, and if it
                // was missing (so the default is standing in) it is taken up again when it comes back
                if (want.empty()) {
                    std::wstring now_id = default_id(eCapture);
                    return now_id.empty() || now_id == opened;
                }
                if (matched) return true;
                std::string n2;
                bool back = false;
                IMMDevice* d2 = find_capture_device(want, n2, &back);
                if (d2) d2->Release();
                return !back;
            });
        } else {
            char b[96];
            snprintf(b, sizeof b, "microphone would not open (0x%08lx). Check Windows' microphone privacy setting.", (unsigned long)hr);
            s.set_problem(b);
            s.status = ST_ERROR;
        }
        if (wf) CoTaskMemFree(wf);
        if (client) client->Release();
        dev->Release();
        CloseHandle(ev);
        for (int i = 0; i < 3 && g_running; i++) Sleep(200);  // switched, unplugged or failed: open again shortly
    }
    s.status = ST_OFF;
    CoUninitialize();
}

// --- what the PC plays (for the bleed guard) -------------------------------------------------
static void speakers_thread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Source& s = g_speakers;
    s.is_output = true;
    std::wstring last_opened;
    while (g_running) {
        s.status = ST_STARTING;
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) {
            en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
            en->Release();
        }
        if (dev) {
            LPWSTR idp = nullptr;
            std::wstring opened;
            if (SUCCEEDED(dev->GetId(&idp)) && idp) { opened = idp; CoTaskMemFree(idp); }
            // headphones <-> speakers: whatever was learned about the leak no longer holds
            if (!last_opened.empty() && opened != last_opened) g_guard_relearn = true;
            last_opened = opened;
            IAudioEndpointVolume* vol = nullptr;
            float vol_db = 0;
            BOOL vol_mute = FALSE;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&vol))) {
                vol->GetMasterVolumeLevel(&vol_db);
                vol->GetMute(&vol_mute);
            }
            IAudioClient* client = nullptr;
            WAVEFORMATEX* wf = nullptr;
            HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
            if (SUCCEEDED(hr)) hr = client->GetMixFormat(&wf);
            if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, wf, nullptr);
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(ev);
            if (SUCCEEDED(hr)) {
                pump(s, client, wf, ev, nullptr, [&]() {
                    if (vol) {   // the volume knob changes how much reaches the mic
                        float db = vol_db;
                        BOOL mute = vol_mute;
                        if (SUCCEEDED(vol->GetMasterVolumeLevel(&db)) && SUCCEEDED(vol->GetMute(&mute)) &&
                            (std::fabs(db - vol_db) >= 0.5f || mute != vol_mute)) {
                            vol_db = db;
                            vol_mute = mute;
                            g_guard_relearn = true;
                        }
                    }
                    std::wstring now_id = default_id(eRender);
                    return now_id.empty() || now_id == opened;   // follows headphones <-> speakers
                });
            } else {
                s.status = ST_ERROR;
            }
            if (wf) CoTaskMemFree(wf);
            if (client) client->Release();
            if (vol) vol->Release();
            dev->Release();
            CloseHandle(ev);
        }
        g_out_recent_db = -200;
        for (int i = 0; i < 3 && g_running; i++) Sleep(200);
    }
    s.status = ST_OFF;
    CoUninitialize();
}

// --- Discord ------------------------------------------------------------------------------------
static bool is_discord_name(const wchar_t* exe) {
    std::wstring n = lower(exe);
    return n == L"discord.exe" || n == L"discordptb.exe" || n == L"discordcanary.exe";
}

// The Discord process at the top of its own process tree (its voice audio comes from a child).
// That is the oldest one. Parent ids alone are not safe: Discord's launcher exits, and Windows can
// hand its id to one of Discord's own children later.
static DWORD find_discord_root() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    std::vector<std::pair<DWORD, DWORD>> procs;  // pid, parent
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (is_discord_name(pe.szExeFile)) procs.push_back({pe.th32ProcessID, pe.th32ParentProcessID});
    CloseHandle(snap);
    DWORD oldest = 0;
    ULONGLONG oldest_time = ~0ull;
    for (auto& p : procs) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.first);
        if (!h) continue;
        FILETIME c, e, k, u;
        if (GetProcessTimes(h, &c, &e, &k, &u)) {
            ULONGLONG t = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
            if (t < oldest_time) { oldest_time = t; oldest = p.first; }
        }
        CloseHandle(h);
    }
    if (oldest) return oldest;
    for (auto& p : procs) {   // start times unavailable: fall back to the one whose parent is not Discord
        bool parent_is_discord = false;
        for (auto& q : procs) if (q.first == p.second) parent_is_discord = true;
        if (!parent_is_discord) return p.first;
    }
    return procs.empty() ? 0 : procs[0].first;
}

// Heap-allocated and reference-counted: if activation ever outlives our wait, the late callback
// still has a live object to write to.
class ActivateHandler final : public IActivateAudioInterfaceCompletionHandler {
public:
    virtual ~ActivateHandler() {}
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT result = E_FAIL;
    IAudioClient* client = nullptr;
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&ref_);
        if (n == 0) {
            if (client) client->Release();
            CloseHandle(done);
            delete this;
        }
        return n;
    }
    IAudioClient* take_client() { IAudioClient* c = client; client = nullptr; return c; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IActivateAudioInterfaceCompletionHandler) || IsEqualIID(riid, CIS_IID_IAgileObject)) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        IUnknown* unk = nullptr;
        HRESULT hr = E_FAIL;
        if (SUCCEEDED(op->GetActivateResult(&hr, &unk)) && SUCCEEDED(hr) && unk) {
            hr = unk->QueryInterface(__uuidof(IAudioClient), (void**)&client);
            unk->Release();
        }
        result = hr;
        SetEvent(done);
        return S_OK;
    }
private:
    LONG ref_ = 1;
};

static void discord_thread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Source& s = g_discord;
    int unsupported_strikes = 0;
    while (g_running) {
        s.status = ST_STARTING;
        DWORD pid = find_discord_root();
        if (!pid) {
            s.set_label("Discord is not running");
            s.status = ST_WAITING;
            s.st_db = -200;
            s.current = 0;
            for (int i = 0; i < 25 && g_running; i++) Sleep(200);
            continue;
        }
        char lb[64];
        snprintf(lb, sizeof lb, "Discord (process %lu)", (unsigned long)pid);
        s.set_label(lb);

        CIS_ACTIVATION_PARAMS ap = {};
        ap.ActivationType = CIS_ACTIVATION_PROCESS_LOOPBACK;
        ap.ProcessLoopbackParams.TargetProcessId = pid;
        ap.ProcessLoopbackParams.ProcessLoopbackMode = CIS_LOOPBACK_INCLUDE_TREE;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof ap;
        pv.blob.pBlobData = (BYTE*)&ap;

        ActivateHandler* handler = new ActivateHandler();
        IActivateAudioInterfaceAsyncOperation* op = nullptr;
        IAudioClient* client = nullptr;
        HRESULT hr = ActivateAudioInterfaceAsync(PROCESS_LOOPBACK_DEVICE, __uuidof(IAudioClient), &pv, handler, &op);
        if (SUCCEEDED(hr)) {
            if (WaitForSingleObject(handler->done, 5000) != WAIT_OBJECT_0) hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
            else { hr = handler->result; client = handler->take_client(); }
        }
        if (op) op->Release();
        handler->Release();

        // process loopback does not report a mix format: ask for 48 kHz stereo 16-bit and let Windows convert
        WAVEFORMATEX wf = {};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = 48000;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = wf.nChannels * wf.wBitsPerSample / 8;
        wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (SUCCEEDED(hr) && client)
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                    200000, 0, &wf, nullptr);
        if (SUCCEEDED(hr) && client) hr = client->SetEventHandle(ev);
        bool unsupported = false;
        if (SUCCEEDED(hr) && client) {
            unsupported_strikes = 0;
            s.set_problem("");
            // returns when Discord closes, or when it has restarted itself under a new process (updates do that)
            pump(s, client, &wf, ev, proc, [&]() { return find_discord_root() == pid; });
        } else {
            char b[128];
            snprintf(b, sizeof b, "could not listen to Discord (0x%08lx). This needs Windows 11 (build 20348 or later).", (unsigned long)hr);
            s.set_problem(b);
            s.status = ST_ERROR;
            unsupported = !client && (hr == E_NOINTERFACE || hr == E_NOTIMPL || hr == E_INVALIDARG ||
                                      hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
        }
        if (client) client->Release();
        if (proc) CloseHandle(proc);
        CloseHandle(ev);
        if (unsupported) {
            if (++unsupported_strikes >= 3) {
                // Repeated OS-unsupported errors: stop retrying instead of flashing every 2 s.
                CoUninitialize();
                return;
            }
            int wait_steps = 10 << (unsupported_strikes - 1);  // 2 s, then 4 s
            for (int i = 0; i < wait_steps && g_running; i++) Sleep(200);
            continue;
        }
        unsupported_strikes = 0;
        for (int i = 0; i < 10 && g_running; i++) Sleep(200);
    }
    s.status = ST_OFF;
    CoUninitialize();
}

// ------------------------------------------------------------------------------------------------
// settings
// ------------------------------------------------------------------------------------------------
static std::vector<std::string> g_notes;   // what to tell the user about listener.ini when starting

static cis::Bands load_bands(const wchar_t* sec) {
    cis::Bands b, def;
    b.start_db[1] = ini_num(L"levels", L"soft", def.start_db[1]);
    b.start_db[2] = ini_num(L"levels", L"talking", def.start_db[2]);
    b.start_db[3] = ini_num(L"levels", L"loud", def.start_db[3]);
    b.start_db[4] = ini_num(L"levels", L"shout", def.start_db[4]);
    bool ok = true;
    for (int k = 1; k < cis::LEVELS; k++) {
        if (b.start_db[k] < -40 || b.start_db[k] > 40) ok = false;
        if (k > 1 && b.start_db[k] < b.start_db[k - 1] + 1) ok = false;
    }
    if (!ok) {
        for (int k = 1; k < cis::LEVELS; k++) b.start_db[k] = def.start_db[k];
        static bool said = false;
        if (!said) g_notes.push_back("[levels] in listener.ini must rise from soft to shout, each at least 1 dB above the last: using the built-in levels.");
        said = true;
    }
    b.repeat_ms = clampd(ini_num(L"levels", L"repeat_ms", def.repeat_ms), 250, 10000);
    if (ini_num(sec, L"ignore_clicks", 1) == 0)
        for (double& ms : b.present_ms) ms = 0;
    return b;
}

static void load_source(Source& s, const wchar_t* sec, double default_normal) {
    s.enabled = ini_num(sec, L"enabled", 1) != 0;
    s.det = cis::Detector(clampd(ini_num(sec, L"normal_db", default_normal), -70, 0), load_bands(sec));
    s.det.set_offset(-clampd(ini_num(sec, L"sensitivity_db", 0), -20, 20));  // + in the file = more sensitive
    s.ignore_steady = ini_num(sec, L"ignore_steady", 1) != 0;
}

static bool calibrated(const wchar_t* sec) { return ini_num(sec, L"calibrated", 0) != 0; }

// "Ctrl+Alt+M", "Ctrl+Shift+F9", "ScrollLock", "none". Returns false if it can't be read.
static bool parse_hotkey(std::wstring text, UINT* mods, UINT* vk) {
    *mods = 0;
    *vk = 0;
    text = lower(text);
    std::vector<std::wstring> parts;
    size_t from = 0;
    for (;;) {
        size_t plus = text.find(L'+', from);
        std::wstring t = text.substr(from, plus == std::wstring::npos ? plus : plus - from);
        while (!t.empty() && t.front() == L' ') t.erase(t.begin());
        while (!t.empty() && t.back() == L' ') t.pop_back();
        parts.push_back(t);
        if (plus == std::wstring::npos) break;
        from = plus + 1;
    }
    for (size_t i = 0; i < parts.size(); i++) {
        const std::wstring& t = parts[i];
        bool last = i + 1 == parts.size();
        if (!last) {
            if (t == L"ctrl" || t == L"control") *mods |= MOD_CONTROL;
            else if (t == L"alt") *mods |= MOD_ALT;
            else if (t == L"shift") *mods |= MOD_SHIFT;
            else if (t == L"win") *mods |= MOD_WIN;
            else return false;
            continue;
        }
        if (t.size() == 1 && ((t[0] >= L'a' && t[0] <= L'z') || (t[0] >= L'0' && t[0] <= L'9'))) *vk = (UINT)towupper(t[0]);
        else if (t.size() >= 2 && t[0] == L'f' && _wtoi(t.c_str() + 1) >= 1 && _wtoi(t.c_str() + 1) <= 24) *vk = VK_F1 + _wtoi(t.c_str() + 1) - 1;
        else if (t == L"scrolllock") *vk = VK_SCROLL;
        else if (t == L"pause") *vk = VK_PAUSE;
        else if (t == L"insert") *vk = VK_INSERT;
        else if (t == L"home") *vk = VK_HOME;
        else if (t == L"end") *vk = VK_END;
        else if (t == L"pageup") *vk = VK_PRIOR;
        else if (t == L"pagedown") *vk = VK_NEXT;
        else return false;
    }
    return *vk != 0;
}

// ------------------------------------------------------------------------------------------------
// console output
// ------------------------------------------------------------------------------------------------
static HANDLE g_con = nullptr;
static std::string g_hotkey_text = "Ctrl+Alt+M";
static bool g_hotkey_on = false;

// Approximate terminal column width of a Unicode code point (East Asian / CJK / emoji = 2).
static int cp_width(uint32_t cp) {
    if (cp >= 0x1100 && (cp <= 0x115F || cp == 0x2329 || cp == 0x232A ||
        (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE10 && cp <= 0xFE19) || (cp >= 0xFE30 && cp <= 0xFE6F) ||
        (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) ||
        (cp >= 0x1F300 && cp <= 0x1FAFF) || (cp >= 0x20000 && cp <= 0x3FFFD)))
        return 2;
    return 1;
}

// Cut or pad UTF-8 text to exactly `cols` terminal columns, never splitting a code point.
static std::string fit(const std::string& t, int cols) {
    std::string o;
    int n = 0;
    for (size_t i = 0; i < t.size() && n < cols;) {
        unsigned char c = (unsigned char)t[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + len > t.size()) break;
        uint32_t cp = c;
        if (len == 2) cp = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)t[i + 1] & 0x3F);
        else if (len == 3) cp = ((uint32_t)(c & 0x0F) << 12) | (((unsigned char)t[i + 1] & 0x3F) << 6) | ((unsigned char)t[i + 2] & 0x3F);
        else if (len == 4) cp = ((uint32_t)(c & 0x07) << 18) | (((unsigned char)t[i + 1] & 0x3F) << 12) | (((unsigned char)t[i + 2] & 0x3F) << 6) | ((unsigned char)t[i + 3] & 0x3F);
        int w = cp_width(cp);
        if (n + w > cols) break;
        o.append(t, i, len);
        i += len;
        n += w;
    }
    o.append((size_t)(cols - n), ' ');
    return o;
}

// The level against your normal voice, from 30 dB under it to 24 dB over, with a mark where each
// noise level starts (soft, talking, loud, shout from left to right).
static void bar(char* out, int width, double rel, const cis::Bands& bands) {
    int fill = (int)((rel + 30.0) / 54.0 * width);
    if (fill < 0) fill = 0;
    if (fill > width) fill = width;
    for (int i = 0; i < width; i++) out[i] = i < fill ? '#' : '.';
    for (int k = 1; k < cis::LEVELS; k++) {
        int at = (int)((bands.start_db[k] + 30.0) / 54.0 * width);
        if (at >= 0 && at < width && out[at] == '.') out[at] = '|';
    }
    out[width] = 0;
}

static void draw() {
    static int last_lines = 0;
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(g_con, &info)) {
        // not a console (output redirected): one plain line a second instead of a redrawn screen
        static uint64_t next = 0;
        if (GetTickCount64() < next) return;
        next = GetTickCount64() + 1000;
        printf("mic %+6.1f %-8s discord %+6.1f %-8s hook %d sent %d used %d%s\n", g_mic.rel_db.load() > -99 ? g_mic.rel_db.load() : -99.0,
               cis::level_name(g_mic.current), g_discord.rel_db.load() > -99 ? g_discord.rel_db.load() : -99.0,
               cis::level_name(g_discord.current), g_out.hook_state(), g_sent.load(), g_out.hook_heard(), g_muted ? " MUTED" : "");
        fflush(stdout);
        return;
    }
    // Every line is cut or padded to the same width, one less than the visible window: a shorter
    // line would leave old text behind, a longer one would wrap and break the redraw.
    int win_w = info.srWindow.Right - info.srWindow.Left + 1;
    int avail = (win_w > 0 ? std::min(win_w, (int)info.dwSize.X) : (int)info.dwSize.X) - 1;
    int cols = avail > 78 ? 78 : (avail < 10 ? 10 : avail);
    int bar_w = cols >= 70 ? 36 : (cols >= 44 ? 14 : 8);
    COORD home = {0, (SHORT)std::max(0, info.dwCursorPosition.Y - last_lines)};
    SetConsoleCursorPosition(g_con, home);
    std::string o;
    int lines = 0;
    auto put = [&](const std::string& text) { o += fit(text, cols); o += '\n'; lines++; };
    char t[320];
    if (g_muted) snprintf(t, sizeof t, "Claude is Listening %s  ** MUTED: the alien hears nothing **", CIS_VERSION);
    else if (g_hotkey_on) snprintf(t, sizeof t, "Claude is Listening %s  %s mutes, Ctrl+C quits", CIS_VERSION, g_hotkey_text.c_str());
    else snprintf(t, sizeof t, "Claude is Listening %s  Ctrl+C quits", CIS_VERSION);
    put(t);
    int hs = g_out.hook_state();
    put(hs == 0 ? "  game hook: not running (is the game started, with the hook installed?)"
        : hs == 1 ? "  game hook: ready (the alien isn't active in the game right now)"
                  : "  game hook: listening, the alien can hear you");
    Source* list[2] = {&g_mic, &g_discord};
    for (Source* s : list) {
        char b[40];
        std::string lbl = s->get_label(), prob = s->get_problem();
        if (!s->enabled) {
            snprintf(t, sizeof t, "  %-8s off (see listener.ini)", s->name);
        } else if (s->status == ST_RUNNING) {
            double rel = s->rel_db;
            bar(b, bar_w, rel, s->det.bands());   // the bands never change once the threads are running
            int cur = s->current;
            snprintf(t, sizeof t, "  %-8s %s %+6.1f  %s", s->name, b, rel > -99 ? rel : -99.0, cur ? cis::level_game_name(cur) : "");
        } else {
            snprintf(t, sizeof t, "  %-8s %s", s->name, (prob.empty() ? lbl : prob).c_str());
        }
        put(t);
        std::string under = s->status == ST_RUNNING ? lbl : std::string();
        if (s->status == ST_RUNNING && s == &g_mic) {
            // a muted or switched-off mic sends exact silence, which a room never is: say so
            static uint64_t silent_since = 0;
            if (s->st_db.load() < -85) { if (!silent_since) silent_since = GetTickCount64(); }
            else silent_since = 0;
            if (silent_since && GetTickCount64() - silent_since > 5000) under = "the microphone is sending silence: is it muted or switched off?";
        }
        if (s->status == ST_RUNNING && s->steady) under = "a steady background noise is being left out (" + lbl + ")";
        put("           " + under);
    }
    put("           marks on the bars: soft, talking, loud, shout");
    if (g_mic.guard) {
        double leak = g_guard_leak;
        if (g_speakers.status != ST_RUNNING) put("  speaker guard: not measuring the PC's output");
        else if (!g_guard_learned) put("  speaker guard: learning how much of the PC's sound reaches the mic");
        else if (leak <= -35) put("  speaker guard: the mic barely hears the PC (headphones)");
        else {
            snprintf(t, sizeof t, "  speaker guard: the mic hears the PC %.0f dB down%s", -leak, g_mic.suppressed ? " (ignoring it right now)" : "");
            put(t);
        }
    }
    uint64_t when = g_last_tick;
    if (when) {
        snprintf(t, sizeof t, "  last: %s from %s, %llus ago. Sent %d, game used %d", cis::level_name(g_last_level),
                 g_last_src == CIS_SRC_MIC ? "your mic" : "Discord", (unsigned long long)((GetTickCount64() - when) / 1000),
                 g_sent.load(), g_out.hook_heard());
        put(t);
    } else {
        put("  no noise yet");
    }
    DWORD w;
    WriteConsoleA(g_con, o.c_str(), (DWORD)o.size(), &w, nullptr);
    last_lines = lines;
}

static HANDLE g_finished = nullptr;
static BOOL WINAPI on_ctrl(DWORD type) {
    g_running = false;
    // When the window is closed (or at logoff), Windows ends the program the moment this returns:
    // give the main thread a little time to stop the audio and save first.
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && g_finished) WaitForSingleObject(g_finished, 3000);
    return TRUE;
}

// ------------------------------------------------------------------------------------------------
// modes
// ------------------------------------------------------------------------------------------------
static void list_devices() {
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) return;
    std::wstring def = default_id(eCapture);
    IMMDeviceCollection* col = nullptr;
    printf("Microphones (put part of a name in listener.ini, [mic] device=):\n");
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))) {
        UINT n = 0;
        col->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            IMMDevice* d = nullptr;
            if (FAILED(col->Item(i, &d))) continue;
            LPWSTR id = nullptr;
            d->GetId(&id);
            IPropertyStore* ps = nullptr;
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
                printf("  %s%s\n", narrow(pv.pwszVal).c_str(), (id && def == id) ? "   (default)" : "");
            PropVariantClear(&pv);
            if (ps) ps->Release();
            if (id) CoTaskMemFree(id);
            d->Release();
        }
        col->Release();
    }
    en->Release();
    DWORD pid = find_discord_root();
    if (pid) printf("Discord: running (process %lu)\n", (unsigned long)pid);
    else printf("Discord: not running\n");
}

static bool wait_running(Source& s, int ms) {
    for (int t = 0; t < ms && g_running; t += 100) {
        if (s.status == ST_RUNNING) return true;
        Sleep(100);
    }
    return s.status == ST_RUNNING;
}

static std::vector<double> record(Source& s, int seconds, const char* what) {
    {
        std::lock_guard<std::mutex> g(s.rec_m);
        s.rec.clear();
    }
    s.recording = true;
    for (int i = seconds; i > 0 && g_running; i--) {
        printf("\r  %s ... %d  ", what, i);
        fflush(stdout);
        Sleep(1000);
    }
    s.recording = false;
    printf("\r  %s ... done   \n", what);
    std::lock_guard<std::mutex> g(s.rec_m);
    return s.rec;
}

static bool save_number(const wchar_t* sec, const wchar_t* key, double value) {
    wchar_t v[32];
    swprintf(v, 32, L"%.1f", value);
    return ini_set(sec, key, v);
}

// Wait for Enter without blocking Ctrl+C or window close (unlike raw getchar()).
static bool wait_for_enter() {
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (hin && hin != INVALID_HANDLE_VALUE && GetConsoleMode(hin, &mode)) {
        FlushConsoleInputBuffer(hin);
        while (g_running) {
            if (WaitForSingleObject(hin, 100) != WAIT_OBJECT_0) continue;
            INPUT_RECORD rec;
            DWORD n = 0;
            if (!ReadConsoleInputW(hin, &rec, 1, &n) || !n) continue;
            if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown &&
                rec.Event.KeyEvent.wVirtualKeyCode == VK_RETURN) {
                printf("\n");
                return true;
            }
        }
        return false;
    }
    int ch = getchar();
    return g_running && ch != EOF;
}

static int calibrate_source(Source& s, const wchar_t* sec) {
    bool is_mic = s.id == CIS_SRC_MIC;
    printf("\nCalibrating %s.\n", is_mic ? "your microphone" : "Discord");
    if (!wait_running(s, 8000)) {
        printf("  %s is not available: %s\n", s.name, (s.get_problem().empty() ? s.get_label() : s.get_problem()).c_str());
        return 1;
    }
    printf("  Using: %s\n", s.get_label().c_str());
    bool saved;
    if (is_mic) {
        printf("  Step 1: stay quiet for 4 seconds (the room is measured).\n  Press Enter when ready.");
        fflush(stdout);
        if (!wait_for_enter()) { printf("\n  Stopped: nothing saved.\n"); return 1; }
        auto quiet = record(s, 4, "quiet");
        if (!g_running) { printf("  Stopped: nothing saved.\n"); return 1; }
        printf("  Step 2: read this aloud at your NORMAL speaking volume, as if to someone across a table:\n"
               "    \"Sevastopol station, this is Ripley. I'm in the medical wing and I can hear something in the vents.\"\n"
               "  Press Enter, then start reading.");
        fflush(stdout);
        if (!wait_for_enter()) { printf("\n  Stopped: nothing saved.\n"); return 1; }
        auto talk = record(s, 7, "talking");
        if (!g_running) { printf("  Stopped: nothing saved.\n"); return 1; }
        cis::Calibration c = cis::calibrate(quiet, talk);
        if (!c.ok) { printf("  Not saved: %s\n", c.problem); return 1; }
        printf("  Room: %.1f dB. Your normal voice: %.1f dB (%.0f dB above the room).\n", c.room_db, c.normal_db, c.normal_db - c.room_db);
        if (*c.problem) printf("  Note: %s\n", c.problem);
        saved = save_number(sec, L"normal_db", c.normal_db) && save_number(sec, L"room_db", c.room_db) && ini_set(sec, L"calibrated", L"1");
    } else {
        printf("  Join a voice call and ask someone to talk at their normal volume for 10 seconds.\n"
               "  Keep Discord's volume for them where you normally have it. Press Enter when they start.");
        fflush(stdout);
        if (!wait_for_enter()) { printf("\n  Stopped: nothing saved.\n"); return 1; }
        auto talk = record(s, 10, "listening");
        if (!g_running) { printf("  Stopped: nothing saved.\n"); return 1; }
        std::vector<double> voiced;
        for (double d : talk) if (d > -70) voiced.push_back(d);
        if (voiced.size() < 50) { printf("  Not saved: nobody was heard on Discord.\n"); return 1; }
        double normal = cis::percentile(voiced, 0.5);
        printf("  Their normal voice through Discord: %.1f dB.\n", normal);
        saved = save_number(sec, L"normal_db", normal) && ini_set(sec, L"calibrated", L"1");
    }
    if (!saved) {
        printf("  Could not write listener.ini next to the program (is the folder read-only?). Nothing was saved.\n");
        return 1;
    }
    printf("  Saved to listener.ini. Calibrate again if you move the mic or change its gain.\n");
    return 0;
}

static int run_test(int seconds) {
    printf("Levels only, for %d seconds. Nothing is sent to the game.\n", seconds);
    for (int i = 0; i < seconds * 2 && g_running; i++) {
        Sleep(500);
        if (g_mic.guard)
            printf("%5.1fs %-8s %6.1f dBFS  leak %s\n", (i + 1) / 2.0, "PC OUT", g_out_recent_db.load() > -199 ? g_out_recent_db.load() : -199.0,
                   g_guard_learned ? "learned" : "learning");
        Source* list[2] = {&g_mic, &g_discord};
        for (Source* s : list) {
            if (!s->enabled) continue;
            if (s->status == ST_RUNNING)
                printf("%5.1fs %-8s %6.1f dBFS  %+6.1f vs normal  %-8s%s\n", (i + 1) / 2.0, s->name, s->st_db.load() > -199 ? s->st_db.load() : -199.0,
                       s->rel_db.load() > -99 ? s->rel_db.load() : -99.0, cis::level_name(s->current),
                       s->suppressed ? "  (speaker sound, ignored)" : "");
            else
                printf("%5.1fs %-8s %s\n", (i + 1) / 2.0, s->name, (s->get_problem().empty() ? s->get_label() : s->get_problem()).c_str());
        }
    }
    return 0;
}

static void usage() {
    printf("Claude is Listening %s\n\n"
           "  ClaudeIsListening.exe                run (calibrates your mic first if it hasn't been)\n"
           "  ClaudeIsListening.exe --calibrate    calibrate the microphone again\n"
           "  ClaudeIsListening.exe --calibrate-discord\n"
           "  ClaudeIsListening.exe --devices      list microphones and whether Discord is running\n"
           "  ClaudeIsListening.exe --test 10      show levels for 10 seconds, sending nothing\n\n"
           "While it runs, the mute key (Ctrl+Alt+M unless listener.ini says otherwise) stops the alien hearing you.\n"
           "Settings are in listener.ini next to this program. Audio is measured, never recorded.\n", CIS_VERSION);
}

static void save_leak() {
    static double saved = -1000;
    double leak = g_guard_leak;
    if (g_mic.guard && g_guard_learned && std::fabs(leak - saved) >= 1.0 && save_number(L"mic", L"speaker_leak_db", leak)) saved = leak;
}

static void toggle_mute(bool beep) {
    if (!g_muted) {
        g_muted = true;
        if (beep) Beep(440, 120);            // low: muted
    } else {
        if (beep) { Beep(880, 120); Sleep(300); }  // high, and let it die away before listening again
        g_muted = false;
    }
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    g_con = GetStdHandle(STD_OUTPUT_HANDLE);
    g_finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::wstring mode = argc > 1 ? argv[1] : L"";
    if (mode == L"--help" || mode == L"-h" || mode == L"/?") { usage(); return 0; }
    if (mode == L"--devices") { list_devices(); return 0; }
    bool calib_mic = mode == L"--calibrate", calib_discord = mode == L"--calibrate-discord";
    bool test = mode == L"--test";
    if (!mode.empty() && !calib_mic && !calib_discord && !test) {
        printf("Unknown option: %s\n\n", narrow(mode).c_str());
        usage();
        return 2;
    }

    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\ClaudeIsListening.Running");
    if (!single || GetLastError() == ERROR_ALREADY_EXISTS) {
        printf("Claude is Listening is already running.\n");
        return 1;
    }

    ensure_ini();
    load_source(g_mic, L"mic", -26);
    load_source(g_discord, L"discord", -24);
    std::wstring want = ini_get(L"mic", L"device", L"");
    if (ini_num(L"mic", L"speaker_guard", 1) != 0) {
        g_guard.margin_db = clampd(ini_num(L"mic", L"speaker_guard_margin_db", g_guard.margin_db), 0, 30);
        g_guard.preset(ini_num(L"mic", L"speaker_leak_db", -200));
        g_guard_learned = g_guard.learned();
        g_guard_leak = g_guard.coupling();
        g_mic.guard = &g_guard;
    }
    UINT hk_mods = 0, hk_vk = 0;
    std::wstring hk = ini_get(L"general", L"mute_hotkey", L"Ctrl+Alt+M");
    bool hk_wanted = lower(hk) != L"none" && lower(hk) != L"off" && !hk.empty();
    if (hk_wanted && !parse_hotkey(hk, &hk_mods, &hk_vk)) {
        g_notes.push_back("mute_hotkey in listener.ini can't be read (" + narrow(hk) + "): using Ctrl+Alt+M.");
        hk = L"Ctrl+Alt+M";
        parse_hotkey(hk, &hk_mods, &hk_vk);
    }
    g_hotkey_text = narrow(hk);
    bool beep = ini_num(L"general", L"mute_beep", 1) != 0;

    if (calib_mic) g_discord.enabled = false;
    if (calib_discord) g_mic.enabled = false;
    if (test || calib_mic || calib_discord) g_publish = false;
    if (g_mic.enabled && g_mic.guard) g_speakers.th = std::thread(speakers_thread);
    if (g_mic.enabled) g_mic.th = std::thread(mic_thread, want);
    if (g_discord.enabled) g_discord.th = std::thread(discord_thread);

    int rc = 0;
    if (calib_mic) rc = calibrate_source(g_mic, L"mic");
    else if (calib_discord) rc = calibrate_source(g_discord, L"discord");
    else if (test) {
        int secs = argc > 2 ? _wtoi(argv[2]) : 10;
        rc = run_test(secs < 1 ? 10 : secs > 600 ? 600 : secs);
    } else {
        for (const std::string& n : g_notes) printf("Note: %s\n", n.c_str());
        if (g_mic.enabled && !calibrated(L"mic")) {
            g_publish = false;
            printf("Your microphone hasn't been calibrated yet, so the alien doesn't know how loud your normal voice is.\n");
            if (calibrate_source(g_mic, L"mic") == 0) g_mic.new_normal = clampd(ini_num(L"mic", L"normal_db", -26), -70, 0);
            else if (g_running) printf("Carrying on with a typical setting. Run with --calibrate later.\n");
            g_publish = true;
        }
        if (g_running && g_discord.enabled && !calibrated(L"discord"))
            printf("Discord uses a typical voice level until you run --calibrate-discord.\n");
        if (!g_running) {
            // stopped during calibration
        } else if (!g_out.open()) {
            printf("Could not create the link to the game hook.\n");
            rc = 1;
        } else {
            if (hk_wanted) {
                g_hotkey_on = RegisterHotKey(nullptr, 1, hk_mods | MOD_NOREPEAT, hk_vk) != 0;
                if (!g_hotkey_on) printf("%s is taken by another program, so the mute key is unavailable. Change mute_hotkey in listener.ini.\n", g_hotkey_text.c_str());
            }
            printf("\n");
            CONSOLE_CURSOR_INFO ci = {1, FALSE};
            SetConsoleCursorInfo(g_con, &ci);
            uint64_t next_save = GetTickCount64() + 60000;
            while (g_running) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
                    if (m.message == WM_HOTKEY) toggle_mute(beep);
                g_out.beat(g_muted);
                draw();
                if (GetTickCount64() >= next_save) {   // in case the program is ended without a chance to save
                    next_save = GetTickCount64() + 60000;
                    save_leak();
                }
                Sleep(100);
            }
            if (g_hotkey_on) UnregisterHotKey(nullptr, 1);
            ci.bVisible = TRUE;
            SetConsoleCursorInfo(g_con, &ci);
        }
    }
    g_running = false;
    if (g_speakers.th.joinable()) g_speakers.th.join();
    if (g_mic.th.joinable()) g_mic.th.join();
    if (!calib_mic && !calib_discord && !test) save_leak();  // so the guard starts from it next time
    if (g_discord.th.joinable()) g_discord.th.join();
    if (single) CloseHandle(single);
    CoUninitialize();
    SetEvent(g_finished);   // intentionally not closed: on_ctrl may still wait on it during exit
    return rc;
}
