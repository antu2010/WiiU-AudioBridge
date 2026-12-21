# Real-hardware test plan

Nothing below has been run. Mark each test with the date, console model, Aroma version, module/plugin build and the
game used. Capture the log of every run (see BUILDING.md, "Reading the logs").

**Setup for the AudioBridge tests:** install `homebrew_audiobridge.wms` and **either** `pcm_test.wps` **or**
`mic_test.wps` (not Ufin's plugin), start any game that has sound.

| ID | Test | Pass criterion |
|---|---|---|
| M0 | Module loads: boot Aroma with the module installed, start a game | no module error at boot; test plugin log shows `output_state=1` (running) once the game's audio is up |
| P1 | `pcm_test` plays a 440 Hz tone | clean tone, no clicks, ~6 s |
| P2 | Second stream (22.05 kHz mono) plays at the same time | two tones at 440/330 Hz audible together; both streams show 0 underruns in the log |
| P3 | Stereo placement: the 440 Hz tone is left-only for 3 s, then right-only | moves left → right on TV *and* GamePad; no audible left/right delay (H4) |
| P4 | Games that init AX at 32 kHz vs 48 kHz | pitch is correct in both (the module converts with `AXSetVoiceSrcRatio`) |
| P5 | Game audio unaffected: play a game with heavy audio while the tones play | the game's music/effects continue normally; no missing game sounds; try a game known to use most AX voices |
| P6 | Listen for a faint 25 Hz tick under a quiet sine (H3) | no tick |
| P7 | Route test: set the stream route to TV only / GamePad only (change `route` in the test plugin) | sound only from the selected device |
| P8 | Long run: 30 minutes of tones, watch `mix_late_events` (via `AB_GetStatus`) and the game's frame rate | `mix_late_events` stays ~0; no frame-rate change |
| M1 | `mic_test`: dump `MICStatus` (state, availableData, bufferPos) for 5 s while speaking | samples arrive; `availableData` grows and drops when consumed; waveform looks like speech (H1) |
| M2 | Measure the microphone sample rate: `mic_test` logs samples per second per subscriber | the value is stable; update `WiiUMic::kAssumedRate` and set `rateVerified()` true (H2) |
| M3 | Two subscribers at once | both receive the same data; neither disturbs the other |
| M4 | A game that uses the microphone itself (e.g. a party game) running while `mic_test` opens it | `AB_Mic_Open` returns `AB_ERR_BUSY`; the game's mic keeps working |
| M5 | `mic_test` holding the microphone, *then* the game tries to open it | record what happens (documented limitation: capture is on demand only) |
| L1 | Lifecycle: leave the game to the Wii U Menu and start another; press HOME and return; quit the game | no crash; the test plugin recovers (a new run starts); log shows output state returning to not-started then running (H6) |
| L2 | Start a game that never initialises AX (e.g. a very old/simple title) | `output_state` stays 0; no crash; plugins keep waiting |
| L3 | Remove `homebrew_audiobridge.wms`, boot with the test plugin | plugin logs `AudioBridge module not available`, nothing crashes |
| U0 | `ufin_background_music.wps`: does it read `config.json` and write `bgmusic_*.json`? | status line is not "Open Ufin once and sign in"; files appear after a track starts (H9) |
| U1 | In Ufin, play an album, quit Ufin, start a game, press ZL+ZR+A | the same album continues (hand-off) |
| U2 | Pause mid-song, quit the game, start another, press play | resumes near the same position |
| U3 | Network: unplug the router for 20 s mid-song, restore | status shows "Reconnecting...", playback resumes at about the same place; the queue is not skipped |
| U4 | Toast option on/off | a pop-up with the song name appears only when on, only when the new song is *heard*, not when buffered (H8) |
| U5 | Shortcuts: ZL+ZR+A / Right / Left / Up / Down | play-pause, next, back, volume ±5; feedback pop-ups |
| U6 | Settings menu (L + D-Pad Down + Minus) | opens fast; all items work; volume changes are heard immediately; settings survive a reboot |
| U7 | Ducking: with a voice stream active (use `AB_STREAM_VOICE` in a test client) | music drops to the ducking level and returns ~250 ms after voice stops |
| U8 | CPU/frame-rate impact in three games of different weight | no visible slowdown; note any game where Ufin's plugin should be added to `ignoreTitles` |
| U9 | Memory: heap usage before/after the plugin starts in a memory-hungry game | no out-of-memory crash; record the numbers and update ARCHITECTURE.md |
| U10 | Account switching: change Ufin's active profile, start a game | the plugin plays the *new* profile's music (queue from the other user is ignored) |
| U11 | HTTPS server with a pinned certificate | connects; plain-HTTP server also works |
| U12 | Wii U Menu / Mii Maker / Homebrew Launcher | the plugin stays silent (system titles are skipped) |
