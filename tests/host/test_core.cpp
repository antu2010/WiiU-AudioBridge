// Host tests for the AudioBridge core: registry/ownership, mixer, resampling, ducking, mic fan-out, memory
// accounting, lifecycle and a threaded stress run. Build with run_tests.sh (also under ASan/UBSan/TSan).
#include <atomic>
#include <thread>
#include <vector>

#include "../../core/ab_core.h"
#include "check.h"

using namespace ab;

// ---- helpers --------------------------------------------------------------------------------------------------

static AB_StreamConfig cfgOf(uint32_t rate, uint32_t ch, uint32_t kind = AB_STREAM_MUSIC) {
    AB_StreamConfig c;
    AB_StreamConfig_Default(&c);
    c.sample_rate = rate;
    c.channels = ch;
    c.kind = kind;
    c.prebuffer_ms = 20;
    return c;
}

struct Out { std::vector<int16_t> tv, drc; };
// renders `frames` frames in chunks of `chunk`, collecting both buses
static Out renderN(Engine &e, uint32_t frames, uint32_t chunk = 240) {
    Out o;
    std::vector<int16_t> a(chunk * 2), b(chunk * 2);
    while (frames) {
        const uint32_t n = frames < chunk ? frames : chunk;
        e.render(a.data(), b.data(), n);
        o.tv.insert(o.tv.end(), a.begin(), a.begin() + n * 2);
        o.drc.insert(o.drc.end(), b.begin(), b.begin() + n * 2);
        frames -= n;
    }
    return o;
}
static std::vector<int16_t> dc(uint32_t frames, uint32_t ch, int16_t v) { return std::vector<int16_t>((size_t)frames * ch, v); }

struct FakeMic : IMicBackend {
    int starts = 0, stops = 0;
    AB_Result startResult = AB_OK;
    uint32_t next = 0;
    uint32_t perPoll = 100;
    bool running = false;
    AB_Result start() override { starts++; if (startResult < 0) return startResult; running = true; return AB_OK; }
    void stop() override { stops++; running = false; }
    uint32_t poll(int16_t *dst, uint32_t max) override {
        if (!running) return 0;
        uint32_t n = perPoll < max ? perPoll : max;
        for (uint32_t i = 0; i < n; i++) dst[i] = (int16_t)(next++ & 0x7FFF);
        return n;
    }
    uint32_t sampleRate() const override { return 16000; }
};

// ---- ring -----------------------------------------------------------------------------------------------------

static void testRing() {
    PcmRing r;
    CHECK(r.init(10, 2));
    CHECK_EQ(r.capacityFrames(), 16u);          // rounded up to a power of two
    std::vector<int16_t> in(2 * 12), out(2 * 12);
    for (int i = 0; i < 24; i++) in[i] = (int16_t)i;
    CHECK_EQ(r.push(in.data(), 12), 12u);
    CHECK_EQ(r.push(in.data(), 12), 4u);        // only 4 left: partial, never overwrites unread data
    CHECK_EQ(r.pop(out.data(), 8), 8u);
    for (int i = 0; i < 16; i++) CHECK_EQ(out[i], in[i]);
    CHECK_EQ(r.push(in.data(), 6), 6u);         // wraps around the end
    std::vector<int16_t> all(2 * 16);
    CHECK_EQ(r.pop(all.data(), 16), 14u);       // 16 queued, 8 popped, 6 pushed: 14 left
    CHECK_EQ(r.availableFrames(), 0u);
    // flush keeps data written after the request
    r.push(in.data(), 5);
    r.requestFlush();
    r.push(in.data() + 10, 3);
    r.serviceFlush();
    CHECK_EQ(r.availableFrames(), 3u);
    CHECK_EQ(r.peek(0, 0), in[10]);
    CHECK(!r.init(0, 2));
    CHECK(!r.init(10, 3));
}

// ---- registry and ownership -----------------------------------------------------------------------------------

static void testRegistry() {
    Engine e;
    uint32_t a = 0, b = 0;
    CHECK_EQ(e.registerClient("a", AB_API_VERSION, &a), AB_OK);
    CHECK_EQ(e.registerClient("b", AB_API_VERSION, &b), AB_OK);
    CHECK(a != b && a != 0 && b != 0);
    uint32_t bad = 0;
    CHECK_EQ(e.registerClient("x", AB_MAKE_VERSION(2, 0), &bad), AB_ERR_VERSION);
    CHECK_EQ(e.registerClient("x", AB_MAKE_VERSION(1, 7), &bad), AB_ERR_VERSION);   // newer minor than the module
    CHECK_EQ(e.registerClient("x", AB_MAKE_VERSION(1, 0), nullptr), AB_ERR_INVALID_ARG);

    AB_StreamConfig c = cfgOf(48000, 2);
    AB_Stream sa = 0;
    CHECK_EQ(e.createStream(a, &c, &sa), AB_OK);
    CHECK(sa != 0);
    std::vector<int16_t> pcm = dc(100, 2, 1000);
    uint32_t took = 0;
    // client b must not touch a's stream in any way
    CHECK_EQ(e.submit(b, sa, pcm.data(), 100, &took), AB_ERR_NOT_OWNER);
    CHECK_EQ(took, 0u);
    CHECK_EQ(e.destroyStream(b, sa), AB_ERR_NOT_OWNER);
    CHECK_EQ(e.setVolume(b, sa, 0.0f), AB_ERR_NOT_OWNER);
    CHECK_EQ(e.setPaused(b, sa, true), AB_ERR_NOT_OWNER);
    CHECK_EQ(e.flush(b, sa), AB_ERR_NOT_OWNER);
    AB_StreamInfo info; info.struct_size = sizeof(info);
    CHECK_EQ(e.streamInfo(b, sa, &info), AB_ERR_NOT_OWNER);
    // forged / zero / out-of-range handles and clients
    CHECK_EQ(e.submit(a, 0, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.submit(a, 0xFF000001u, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.submit(a, 0x00000FFFu, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.submit(0x12345601u, sa, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.submit(a, sa, nullptr, 5, &took), AB_ERR_INVALID_ARG);
    // owner can use it, destroy it; the stale handle is then rejected even after the slot is reused
    CHECK_EQ(e.submit(a, sa, pcm.data(), 100, &took), AB_OK);
    CHECK_EQ(took, 100u);
    CHECK_EQ(e.destroyStream(a, sa), AB_OK);
    CHECK_EQ(e.submit(a, sa, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    AB_Stream sb = 0;
    CHECK_EQ(e.createStream(b, &c, &sb), AB_OK);
    CHECK(sb != sa);                                   // same slot, new generation
    CHECK_EQ(e.submit(a, sa, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.submit(a, sb, pcm.data(), 1, &took), AB_ERR_NOT_OWNER);
    // argument validation
    AB_Stream s = 0;
    AB_StreamConfig bc = c; bc.sample_rate = 100;   CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    bc = c; bc.channels = 3;                        CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    bc = c; bc.kind = 9;                            CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    bc = c; bc.buffer_ms = 10;                      CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    bc = c; bc.struct_size = 4;                     CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    bc = c; bc.route = 8;                           CHECK_EQ(e.createStream(a, &bc, &s), AB_ERR_INVALID_ARG);
    CHECK_EQ(e.createStream(a, nullptr, &s), AB_ERR_INVALID_ARG);
    // unregistering a client releases its streams; the other client keeps its own
    AB_Stream s2 = 0;
    CHECK_EQ(e.createStream(a, &c, &s2), AB_OK);
    AB_Status st; memset(&st, 0, sizeof(st)); st.struct_size = sizeof(st);
    CHECK_EQ(e.getStatus(b, &st), AB_OK);
    CHECK_EQ(st.active_streams, 2u);
    CHECK_EQ(st.active_clients, 2u);
    CHECK_EQ(e.unregisterClient(a), AB_OK);
    CHECK_EQ(e.submit(a, s2, pcm.data(), 1, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.unregisterClient(a), AB_ERR_BAD_HANDLE);
    CHECK_EQ(e.getStatus(b, &st), AB_OK);
    CHECK_EQ(st.active_streams, 1u);
    CHECK_EQ(st.active_clients, 1u);
    CHECK_EQ(e.submit(b, sb, pcm.data(), 1, &took), AB_OK);
}

static void testLimitsAndMemory() {
    Engine e(nullptr, 256 * 1024);
    uint32_t c = 0;
    e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(48000, 2);
    cfg.buffer_ms = 1000;                 // 65536 frames * 4 bytes = 256 KiB: exactly the whole budget
    AB_Stream s1 = 0, s2 = 0;
    CHECK_EQ(e.createStream(c, &cfg, &s1), AB_OK);
    CHECK_EQ(e.createStream(c, &cfg, &s2), AB_ERR_NO_MEMORY);
    CHECK_EQ(e.destroyStream(c, s1), AB_OK);
    CHECK_EQ(e.createStream(c, &cfg, &s2), AB_OK);          // refunded
    // slot limits
    Engine e2;
    uint32_t cl[kMaxClients + 1];
    int ok = 0;
    for (uint32_t i = 0; i < kMaxClients + 1; i++) if (e2.registerClient("x", AB_API_VERSION, &cl[i]) == AB_OK) ok++;
    CHECK_EQ(ok, (int)kMaxClients);
    AB_StreamConfig small = cfgOf(8000, 1); small.buffer_ms = 50;
    int made = 0; AB_Stream h;
    for (uint32_t i = 0; i < kMaxStreams + 2; i++) if (e2.createStream(cl[0], &small, &h) == AB_OK) made++;
    CHECK_EQ(made, (int)kMaxStreams);
}

// ---- mixer ----------------------------------------------------------------------------------------------------

static void testMixPassthroughAndSum() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(48000, 2);
    AB_Stream s; CHECK_EQ(e.createStream(c, &cfg, &s), AB_OK);
    auto pcm = dc(9600, 2, 5000);
    uint32_t took = 0;
    CHECK_EQ(e.submit(c, s, pcm.data(), 9600, &took), AB_OK);
    CHECK_EQ(took, 9600u);
    Out o = renderN(e, 4800);
    // fade-in (43 ms) then exactly the source level
    CHECK(o.tv[0] < 5000);
    CHECK_EQ(o.tv[2 * 4000], 5000);
    CHECK_EQ(o.tv[2 * 4000 + 1], 5000);
    CHECK_EQ(o.drc[2 * 4000], 5000);                       // default route: both outputs
    AB_StreamInfo i; i.struct_size = sizeof(i);
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.played_frames, 4800u);
    CHECK_EQ(i.playing, 1u);
    // a second stream is summed, and the sum clamps instead of wrapping
    AB_Stream s2; e.createStream(c, &cfg, &s2);
    auto big = dc(9600, 2, 30000);
    e.submit(c, s2, big.data(), 9600, &took);
    o = renderN(e, 4800);
    CHECK_EQ(o.tv[2 * 4700], 32767);
    // volume change is ramped, then exact
    e.setVolume(c, s2, 0.0f);
    o = renderN(e, 3000);
    CHECK_EQ(o.tv[2 * 2900], 0 + 0);   // s drained? (9600 submitted, 9600 played by now) -> silence
}

static void testMono_and_Volume() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(48000, 1); cfg.volume = 0.5f;
    AB_Stream s; e.createStream(c, &cfg, &s);
    auto pcm = dc(9600, 1, 10000);
    uint32_t took; e.submit(c, s, pcm.data(), 9600, &took);
    Out o = renderN(e, 6000);
    CHECK_EQ(o.tv[2 * 5000], 5000);        // mono duplicated to both channels, half volume
    CHECK_EQ(o.tv[2 * 5000 + 1], 5000);
}

static void testResample() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(24000, 1);
    AB_Stream s; e.createStream(c, &cfg, &s);
    // a slow ramp at 24 kHz must come out as a ramp with twice as many frames at 48 kHz
    std::vector<int16_t> pcm(4800);
    for (int i = 0; i < 4800; i++) pcm[i] = (int16_t)(i * 4);
    uint32_t took; e.submit(c, s, pcm.data(), 4800, &took);
    Out o = renderN(e, 9000);
    AB_StreamInfo i; i.struct_size = sizeof(i); e.streamInfo(c, s, &i);
    CHECK(i.played_frames >= 4490 && i.played_frames <= 4500);      // ~9000 out frames at half rate
    // monotonic and smooth around the middle (after the fade-in)
    bool mono = true; int maxStep = 0;
    for (int f = 4000; f < 8000; f++) {
        int d = o.tv[2 * (f + 1)] - o.tv[2 * f];
        if (d < 0) mono = false;
        if (d > maxStep) maxStep = d;
    }
    CHECK(mono);
    CHECK(maxStep <= 3);          // slope is 4 per input frame = 2 per output frame; interpolation, no steps
    // DC stays DC at an odd ratio (44.1 kHz)
    Engine e2; e2.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg2 = cfgOf(44100, 2);
    e2.createStream(c, &cfg2, &s);
    auto dc2 = dc(8000, 2, 7000);
    e2.submit(c, s, dc2.data(), 8000, &took);
    Out o2 = renderN(e2, 8000);
    CHECK_EQ(o2.tv[2 * 6000], 7000);
    CHECK_EQ(o2.tv[2 * 7000 + 1], 7000);
}

static void testPrebufferUnderrunFlushPause() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(48000, 2); cfg.prebuffer_ms = 100;      // 4800 frames
    AB_Stream s; e.createStream(c, &cfg, &s);
    uint32_t took;
    auto pcm = dc(2000, 2, 3000);
    e.submit(c, s, pcm.data(), 2000, &took);
    Out o = renderN(e, 1000);
    CHECK_EQ(o.tv[1500], 0);                                  // still pre-buffering: silence, nothing consumed
    AB_StreamInfo i; i.struct_size = sizeof(i); e.streamInfo(c, s, &i);
    CHECK_EQ(i.queued_frames, 2000u);
    CHECK_EQ(i.playing, 0u);
    auto more = dc(3000, 2, 3000);
    e.submit(c, s, more.data(), 3000, &took);                 // now 5000 >= 4800
    renderN(e, 1000);
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.playing, 1u);
    CHECK_EQ(i.underruns, 0u);
    renderN(e, 6000);                                          // drains the 4000 left and runs dry
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.underruns, 1u);                                 // counted once...
    CHECK_EQ(i.playing, 0u);
    renderN(e, 3000);
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.underruns, 1u);                                 // ...not again while idle
    // pause does not consume
    auto lots = dc(9600, 2, 2000);
    e.submit(c, s, lots.data(), 9600, &took);
    renderN(e, 1000);
    e.setPaused(c, s, true);
    uint32_t q1; e.streamInfo(c, s, &i); q1 = i.queued_frames;
    Out po = renderN(e, 1000);
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.queued_frames, q1);
    CHECK_EQ(po.tv[1000], 0);
    e.setPaused(c, s, false);
    // flush discards the queue
    e.flush(c, s);
    renderN(e, 240);
    e.streamInfo(c, s, &i);
    CHECK_EQ(i.queued_frames, 0u);
    // overflow is reported, never silently corrupts
    AB_StreamConfig tiny = cfgOf(8000, 1); tiny.buffer_ms = 50;     // 400 frames -> ring of 512
    AB_Stream t; e.createStream(c, &tiny, &t);
    auto blob = dc(2000, 1, 1);
    CHECK_EQ(e.submit(c, t, blob.data(), 2000, &took), AB_OK);
    CHECK_EQ(took, 512u);
    e.streamInfo(c, t, &i);
    CHECK_EQ(i.dropped_frames, 2000u - 512u);
}

static void testRouting() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig cfg = cfgOf(48000, 2); cfg.route = AB_ROUTE_TV;
    AB_Stream s; e.createStream(c, &cfg, &s);
    auto pcm = dc(9000, 2, 4000);
    uint32_t took; e.submit(c, s, pcm.data(), 9000, &took);
    CHECK(e.anyStreamRouted(AB_ROUTE_TV));
    CHECK(!e.anyStreamRouted(AB_ROUTE_GAMEPAD));
    Out o = renderN(e, 4000);
    CHECK_EQ(o.tv[2 * 3500], 4000);
    CHECK_EQ(o.drc[2 * 3500], 0);
    CHECK_EQ(e.setRoute(c, s, AB_ROUTE_GAMEPAD), AB_OK);
    CHECK_EQ(e.setRoute(c, s, 0), AB_ERR_INVALID_ARG);
    o = renderN(e, 2000);
    CHECK_EQ(o.tv[2 * 1500], 0);
    CHECK_EQ(o.drc[2 * 1500], 4000);
}

static void testDucking() {
    Engine e;
    uint32_t c; e.registerClient("c", AB_API_VERSION, &c);
    AB_StreamConfig m = cfgOf(48000, 2, AB_STREAM_MUSIC); m.duck_for_voice = 1; m.duck_volume = 0.25f; m.volume = 1.0f;
    AB_Stream music; e.createStream(c, &m, &music);
    AB_StreamConfig v = cfgOf(48000, 2, AB_STREAM_VOICE); v.route = AB_ROUTE_TV;
    AB_Stream voice; e.createStream(c, &v, &voice);
    uint32_t took;
    auto mus = dc(48000 * 4, 2, 8000);
    e.submit(c, music, mus.data(), 48000, &took);
    Out o = renderN(e, 24000);
    CHECK_EQ(o.tv[2 * 20000], 8000);                        // no voice: full level
    auto vo = dc(24000, 2, 0);
    e.submit(c, voice, vo.data(), 24000, &took);
    o = renderN(e, 9600);
    CHECK_EQ(o.tv[2 * 9000], 2000);                         // 8000 * 0.25 once the ramp has settled
    o = renderN(e, 24000 + 12000 + 6000);                   // voice ends, hold time (250 ms) passes
    CHECK(o.tv.size() > 0);
    // refill the music (it ran down) and check it is back to full level
    e.submit(c, music, mus.data(), 48000, &took);
    o = renderN(e, 12000);
    CHECK_EQ(o.tv[2 * 11000], 8000);
    // only music may duck
    CHECK_EQ(e.setDucking(c, voice, true, 0.5f), AB_ERR_INVALID_ARG);
    CHECK_EQ(e.setDucking(c, music, false, 0.5f), AB_OK);
}

// ---- microphone -----------------------------------------------------------------------------------------------

static void testMic() {
    FakeMic mic;
    Engine e(&mic);
    uint32_t a, b; e.registerClient("a", AB_API_VERSION, &a); e.registerClient("b", AB_API_VERSION, &b);
    AB_MicSub sa = 0, sb = 0;
    CHECK_EQ(e.micOpen(a, nullptr, &sa), AB_OK);
    CHECK_EQ(e.micOpen(b, nullptr, &sb), AB_OK);
    CHECK_EQ(mic.starts, 1);                                  // the hardware is started once for both
    for (int i = 0; i < 5; i++) e.pumpMic();
    std::vector<int16_t> ra(1000), rb(1000);
    uint32_t na = 0, nb = 0;
    CHECK_EQ(e.micRead(a, sa, ra.data(), 1000, &na), AB_OK);
    CHECK_EQ(e.micRead(b, sb, rb.data(), 1000, &nb), AB_OK);
    CHECK_EQ(na, 500u); CHECK_EQ(nb, 500u);
    bool same = true; for (uint32_t i = 0; i < 500; i++) same = same && ra[i] == rb[i] && ra[i] == (int16_t)i;
    CHECK(same);
    // ownership
    CHECK_EQ(e.micRead(b, sa, ra.data(), 10, &na), AB_ERR_NOT_OWNER);
    CHECK_EQ(e.micClose(b, sa), AB_ERR_NOT_OWNER);
    AB_MicInfo info; info.struct_size = sizeof(info);
    CHECK_EQ(e.micInfo(a, sa, &info), AB_OK);
    CHECK_EQ(info.sample_rate, 16000u); CHECK_EQ(info.channels, 1u); CHECK_EQ(info.capturing, 1u);
    // a slow reader overruns only itself
    for (int i = 0; i < 100; i++) e.pumpMic();
    e.micRead(a, sa, ra.data(), 1000, &na);
    e.micInfo(b, sb, &info);
    CHECK(info.overruns > 0);
    // last close stops the hardware
    CHECK_EQ(e.micClose(a, sa), AB_OK);
    CHECK_EQ(mic.stops, 0);
    CHECK_EQ(e.micClose(b, sb), AB_OK);
    CHECK_EQ(mic.stops, 1);
    CHECK_EQ(e.micClose(b, sb), AB_ERR_BAD_HANDLE);
    // a game owning the microphone: Open fails cleanly and leaks nothing
    mic.startResult = AB_ERR_BUSY;
    CHECK_EQ(e.micOpen(a, nullptr, &sa), AB_ERR_BUSY);
    AB_Status st; st.struct_size = sizeof(st); e.getStatus(a, &st);
    CHECK_EQ(st.mic_subscribers, 0u);
    CHECK_EQ(st.memory_in_use, 0u);
    // unsupported without a backend
    Engine nomic; uint32_t c; nomic.registerClient("c", AB_API_VERSION, &c);
    CHECK_EQ(nomic.micOpen(c, nullptr, &sa), AB_ERR_UNSUPPORTED);
    // client unregister closes its subscriptions and stops the hardware
    mic.startResult = AB_OK; mic.starts = mic.stops = 0;
    CHECK_EQ(e.micOpen(a, nullptr, &sa), AB_OK);
    CHECK_EQ(e.unregisterClient(a), AB_OK);
    CHECK_EQ(mic.stops, 1);
}

static void testLifecycle() {
    FakeMic mic;
    Engine e(&mic);
    uint32_t a; e.registerClient("a", AB_API_VERSION, &a);
    AB_StreamConfig cfg = cfgOf(48000, 2); AB_Stream s; e.createStream(a, &cfg, &s);
    AB_MicSub m; e.micOpen(a, nullptr, &m);
    e.setOutputState(AB_OUTPUT_RUNNING, 0);
    e.dropAllClients();                                      // application ended
    CHECK_EQ(mic.stops, 1);
    uint32_t took;
    CHECK_EQ(e.submit(a, s, nullptr, 0, &took), AB_ERR_BAD_HANDLE);
    uint32_t a2; CHECK_EQ(e.registerClient("a2", AB_API_VERSION, &a2), AB_OK);
    AB_Status st; st.struct_size = sizeof(st); e.getStatus(a2, &st);
    CHECK_EQ(st.active_streams, 0u); CHECK_EQ(st.memory_in_use, 0u);
    CHECK_EQ(st.output_generation, 1u);
    e.onApplicationStarts();
    e.setOutputState(AB_OUTPUT_RUNNING, 0);
    e.getStatus(a2, &st);
    CHECK_EQ(st.output_generation, 2u);
    // Status honours the caller's struct size (older clients with smaller structs are safe)
    struct Small { uint32_t struct_size; uint32_t module_version; uint32_t caps; } sm = {12, 0, 0};
    AB_Status big; memset(&big, 0xAB, sizeof(big));
    memcpy(&big, &sm, sizeof(sm));
    CHECK_EQ(e.getStatus(a2, &big), AB_OK);
    CHECK_EQ(big.output_state, 0xABABABABu);                // untouched beyond the caller's size
}

// ---- helper resampler -----------------------------------------------------------------------------------------

static void testClientResampler() {
    std::vector<int16_t> in(3200);
    for (size_t i = 0; i < in.size(); i++) in[i] = (int16_t)(i * 3);
    // one shot: 16 kHz -> 48 kHz
    AB_ResampleState st1; memset(&st1, 0, sizeof(st1));
    std::vector<int16_t> out1(10000);
    uint32_t cons = 0;
    uint32_t n1 = AB_ResampleLinear(&st1, in.data(), 3200, 1, 16000, out1.data(), 10000, 48000, &cons);
    CHECK(n1 >= 9590 && n1 <= 9600);
    CHECK_EQ(cons, 3200u);        // every input frame was consumed
    // the same input in odd-sized chunks gives the same output
    AB_ResampleState st2; memset(&st2, 0, sizeof(st2));
    std::vector<int16_t> out2; uint32_t pos = 0;
    while (pos < 3200) {
        uint32_t chunk = 97 < 3200 - pos ? 97 : 3200 - pos;
        int16_t buf[1000];
        uint32_t used = 0;
        uint32_t n = AB_ResampleLinear(&st2, in.data() + pos, chunk, 1, 16000, buf, 1000, 48000, &used);
        out2.insert(out2.end(), buf, buf + n);
        pos += used ? used : chunk;
        if (used == 0) break;
    }
    CHECK(out2.size() + 4 >= n1 && out2.size() <= n1 + 4);
    bool eq = true; for (size_t i = 0; i < out2.size() && i < n1; i++) eq = eq && std::abs(out2[i] - out1[i]) <= 1;
    CHECK(eq);
    CHECK_EQ(AB_ResampleLinear(nullptr, in.data(), 10, 1, 16000, out1.data(), 10, 48000, &cons), 0u);
    CHECK(std::string(AB_ResultToString(AB_ERR_NOT_OWNER)).size() > 3);
}

// ---- threaded stress (run under TSan/ASan by run_tests.sh) ----------------------------------------------------

static void testStress() {
    FakeMic mic; mic.perPoll = 160;
    Engine e(&mic);
    std::atomic<bool> stop{false};
    e.setMixerRunning(true);
    std::thread mixer([&] {
        std::vector<int16_t> a(480), b(480);
        while (!stop.load()) { e.render(a.data(), b.data(), 240); e.pumpMic(); ab::sleepMs(1); }
    });
    std::vector<std::thread> clients;
    std::atomic<int> failures{0};
    for (int t = 0; t < 3; t++) {
        clients.emplace_back([&, t] {
            uint32_t c;
            if (e.registerClient("stress", AB_API_VERSION, &c) != AB_OK) { failures++; return; }
            std::vector<int16_t> pcm(480 * 2, (int16_t)(1000 * (t + 1)));
            std::vector<int16_t> rd(2000);
            for (int round = 0; round < 40; round++) {
                AB_StreamConfig cfg = cfgOf(48000, 2); cfg.buffer_ms = 100;
                AB_Stream s;
                if (e.createStream(c, &cfg, &s) != AB_OK) { failures++; continue; }
                AB_MicSub m = 0;
                if (round % 4 == 0) e.micOpen(c, nullptr, &m);
                for (int i = 0; i < 25; i++) {
                    uint32_t took;
                    if (e.submit(c, s, pcm.data(), 480, &took) != AB_OK) failures++;
                    if (i % 7 == 0) e.setVolume(c, s, 0.5f);
                    if (i % 11 == 0) e.flush(c, s);
                    uint32_t n; if (m) e.micRead(c, m, rd.data(), 2000, &n);
                    ab::sleepMs(1);
                }
                if (m) e.micClose(c, m);
                if (e.destroyStream(c, s) != AB_OK) failures++;   // destroy while the mixer is running
            }
            e.unregisterClient(c);
        });
    }
    for (auto &th : clients) th.join();
    stop = true;
    mixer.join();
    e.setMixerRunning(false);
    CHECK_EQ(failures.load(), 0);
    uint32_t c; e.registerClient("v", AB_API_VERSION, &c);
    AB_Status st; st.struct_size = sizeof(st); e.getStatus(c, &st);
    CHECK_EQ(st.active_streams, 0u);
    CHECK_EQ(st.mic_subscribers, 0u);
    CHECK_EQ(st.memory_in_use, 0u);
    CHECK_EQ(mic.starts, mic.stops);
}

int main() {
    testRing();
    testRegistry();
    testLimitsAndMemory();
    testMixPassthroughAndSum();
    testMono_and_Volume();
    testResample();
    testPrebufferUnderrunFlushPause();
    testRouting();
    testDucking();
    testMic();
    testLifecycle();
    testClientResampler();
    testStress();
    return check::finish("test_core");
}
