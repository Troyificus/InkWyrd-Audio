# Inkwyrd Audio

## What this is

A standalone Windows desktop app for running D&D sessions over Discord:
local music playlists (shuffle/crossfade), an on-demand soundboard, and
live mic processing through the host's own VST3 chain - all mixed
in-process and sent to Discord through the app's own bot connection.
Built from scratch, not a Kenku FM fork; no virtual audio cables, no DAW
routing. Full rationale and every dependency/licensing decision lives in
`docs/design-brief.md` - read that first for the "why," this file is
about what's actually been built and what's been learned building it.

This file is a living log, not a one-time kickoff doc - it's added to
every session real bugs get found, features ship, or a design decision
gets made, and it's meant to be read at the start of the next one so
that session doesn't have to rediscover the same things. It was briefly
deleted from the repo (thought to be initial-kickoff-only clutter) and
restored once that turned out not to be the case - keep it going.

Longer-term intent: possibly release publicly, donation-supported. Every
dependency choice is made to keep the app legally closed-source-
distributable with no ongoing hosting cost.

## Repo layout

```
CMakeLists.txt              - top-level: JUCE (FetchContent), vcpkg deps,
                               libdave (FetchContent, prebuilt binary)
CMakePresets.json            - windows-vs2022 preset, wires vcpkg toolchain
vcpkg.json                   - manifest: opus, libsodium, ixwebsocket
vcpkg-overlay-triplets/       - x64-windows.cmake with a local build fix,
                               see "Toolchain gotchas" below
docs/
  design-brief.md             - the original pre-implementation brief
  dave-protocol-notes.md      - DAVE/MLS protocol notes from getting the
                               voice spike working - READ before touching
                               any voice gateway or DAVE code
src/
  discord-spike/               - step 1 of the build order, DONE and
                               verified against real Discord (see below)
```

## Format support

`src/audio-engine/Mp3AudioFormat` (MP3, via `third_party/dr_mp3.h` -
public domain/MIT-0, vendored directly rather than via vcpkg since it's
a single header) and `src/audio-engine/MediaFoundationAudioFormat`
(AAC/M4A + WMA, via `IMFSourceReader`) extend JUCE's built-in
WAV/AIFF/FLAC/Ogg Vorbis support. Both registered via
`formatManager.registerFormat(...)` after `registerBasicFormats()` in
every `Main.cpp` that sets up an `AudioFormatManager`.

Deliberately **not** using JUCE's own bundled `MP3AudioFormat` or
`WindowsMediaAudioFormat`:
- JUCE's `MP3AudioFormat` requires an explicit `JUCE_USE_MP3AUDIOFORMAT`
  flag and ships with a real disclaimer from Raw Material Software
  themselves ("NOT guaranteed to be free from infringements of 3rd-party
  intellectual property... AT YOUR OWN RISK") - exactly the ambiguity
  `dr_mp3` avoids (MP3's patents expired worldwide in 2017; the decoder
  itself is public domain).
- JUCE's `WindowsMediaAudioFormat` uses the older, WMA-only Windows
  Media Format SDK (`IWMSyncReader`) - it doesn't cover AAC/M4A at all,
  and isn't the modern Media Foundation API the design brief specifies.

**`MediaFoundationAudioFormat` only reads real files, not arbitrary
streams** - it recovers a file path from the `InputStream*` JUCE hands
it (`dynamic_cast` to `FileInputStream`, then `getFile()`) and lets
`MFCreateSourceReaderFromURL` open the file itself, rather than
implementing a full `IMFByteStream` COM wrapper around
`juce::InputStream`. This covers every real use in this app - playlist
and soundboard always load from a `juce::File` - and was a deliberate
scope call, not an oversight.

**Requests float PCM output from Media Foundation** (`MFAudioFormat_Float`),
not the int16 PCM the Microsoft tutorial this is based on uses (it's
writing a WAV file, where int16 is the simpler target) - reuses the
exact `usesFloatingPointData = true` + raw-bytes-memcpy-into-`int*`
convention already verified against JUCE's own `OggVorbisAudioFormat`,
rather than introduce a second, untested int-scaling conversion path.

**A real bug worth not reintroducing**: `juce::StringArray` has no
`StringArray(text, delimiter)` tokenizing constructor - it doesn't
exist, despite reading like an obviously-supported thing to write. A
call shaped like `StringArray(".m4a;.aac;.wma", ";")` silently compiles
by binding to the variadic multi-value constructor instead, producing a
**two**-element array of literally `".m4a;.aac;.wma"` and `";"` - neither
of which matches any real extension. Discovered because AAC files
never appeared during a real shuffle-playback test, while WMA (a
different registration path at the time) did. Build the list with
explicit `.add()` calls instead.

`MFStartup`/`MFShutdown` are process-wide, reference-counted across
reader instances (a static mutex-guarded counter) so one reader's
destruction doesn't tear down Media Foundation while another is still
using it. COM apartment state is per-*thread*, not per-process - and
`readSamples()` runs on JUCE's read-ahead `TimeSliceThread`, not
necessarily the thread that constructed the reader - so
`CoInitializeEx` is called (idempotently, via a `thread_local` flag) on
every thread that actually makes a Media Foundation call, and
deliberately never paired with `CoUninitialize()` since this code
doesn't own those threads' lifetimes.

## Build order status

Per the design brief's suggested build order (front-load the riskiest
unknown):

1. **Discord voice spike - DONE, verified.** `src/discord-spike` joins a
   real voice channel as a bot and plays an audible test tone over
   encrypted RTP, including the full DAVE/MLS handshake. Not just "the
   code ran" - actually heard in a real Discord voice channel.
2. **Core audio engine - built, mechanically verified, not yet
   listened-to.** `src/audio-engine` (a static lib: `PlaylistEngine`,
   `SoundboardEngine`) plus `src/audio-engine-test` (a console harness
   playing to real speakers via WASAPI). Confirmed via real runs:
   auto-crossfade fires on schedule and completes, shuffle order is
   genuinely randomized, overlapping soundboard triggers work, manual
   skip works, clean shutdown. What's NOT yet confirmed: whether the
   crossfade actually *sounds* smooth and the soundboard *sounds* right
   - that needs a human listening, which hasn't happened yet.
3. **VST3 hosting - built, mechanically verified.** `src/vst-hosting`
   (`PluginScanner`, `PluginChain`) plus `src/vst-hosting-test` (a
   console harness: live mic -> chain -> speakers via WASAPI, using
   `juce::AudioProcessorPlayer`). Confirmed via real runs against this
   machine's actual installed VST3 plugins (40 found, including
   FabFilter, iZotope RX, Neural DSP, Guitar Rig 7): scanning works,
   loading a real plugin into a live chain works, removing it while
   audio is running works, clean shutdown. `PluginChain::plugins` is
   mutated from the message thread while `processBlock` runs on the
   audio thread - genuinely concurrent, not hypothetical - guarded by
   `chainLock` (a `CriticalSection`); this is a deliberately-accepted
   rare-event lock, not a hot-path one. As with step 2: mechanically
   verified, not yet listened-to for actual audio quality/latency.
4. **Wire the audio engine into the Discord client from step 1 - built,
   mechanically verified for the local half, Discord-streaming half not
   yet tested.** `src/app` is the actual combined application. Along the
   way, `GatewayClient`/`VoiceGatewayClient`/`VoiceUdpSocket`/
   `DaveSession` were extracted out of `discord-spike` into a new shared
   library, `src/discord-voice` - `discord-spike` now just links it
   (rebuilt clean after the move, confirming the refactor didn't break
   it).

   New pieces specific to `src/app`:
   - `MasterEngine` (`juce::AudioIODeviceCallback`) - the one real-time
     audio callback for the whole app. Neither `AudioSourcePlayer` nor
     `AudioProcessorPlayer` alone can combine mic-input-through-a-VST3-
     chain (processor-style) with playlist+soundboard output
     (source-style) into one buffer, so this drives both directly.
   - `DiscordAudioSender` - bridges the audio callback (device-rate
     blocks, arbitrary size) to Discord's fixed 20ms/48kHz Opus cadence
     via a lock-free `juce::AbstractFifo` and a background thread that
     does the actual encode/DAVE-encrypt/RTP-send (never on the audio
     thread). Resamples device-rate -> 48kHz with `LagrangeInterpolator`
     when the device isn't already 48kHz - deliberately "good enough for
     voice chat" (small per-block drift, self-corrects via the FIFO's
     ~2s headroom), not sample-accurate mastering-grade resampling.
     Stereo throughout, unlike the spike's mono test tone, since this
     carries mixed music+voice.

   Verified via a real local run (no Discord credentials - the app
   degrades to local-monitor-only mode cleanly when they're absent, by
   design, so this doesn't require Discord to test the local half):
   VST3 scan (40 real plugins) + playlist auto-crossfade + soundboard
   trigger + VST chain add/remove all running *concurrently* on the same
   shared audio callback without interfering with each other, clean
   shutdown. **Not yet verified:** whether audio actually reaches
   Discord through `DiscordAudioSender` - needs a real bot token and a
   listening test, same as steps 1-3's own audio quality.
5. **Stream Deck integration - built, verified up to the hardware
   boundary.** Two halves:
   - `src/app/ControlServer` - a loopback-only (`127.0.0.1:39231`)
     `ix::WebSocketServer` inside `InkwyrdAudioApp` accepting plain JSON
     commands (`skipTrack`, `toggleShuffle`, `triggerSoundboard`,
     `toggleMute`). Commands land on the websocket server's own thread
     and are marshalled onto the message thread via `callAsync`, same
     pattern as everywhere else engine methods are called from outside
     the message thread. **Fully verified**: a real external Node.js
     websocket client (`streamdeck-plugin/test-control-client.mjs`)
     sent real commands to a real running `InkwyrdAudioApp`; the app's
     own log confirmed receipt and the resulting state change (e.g.
     `mic muted = true`).
   - `streamdeck-plugin/` - the actual Stream Deck plugin (TypeScript,
     bundled via esbuild, Elgato's official `@elgato/streamdeck` SDK).
     Passes Elgato's own `streamdeck validate`. **Not fully verified**:
     this machine has no physical Stream Deck attached, so Elgato's
     software never actually launches the plugin process (it only does
     when one of its actions is visible on a connected device) - a real
     keyDown reaching the app is the one thing that needs actual
     hardware to confirm.

   Two real things caught along the way, worth not re-learning:
   - The `elgatosf/streamdeck-plugin-template` repo (shows up first in
     search results) is **archived** - its manifest format may be
     stale. Used `elgatosf/streamdeck-plugin-samples` instead (current,
     actively maintained) as the reference for manifest fields and the
     bootstrap/action-class pattern.
   - `@elgato/streamdeck`'s `@action(...)` decorator is typed for the
     newer Stage-3 ECMAScript decorators, not TypeScript's legacy
     `experimentalDecorators`. Turning that tsconfig option on breaks
     the build (`TS1238`) - only caught by actually running
     `tsc --noEmit`, since esbuild alone transpiles without
     type-checking and would have built "successfully" anyway.
6. **Broader format support - done, verified with real files.** See the
   "Format support" section above for the full detail (including a real
   bug worth reading about: `StringArray` has no tokenizing constructor).
7. **Packaging/installer - done, verified end-to-end.** Inno Setup 7
   script (`installer/InkwyrdAudio.iss`) bundling `Inkwyrd Audio.exe`
   + its 3 runtime DLLs (`libdave`, `libsodium`, `opus`) + a licensing
   readme (`docs/THIRD_PARTY_LICENSES.md`, shown as `ThirdPartyNotices.txt`
   pre-install) + `README.md`.

   **Per-user install, not per-machine** - `PrivilegesRequired=lowest` +
   `DefaultDirName={localappdata}\Programs\{#MyAppName}`. This was a real
   fix, not the original design: the first version used
   `DefaultDirName={autopf}\...` (Program Files), which forces admin/UAC
   regardless of any runtime override, since Inno Setup decides privilege
   level from `DefaultDirName`'s constant at compile time. A silent-install
   test against that version spawned an elevated child process stuck
   waiting on a UAC consent prompt a headless session can't answer -
   neither `Stop-Process` nor `taskkill` could kill it afterward ("Access
   is denied": a non-admin session can't touch an elevated process, even
   one it spawned itself). Those two zombie processes (PIDs 51104 the
   setup exe, 32332 its `.tmp` child) are **still alive in a later
   session**, still holding the original output filename open -
   `OutputBaseFilename` is still `-v2-` suffixed as a result. A
   `tasklist` check that seemed to show them gone was a false negative:
   passing two `/FI "PID eq ..."` filters to one `tasklist` call ANDs
   them together (a process can't match two different PIDs at once), so
   it reports "no tasks" regardless of whether either PID individually
   is still running - check each PID with its own separate `tasklist`
   call. `taskkill /F` on either PID still fails with Access is denied
   from this non-admin session. Revert `OutputBaseFilename` once they're
   *actually* gone - confirmed via a real reboot or the user manually
   ending them in Task Manager, not a repeat of this same false-negative
   check.

   Switching to `PrivilegesRequired=lowest` fixed the actual bug: verified
   via a full real end-to-end cycle (Playwright-style discipline, not
   just reading the script) - `/VERYSILENT /SUPPRESSMSGBOXES` install to
   a scratch `%LOCALAPPDATA%`-style directory completed in-process with no
   elevation prompt and no hang; installed file layout matched exactly
   (exe + 3 DLLs + the two renamed docs + uninstaller); launching the
   installed exe directly ran correctly (printed the expected
   "set PLAYLIST_FOLDER first" message and exited cleanly - correct
   behavior for a console app run with no env vars set, not a crash, and
   proof all 3 DLLs actually resolved from the install dir); running the
   bundled `unins000.exe` with the same silent flags removed the install
   directory, the Start Menu folder, and the `HKCU` uninstall registry key
   completely - nothing left behind.

   One tooling gotcha hit while testing this, worth recording since it
   looks exactly like a real installer bug at first: **the Bash tool's
   MSYS/Git-Bash layer silently rewrites leading-slash arguments as
   Windows paths** - `/VERYSILENT` became the literal string
   `C:/Program Files/Git/VERYSILENT` before Inno Setup ever saw it,
   so the installer launched fully interactive instead of silent and sat
   there indefinitely (looked identical to another UAC-style hang until
   the install log's `Setup command line:` entry was actually read).
   Fixed by driving `Start-Process`/Inno Setup invocations through the
   PowerShell tool instead of Bash for anything with `/`-prefixed
   arguments.

## GUI conversion (post-beta) - done, verified end-to-end

After the first public beta shipped console-only (env-var configuration,
typed single-letter commands), real user feedback rejected that
entirely: testers shouldn't have to touch environment variables or a
terminal at all, just click Browse and point at a folder. `src/app` was
converted from a `juce_add_console_app` to a real `juce_add_gui_app` -
the console interface is gone completely, not just supplemented.

**New files, all under `src/app/gui/`**: `AppSettings` (typed wrapper
around `juce::ApplicationProperties`/`PropertiesFile`, persists to
`%APPDATA%\Inkwyrd Audio\Inkwyrd Audio.settings` as plain XML - same
pragmatic-security tradeoff as `ControlServer`'s unauthenticated
loopback socket, the bot token is not encrypted at rest), `DiscordConnector`
(the old `Main.cpp` `DiscordConnection`/`attemptDiscordConnection` join
sequence, unchanged step-for-step, moved onto a background `std::thread`
with `callAsync`-marshaled status/complete callbacks - required, since
every `GatewayClient`/`VoiceGatewayClient` readiness wait is a blocking
poll with no async variant), `SetupComponent` (folder Browse buttons via
`juce::FileChooser::launchAsync` + Discord credential fields, prefilled
from `AppSettings`), `PlayerComponent` (now-playing/skip/shuffle/mute,
soundboard buttons, VST3 plugin list with Add, live chain list with
Remove), `MainWindow` (thin `DocumentWindow` swapping Setup/Player
content), `InkwyrdAudioApplication` (the actual `JUCEApplication`,
owns every engine object for the app's lifetime). `Main.cpp` is now
just `START_JUCE_APPLICATION(InkwyrdAudioApplication)`.

`PlaylistEngine`/`SoundboardEngine`/`PluginScanner`/`PluginChain`/
`MasterEngine`/`DiscordAudioSender`/`ControlServer` are all reused
completely unchanged - `ControlServer`'s constructor signature and
`start(39231)`/`stop()` contract were deliberately preserved exactly so
the already-shipped Stream Deck plugin keeps working with zero changes,
confirmed by regression-testing it against the running GUI app (see
below).

**Mid-session Settings behavior, deliberate**: folder changes (playlist/
soundboard) hot-swap immediately - `playlist.stop()` → `loadFolder()` →
`start()`. Discord credential changes persist to disk but do **not**
live-reconnect; the status label shows "Restart to apply" instead. The
DAVE/MLS handshake has only ever been verified via the connect-once-
then-shutdown path documented above - a live reconnect-while-connected
path would be new, unverified surface, and this project's whole
discipline is "verified against the real thing," not "the logic looks
right."

### Real bugs found only by actually building and running it (not just reading the code)

- **`juce_add_gui_app` names the output binary after `PRODUCT_NAME`,
  not the CMake target name.** The console app's `juce_add_console_app`
  used the target name (`InkwyrdAudioApp.exe`) despite having the same
  `PRODUCT_NAME "Inkwyrd Audio"` set; switching to `juce_add_gui_app`
  silently changed the real output filename to `Inkwyrd Audio.exe`.
  Confirmed by listing the actual artefact directory, not assumed - a
  guess here would have shipped an installer pointing at a file that
  doesn't exist. Fixed in `installer/InkwyrdAudio.iss`'s
  `MyAppExeName` define.
- **`JUCE_APPLICATION_NAME_STRING`/`JUCE_APPLICATION_VERSION_STRING`
  are not auto-defined by `juce_add_gui_app`** the way a first guess
  (or even some JUCE example comments) might suggest - they have to be
  injected explicitly via `target_compile_definitions` using
  `$<TARGET_PROPERTY:InkwyrdAudioApp,JUCE_PRODUCT_NAME>`/
  `JUCE_VERSION` generator expressions. Confirmed against JUCE's own
  `examples/CMake/GuiApp/CMakeLists.txt` in the fetched source rather
  than guessed - the example's own comment says as much.
- **`DocumentWindow::setContentOwned(component, true)` resizes the
  *window* to fit the *content component's own size*** - and neither
  `SetupComponent` nor `PlayerComponent` called `setSize()` in their
  constructors, so the window silently collapsed to a ~128x128 stub on
  first real launch (confirmed via a real screenshot, not just "should
  work" reasoning - the window was genuinely there, just tiny). Fixed
  by giving each top-level content component an explicit `setSize(...)`
  call at the end of its own constructor.
- **VST3 scanning is genuinely slow enough to matter for a GUI**
  (~15-20s on this dev machine's real plugin folder) - it runs
  synchronously in `initialise()` before the window is even created,
  which is fine (matches the console app's own behavior) but is worth
  knowing before assuming a launched process that hasn't shown a window
  yet has hung.
- **The mute/shuffle button labels didn't reflect state changes made
  by the Stream Deck plugin.** `ControlServer` mutates
  `MasterEngine`/`PlaylistEngine` state directly (an atomic store /
  direct call) with no notification back to `PlayerComponent` - a real
  Stream Deck `toggleMute` command genuinely muted the mic (confirmed:
  the audio-thread behavior was always correct) but the button kept
  reading "Mic: Live" until the user happened to click something else.
  Only caught by actually running `streamdeck-plugin/test-control-client.mjs`
  against the live GUI app and screenshotting the result, exactly as
  the plan's verification step called for - reading the code would not
  have caught this, since each half (ControlServer's mutation,
  PlayerComponent's button text) is independently correct in isolation.
  Fixed by having the existing ~500ms polling `Timer` (already refreshing
  "Now playing") also refresh both button labels every tick.
- **A settings-resave with no Discord fields ever touched showed
  "Restart Inkwyrd Audio to apply changed Discord settings."** - the
  mid-session-Settings code only checked "has a connect attempt already
  happened this run," not "are Discord credentials actually configured,"
  so a beta tester who only ever changes their music folder would see a
  confusing Discord-specific message. Fixed by gating that message on
  `settings.hasDiscordCredentials()`.

### Verified via real upload/run/click testing, not just compiling

Real Windows GUI, real screenshots (window found and captured via
`EnumWindows`/`GetWindowRect`, not assumed on-screen), real files:
first-run Setup with no prior settings file, Browse to a real folder via
the actual native Windows folder picker (typed a real path into it, not
scripted around it), label updates to the chosen path, Save & Launch
enabling correctly, transition to the Player view with a real track
actually playing (`PlaylistEngine` genuinely loaded and started),
soundboard buttons appearing for a real folder of sound files, the real
VST3 scan populating the plugin list with this machine's actually-
installed plugins, Add/Remove on the live chain, Settings reopening
prefilled with the just-saved values, a second Save & Launch hot-
swapping the playlist folder live, clean shutdown via the window's close
button (process actually exits, no hang), and the existing Stream Deck
`test-control-client.mjs` driving `toggleMute`/`toggleShuffle`/
`skipTrack` against the running GUI app with each change visibly
reflected on screen. **Not yet verified**: an actual Discord connection
from the GUI (needs a real bot token/guild/channel, not exercised in
this pass) and the Settings "restart to apply changed Discord settings"
message's accuracy across a real restart.

## Playlist library + two-column player (drop 1 of 3)

Replaced the single music folder with a real playlist library, and
rebuilt the main screen as playlist-left / soundboard-right. Design
decisions were put to the user and answered; see the "Agreed but not yet
built" section below for what's deliberately still outstanding.

- **`src/audio-engine/PlaylistLibrary.{h,cpp}`** - `PlaylistEntry` /
  `Playlist` / `PlaylistLibrary`, persisted one JSON file per playlist
  under `%APPDATA%\Inkwyrd Audio\Playlists\`. Deliberately NOT in the
  settings XML: the user wanted them individually backup-able and
  shareable. An entry is a single file, a **live** folder link
  (re-scanned on use, so files added later appear), or a folder
  **snapshot** (frozen at import so tracks can be removed individually).
  A snapshot is a folder entry with `live=false` carrying its own list,
  so it stays one removable row instead of exploding into N file rows.
- **It lives in the AudioEngine lib, not the app**, specifically so the
  console harness can exercise it headlessly - that's what made 26
  automated checks possible for a feature that's otherwise GUI-bound.
- Writes are **atomic** (`juce::TemporaryFile`); a **newer**
  `schemaVersion` is skipped, left untouched on disk and reported rather
  than being rewritten by older code; missing files are reported via
  `ResolvedPlaylist::missingPaths`, never deleted from the JSON (an
  unplugged drive must not destroy a playlist).
- **`PlaylistEngine` stays single-list.** The app resolves a playlist to
  a `juce::Array<juce::File>` and hands it over. This is why
  `ControlServer.cpp` needed *no changes at all* - its four commands
  still mean "the current list". New API: `setTracks` (no playback side
  effects, so editing the list you're listening to doesn't restart it),
  `crossfadeToTracks`, `crossfadeToTrackInCurrentList`,
  `setShuffleChangedCallback`.
- **`start()` was hardened.** It used to reset `activeDeck = 0` without
  stopping deck 1, so using it to switch lists mid-playback left two
  decks running over each other. It now stops both first, and the header
  says to use `crossfadeToTracks()` for live switching.
- **`skipToNext()` no longer no-ops mid-crossfade** - it collapses the
  in-flight fade and starts the next one, so hammering Skip (or a Stream
  Deck button) stops dropping presses. Flagged to the user as an
  audible behaviour change to judge by ear.
- **`SoundboardEngine` gained the API it never had**: `hasSound`,
  `getRegisteredNames`, `removeSound`, `clearSounds`, `stopAllVoices`.
  This fixed a real leak - changing the soundboard folder cleared the
  GUI's parallel `soundNames` array but never the engine's map, so old
  sounds stayed triggerable from the Stream Deck while invisible in the
  app. That parallel array is now deleted entirely; the grid reads
  `getRegisteredNames()`.
- **Removed `jassertfalse` from `trigger()`** on an unknown name. Stream
  Deck buttons carry free-text names, so a typo is ordinary user error -
  it was aborting Debug builds.
- **Stream Deck compatibility is the acceptance criterion**: sound names
  stay `getFileNameWithoutExtension()` and stay the trigger key, so
  every already-shipped plugin button keeps matching.
- **Migration**: guarded by an explicit `playlistLibraryMigrated`
  setting (not "is the library empty?", so deleting every playlist
  doesn't resurrect the old one), the previous single music folder
  becomes a playlist with one live recursive folder link - exactly what
  `loadFolder` used to do.
- **VST panel moved verbatim** into `VoiceFxComponent` behind a
  `Voice FX...` button. A pure move, not a redesign - the user deferred
  designing its permanent home on the main screen.

### Verified

26 headless checks via `INKWYRD_SELFTEST=1` on the console harness
(JSON round-trip, dedup across a linked folder and a file inside it,
missing files reported, duplicate names suffixed, future schemaVersion
skipped and left intact, garbage JSON survived, rename collision
refused, and the engine's "crossfade to an empty list is refused"
guarantee). Plus a real launch against a synthetic legacy settings file
confirming migration produced the right JSON and the right UI.

**GUI click automation proved unreliable here** - `SetForegroundWindow`
silently fails (Windows blocks foreground stealing), so `CopyFromScreen`
captured whatever window was actually on top instead of the app. Use
**`PrintWindow` with `PW_RENDERFULLCONTENT` (flag 2)**, which captures a
window's own pixels even when occluded. Synthetic clicks also minimised
the window once, so treat click-driving as best-effort and prefer
headless verification for anything load-bearing.

## Drag and drop from Explorer (drop 2) - shipped

`PlaylistPanel` implements `juce::FileDragAndDropTarget`. Two things
about JUCE's Win32 file-drop path were **read out of
`juce_ComponentPeer.cpp` rather than assumed**, and both shape the
design:

- `findDragAndDropTarget()` hit-tests to the component under the pointer
  and then walks **up** through `getParentComponent()`. So implementing
  the interface once on the panel catches drops over the playlist list,
  the track list and the buttons alike - there is no need to make either
  `ListBox` a target, and a drop that lands in the gap between them
  still does something sensible instead of being swallowed.
- The `x, y` handed to `fileDragMove`/`filesDropped` are already in the
  **target component's** coordinate space (`newTarget->getLocalPoint`),
  not the window's. `playlistRowAt()` converts panel coords to ListBox
  coords before calling `getRowContainingPosition`.
- `filesDropped` is delivered via `MessageManager::callAsync`, so it's
  safe to open a modal dialog from it (which the folder path does).

Behaviour: dropping onto a playlist ROW targets that playlist even if
it isn't the selected one; dropping anywhere else targets the selected
one; dropping when the library is empty creates a playlist named after
what was dropped rather than being a dead end. Non-playable files are
filtered via the new `PlaylistLibrary::isPlayableFile()` (shared with
`addFiles`, so the UI can't drift out of step with the engine about
what's playable), and a drop containing *nothing* playable says so
rather than silently doing nothing. Dropped folders go through the same
link-vs-snapshot prompt the "Add folder..." button uses - now factored
into `addFoldersWithPrompt()`, which asks **once** for a whole batch
rather than once per folder.

### The real bug drop 2 exposed: editing the list you're listening to

`setTracks()` resets `nextOrderIndex` to 0 and reshuffles. That is
correct for a deliberate switch to a different playlist and **wrong**
for an in-place edit: dropping one track onto the playlist that's
currently playing would have sent it back to the top of the list (with
shuffle off) or re-randomised everything still to come (with shuffle
on). The plan for drop 2 said to just call `setTracks()`; that would
have shipped the bug.

New `PlaylistEngine::updateTracksPreservingOrder()` instead:
- **Shuffle off** - take the playlist's own order outright and resume
  immediately after whatever is playing.
- **Shuffle on** - keep the existing permutation, drop entries that are
  gone, and splice new ones into the part of the order that *hasn't
  played yet* (so a track dropped in mid-session can still come up this
  cycle) while leaving the already-played part untouched.
- Removing a track that had already played slides the cursor back with
  it, so the not-yet-played set stays correct.

Wired up as `PlaylistPanel`'s `onPlaylistEdited(Uuid)` ->
`InkwyrdAudioApplication::handlePlaylistEdited()`, which ignores edits
to any playlist that isn't the active one. The **Refresh button now
fires it too** - re-scanning a linked folder previously updated the
track list on screen while the thing actually playing carried on with
the old files.

Two smaller fixes made while in here:
- The `onLibraryChanged` callback `PlayerComponent` passed to
  `PlaylistPanel` was an empty lambda, and the add-files/add-folder
  buttons only called `refreshTracks()` - so **adding tracks through the
  buttons never reached the engine either**. Same fix covers both.
- Every async `FileChooser`/`AlertWindow` callback in the panel captured
  a raw `this`. Hitting **Settings** while one was open destroys the
  `PlayerComponent` (and with it the panel), so answering the dialog
  afterwards would use freed memory. All five now capture a
  `juce::Component::SafePointer` and bail if the panel is gone.

### Verification

`PlaylistPanel.cpp` is compiled into the **AudioEngineTest** target so
the self-test can drive `filesDropped()` directly - a JUCE Component
doesn't need a peer or a desktop window to be laid out and receive the
call. Real Explorer drags can't be automated from outside the process
(JUCE registers an OLE `IDropTarget` via `RegisterDragDrop`; there's no
`WM_DROPFILES` handler to post to, and the `IDropTarget` pointer from
`GetProp` is only valid inside the owning process), so the OS handoff
itself is the one part left for manual confirmation. Everything from
`isInterestedInFileDrag` inward is covered headlessly, including the
row-targeting coordinate maths and the write-to-disk.

`INKWYRD_SELFTEST=1` is now **87 checks** (26 before drop 2, 48 after it,
the rest added by drop 3 - which compiles `SoundboardGridComponent.cpp`
into the test target for the same reason).

## Assignable soundboard slots (drop 3) - shipped

The board used to BE the contents of the sound-effects folder,
alphabetically - so adding one file shifted every button along by one,
and there was nowhere to keep a name or a colour. New
`src/audio-engine/SoundboardLayout.{h,cpp}` holds a fixed array of slots
(default 24, growable to 256) persisted to
`%APPDATA%\Inkwyrd Audio\soundboard.json`, alongside the Playlists
folder. Same conventions as `PlaylistLibrary`: `schemaVersion`, a newer
file left strictly untouched and reported, atomic writes via
`juce::TemporaryFile`, every mutator saving immediately.

Storage is **sparse** - only filled slots are written, each carrying its
own `index` - so changing the board size can't shift everything along.
The model deliberately stores colour as a plain `juce::uint32` ARGB
rather than a `juce::Colour`, so the AudioEngine library doesn't have to
take a dependency on `juce_graphics`; the GUI wraps it.

**Stream Deck compatibility is the acceptance criterion**, and
`ControlServer.h/.cpp` is again untouched. A slot's NAME is what
`SoundboardEngine` registers it under and what a Stream Deck button's
payload carries, so:

- Migration (`importFolder`) keeps the old alphabetical order and names
  each sound `getFileNameWithoutExtension()` - exactly what the old
  folder scan produced. Verified live: all four commands driven through
  `test-control-client.mjs` against a running app after migration,
  including triggering a migrated sound by its old name.
- Names must be unique, because the engine keys sounds by name - a
  duplicate would make one of them untriggerable. `assign()` auto-
  suffixes " (2)"; `rename()` refuses a collision and says why.
- Renaming a slot therefore has to **re-register** with the engine, not
  just repaint. Recolouring doesn't.

Other behaviour worth not re-deriving:

- **Import is non-destructive.** `importFolder` only fills FREE slots and
  skips files already on the board, so re-importing the same folder adds
  nothing and never rearranges a board someone set up by hand. The
  sound-effects folder field in Setup is relabelled "Sound effects folder
  to import" and now only ever adds.
- **A slot whose file has gone stays on the board** (shown as
  "(file missing)" in a red-ish tint) but is NOT registered with the
  engine, so pressing it is a no-op rather than a failed read
  mid-session. An unplugged drive must not silently wipe a board layout.
- **Shrinking the board never discards a sound**: `setNumSlots` stops at
  the last filled slot and returns what it actually settled on, and the
  UI explains why when it did less than asked.
- **A multi-file drop overwrites only the slot aimed at**, then fills
  gaps after it - it can't wipe out sounds further along the board.
- Right-click is handled by a `SlotButton : juce::TextButton` subclass
  that deliberately does NOT call through to `TextButton::mouseDown` for
  a popup click - letting it register a press would fire the sound as
  well as open the menu.

**The bug the self-test caught here**: `importFolder` was written
non-recursive, mirroring the old folder scan. That is the exact trap that
once made a music folder look empty because every track sat in per-album
subfolders. It now goes through the shared
`inkwyrd::scanFolderForAudio(..., recursive)` the playlists use. Because
that sorts by full path, a flat folder - what every existing user has -
imports in an identical order, so Stream Deck buttons still line up.

Deferred, deliberately: dragging a slot to a different position (assign
and clear is the workaround), and per-slot volume / loop / stop-on-
retrigger.

## Fixes from the first real beta.5 session (worth not re-deriving)

- **Monitor now defaults to OFF unconditionally.** It used to be
  `setLocalMonitoring(!settings.hasDiscordCredentials())` - on whenever
  Discord wasn't configured - reasoning that local-only mode would
  otherwise be silent with nothing explaining why. That produced exactly
  the surprise it was meant to prevent: launching with a cleared bot
  token started playing out of the speakers immediately, which is the
  thing the user had specifically asked to never happen. The silence
  problem is now solved by SAYING SO: `PlayerComponent` shows an orange
  "Monitor is off, so nothing is audible" hint, and only when that's
  actually true (no Discord configured) - with Discord set up, Monitor
  off is the correct normal state and nagging about it would be noise.
  **The regression was visible in this session's own verification
  screenshot and went unnoticed** - when a screenshot is taken to check
  a change, read the whole window, not just the part that changed.
- **Play/Stop.** There was no way to stop playback at all - only Skip and
  Shuffle - so a playlist that auto-started on launch could only be
  silenced by quitting. `PlaylistEngine::pause()`/`resume()`/
  `isPlaying()`; `pause()` collapses an in-flight crossfade first, or
  resuming comes back with two decks stuck at partial gain.
- **Deleting the playing playlist now stops the audio.** The engine holds
  its own copy of the track list, so it happily played a deleted playlist
  forever with nothing on screen owning it. `PlaylistPanel::deleteSelected`
  now calls `notifyEdited(id)`, and `handlePlaylistEdited` treats
  "active playlist, but `findById` returns null" as delete-and-stop.
- **Discord settings usually no longer need a restart.**
  `discordConnectAttempted` was set at startup even when there were no
  credentials to connect with, so pasting a token into Settings
  afterwards left the app insisting on a restart it didn't need. Renamed
  `discordConnectStarted` and set inside `startDiscordConnectIfConfigured`
  where a connect really happens. When a restart IS genuinely required
  (credentials changed after a connection was already made), the app now
  offers a "Restart now" button - which relaunches via a detached
  `cmd /c ping ... & start ""` because the single-instance guard would
  otherwise make the replacement quit on sight.
- **Every modal dialog is now anchored to a component** via
  `gui/Dialogs.h`. Without an associated component JUCE centres a message
  box on the PRIMARY display - on a multi-monitor setup that can put a
  modal dialog on a different screen from the app, and being modal it
  swallows every click on the main window. That reads exactly like the
  app having frozen: nothing in Inkwyrd Audio responds, other programs
  are fine. This is a *candidate* explanation for the reported freeze,
  not a confirmed one.

## The "app froze" report - what was ruled OUT, and the instrumentation added

A real report of "audio pausing, and I couldn't click anything in the
app but other programs were fine". Not reproduced. What measurement
actually established, so none of it gets re-derived:

- **Recursive folder scanning is NOT the cause.** `activatePlaylist`
  does a `library.resolve()` and then `updateWarningBanner()` does a
  second one of the same playlist, and clicking a playlist row does
  another - all synchronous on the message thread, which looked damning.
  Timed against the real configured folder: 4 files, 3 ms. Not it.
- **File opening is NOT the cause.** `createReaderFor` on the user's real
  15 MB MP3s: 3-5 ms. `PlaylistEngine::start()` blocks the calling thread
  for ~25 ms, `skipToNext()` ~11 ms.
- **The 1210 ms of silence at track start is NOT a bug.** Measured via
  `INKWYRD_TIMELOAD` (see below) and initially assumed to be
  `BufferingAudioSource` under-running, which would have justified a
  whole preload-the-next-deck redesign. A warm-up sweep killed it: the
  silence was **exactly 1210 ms regardless of how long the source was
  given to buffer** (0/250/500/1000/2000 ms), and the same harness
  reports 0 ms on files known to start at full amplitude. It is those
  ambient tracks' own quiet intro. **A fix was written and discarded on
  this evidence** - the sweep is the only reason it wasn't shipped.

Added instead of a guessed fix:

- **`MessageThreadWatchdog`** (`src/app/`) logs any message-thread stall
  over 300 ms, with its real duration. It immediately earned its place by
  catching something nobody was looking for: **the VST3 scan blocked the
  UI thread for ~18 seconds at every launch.** That was a genuine
  "the app is unresponsive" defect in its own right, and matched an
  earlier "took about a minute to launch" report. Fixed - see the VST3
  scan section above. The watchdog's 18,222 ms and the scan test's
  18,268 ms were measured independently and agree.
- **`INKWYRD_TIMELOAD="fileA|fileB"`** on the AudioEngineTest binary
  times reader creation and message-thread blocking, and measures how
  long output stays silent after a load. Keep it: it is what disproved
  the buffering theory.

**If the app appears frozen and the watchdog logs NOTHING, the message
thread was never blocked** - look at off-screen modal dialogs first (see
`gui/Dialogs.h`), because that swallows input without blocking anything.

## Launching the app for verification - read this first

**A second copy of the app exits instantly with code 0 and an empty
log.** `moreThanOneInstanceAllowed()` is false, so JUCE detects the
running instance, **skips `initialise()` entirely, calls `shutdown()`,
and returns 0**. There is no error, no crash dump, no log line - it looks
exactly like a silent startup crash, and it cost two separate debugging
detours in one session (once because the user's own installed copy was
running, once because they had relaunched it).

Before concluding the app crashed at startup, run
`Get-Process | Where-Object { $_.ProcessName -like '*Inkwyrd*' }`.

To launch a second copy deliberately, set
**`INKWYRD_ALLOW_MULTIPLE_INSTANCES=1`** - an opt-in escape hatch added
for exactly this. It contends for the control-server port (logged, then
ignored) and shares the audio device, which is fine for checking the UI.

**Also: the app writes to `%APPDATA%\Inkwyrd Audio\` - the same place
the user's real settings, playlists and soundboard live, including their
bot token in plaintext.** Back that directory up before any launch test
that seeds a synthetic config, restore it afterwards, and check the
user's app is not running first: a test script that overwrites the
settings file while their session is live will strip their credentials
from disk. That happened once in this session and had to be restored
from a backup taken minutes earlier.

Copy the backup's CHILDREN into place when restoring
(`Get-ChildItem $bak | ForEach-Object { Copy-Item -Recurse -Force ... }`),
not the folder itself - `Copy-Item -Recurse $bak $dir` nests the backup
inside the target when the target exists.

## The VST3 scan no longer freezes startup

`MessageThreadWatchdog` caught this on its first run: **the plugin scan
blocked the message thread for ~18 seconds at every launch**, because
`initialise()` called `PluginScanner::scan()` directly.
`PluginDirectoryScanner` loads every plugin binary on the machine to read
its description, so this is inherent to scanning, not a bug in the loop.
It matches an earlier user report of the app "taking about a minute to
launch".

Two changes, and the cache is the one that matters most:

- **The scan result is cached** to `%APPDATA%\Inkwyrd Audio\plugins.xml`
  via `KnownPluginList::createXml()`/`recreateFromXml()`, written
  atomically through `juce::TemporaryFile` like the playlist and
  soundboard files. Measured on the dev machine's 40 plugins:
  **a real scan takes 14-18 seconds; restoring the cache takes 7 ms.**
  A normal launch now does no scanning at all.
- **A real scan runs on its own `std::thread`**, joined in `shutdown()`.
  It only happens on a first run (empty cache) or an explicit **Rescan**
  in the Voice FX panel. The Voice FX button is *disabled* and reads
  "Scanning..." while one is in flight - not just relabelled, because the
  scan is writing to the same `KnownPluginList` the panel would be
  instantiating plugins from. `PlayerComponent::setAvailablePlugins()`
  also closes an open Voice FX panel, since its rows are built once at
  construction and can't grow.

`PluginScanner::scan()` and `restoreFromCache()` both now
`sort(sortAlphabetically)`. That was originally just to make a cached
list and a scanned list come out *identical* rather than merely
equivalent - the cache test caught a difference in order - but it also
makes the Voice FX list findable instead of filesystem-ordered.

**Measured end to end after the fix** (Release, cache present): the main
window appears in **4.5-4.8 s**, down from ~18 s of frozen UI. The
watchdog now reports a single ~4.3-4.6 s stall, and permanent startup
phase logging (`[App] startup: ... took N ms`, only logged above 100 ms)
attributes it: **opening the audio device ~3.0 s** and **creating the
first window ~1.6 s**. Both are platform costs - WASAPI device
enumeration and JUCE's first window/graphics init - not repeated waste
like the scan was, so they were left alone. If that last few seconds ever
matters, the lever is showing the window BEFORE opening the audio device
so the app appears at ~1.6 s; `showPlayer()` currently depends on the
device state (warning banner, monitoring default), so that reorder is not
free.

**`INKWYRD_CACHETEST=1`** on the VstHostingTest binary does a real scan,
saves and restores the cache, and checks the restored list against the
scanned one **as a set** before checking order, so a missing plugin is
never mistaken for a reordering. It also covers a missing and a corrupt
cache file, both of which must degrade to "no plugins known yet" (which
the app treats as "scan in the background") rather than crashing.

## Volume: master fader, per-track trims, per-button trims

Three separate controls, deliberately modelled differently:

- **Master** is a FADER: 0-100%, applied in `MasterEngine`'s callback to
  the finished mix, so it affects local monitoring AND what Discord
  receives. Ramped from the previous block's value
  (`applyGainRamp`) rather than applied flat, or dragging it steps the
  gain between blocks and clicks. Persisted in `AppSettings`.
- **Per-track** and **per-soundboard-button** are TRIMS: dB, -24..+6,
  0 = untouched. They exist to fix material that was exported at the
  wrong level, not to mix with.

**Per-track trims are keyed by FILE, not by (playlist, file).** A track
exported hotter than everything else is loud wherever it appears, so
turning it down once fixes it everywhere - and, importantly, a
folder-linked playlist has no per-track rows of its own to hang a setting
off, so a per-playlist model would have left exactly the common case
uncovered. Stored in `TrackGainStore`
(`%APPDATA%\Inkwyrd Audio\track-gains.json`), 0 dB stored as *no entry*
so an untouched library has an empty file. Keys are lowercased: Windows
paths are case-insensitive and the same track reached two ways must not
end up with two trims.

`PlaylistEngine` takes a `setTrackGainProvider()` callback rather than
owning a map, and folds the answer into the deck gain **alongside** the
crossfade curve (`cos(t) * currentTrackGain`), so a trim and a fade
multiply rather than one overwriting the other. `refreshTrackGains()`
re-applies them so dragging a slider is audible on the track that is
already playing. `getCurrentTrackGain()` exists so the self-test can
assert the trim reached the deck, not merely that nothing crashed.

Soundboard trims live on the slot and are passed to
`SoundboardEngine::registerSound(name, file, linearGain)`, applied at
trigger time - these are one-shots, so there is nothing sensible to do to
a clip already halfway through.

**`soundboard.json` went to schemaVersion 2** for the trim and the
picture. An older build then reads it as "newer version", leaves it
strictly alone and reports it, rather than rewriting it and silently
dropping both. `track-gains.json` is a new file at version 1, so no
compatibility question arises.

### The volume bars

Both the soundboard buttons and the playlist's track rows draw a small
level bar, and clicking the BAR opens a slider (`gui/VolumeCallout.h`,
shared so the two can't drift apart) while clicking elsewhere does the
normal thing. Two details that are easy to get wrong:

- **The bar has a tick at unity.** The range is -24..+6 dB, so an
  untouched item sits at 80% of the bar and reads as "turned up loud"
  without one. Against the tick it reads as "at the mark". Untouched also
  draws dimmer; boosted draws amber, so "louder than recorded" and
  "quieter than recorded" are distinguishable at a glance.
- **The track row's hit test uses the ROW width, not the ListBox width**
  (`PlaylistPanel::trackRowWidth()`). Once the list scrolls, rows are
  narrower by the scrollbar, and testing against the ListBox would put
  the clickable area a scrollbar's width right of the visible bar.

`SlotButton` had to stop being a `TextButton`: a background image, a
label over it and a level bar do not survive the LookAndFeel's own
painting, and one rectangle now has to distinguish three different
presses (fire / menu / volume), which `Button::onClick` can't express.
Background images are decoded once into a cache keyed by path - a grid of
photographs would otherwise decode them on every repaint - and cached
even when decoding FAILS, so a bad file isn't retried forever.

Adjusting a button's volume deliberately does NOT call `notifyChanged()`:
that rebuilds every button, which would destroy the one the callout is
anchored to while it is still open. It re-registers with the engine and
repaints just that button instead.

### INKWYRD_RENDERTEST

`INKWYRD_RENDERTEST=<out.png>` on the AudioEngineTest binary paints the
soundboard grid and the playlist panel **offscreen** via
`createComponentSnapshot()` and writes them side by side.

This exists because the app shares `%APPDATA%` with the user's live
session, and seeding a fixture there while they are using it has already
cost one accidental clobbering of their real settings (see the launch
notes above). Painting the components headlessly verifies the actual
paint code - bars, ticks, background pictures, colours - with zero risk
to their data and without needing their app closed.

## Transport: Pause, Stop, Fade out, and the crossfade toggle

Three distinct things that all sound like "stop", kept distinct:

- **Pause** keeps the position. **`hardStop()`** deliberately does not -
  it clears `currentTrackFile` and resets `nextOrderIndex`, so Play
  starts the list from the top. That is the difference that makes it a
  stop rather than a second pause, and the button labels say so
  ("Pause" only appears once a real Stop sits next to it).
- **`fadeOutAndStop(seconds)`** ramps `fadeGain` 1 -> 0 on the existing
  30 ms timer and then calls `hardStop()`. Both **Play and Pause cancel a
  fade in progress** and restore full gain - otherwise resuming comes
  back quieter than it went away with nothing on screen explaining why.
  It is a no-op when nothing is playing.
- It fades the MUSIC, not the mic. A button sitting next to Stop that
  fades the host out mid-sentence would be a surprising thing; the master
  fader is there for taking everything down.

**`applyDeckGains()` replaced `applyCrossfadeGains()`.** Three separate
things now multiply into each deck's gain - the crossfade curve, the
track's own trim, and any fade-out - and having them applied from four
different call sites is exactly how they end up fighting each other.
One function decides, everything else calls it.

**Crossfade off** is not "a crossfade of length zero". `beginCrossfadeTo`
takes a separate straight-cut path that stops the outgoing deck and
starts the incoming at full. The outgoing deck is stopped rather than
left to run out because the same path serves a manual **Skip**, where
letting the old track finish naturally would leave it playing underneath
for minutes. The end-of-track look-ahead also changes:
`transitionLookAheadSeconds()` returns the crossfade length when fading,
and 0.05 s when cutting - not zero, because the timer only ticks every
30 ms and a gap would open.

`crossfadeDurationSeconds` was a `const` member; it is now
`crossfadeSeconds`, clamped to 0.5-15 s, with the enabled flag and the
fade-out length all persisted in `AppSettings`.

## Per-track fade lengths, and why not "wiring"

The user asked whether to build a **wiring system** - linking specific
tracks in specific orders with a crossfade length assigned to each
pairing - or to attach a length to each adjacent pair as they sit in the
playlist order. The answer given, and built, was **neither**: a fade
length per TRACK.

The reasoning is worth keeping, because the wiring idea will sound
appealing again:

- It is **cheap to implement**, which is the misleading part.
  `beginCrossfadeTo` already knows both files at the moment a transition
  starts, so a pair-keyed lookup is a handful of lines. Implementation
  cost is not the argument against it.
- **Shuffle is.** Playlists shuffle by default - the randomiser is a
  headline feature - so a configured pairing mostly never comes up. To
  make wiring meaningful it would have to override shuffle, at which
  point there are two competing ordering systems.
- The use case wiring would serve, "these tracks always segue as a
  suite", **already works**: a playlist with shuffle turned off is a
  fixed order with fixed transitions, today, with no new concept.
- Per-POSITION (a length attached to "the gap between rows 3 and 4") is
  worse still: positions shift the moment a track is added or the list is
  shuffled, so the setting silently attaches to a different transition.

A length per track survives all of that - "this one ends on a long tail"
is true of the track wherever it lands - and is N settings rather than
N-squared relationships.

Mechanically: the length is asked of the **outgoing** track, since a
transition is that track leaving. `transitionLookAheadSeconds()` returns
it too, because a track has to start handing over exactly that far from
its own end. The value is captured into `activeCrossfadeSeconds` when the
fade begins, so changing a setting mid-fade can't make the ramp jump. 0
means "use the global crossfade length", and the slider says **Default**
there rather than "0.0 s", which would read as "cut straight over".

`TrackGainStore` became **`TrackSettingsStore`** (`track-settings.json`)
once it held more than gains, with entries as objects rather than bare
numbers. It reads the old `track-gains.json` when the new file is absent,
so trims set in beta.7 survive the upgrade, and leaves the old file alone
- the first change writes the new one. Only non-default fields are
written, so a track with a trim and no fade doesn't claim a fade of zero.

## The beta.8 silence bug, and the test gap that let it ship

**Symptom:** playing a track crossfaded straight into the next one and
then went silent a few seconds later. Reported from real use, one release
after it shipped.

**Cause, entirely self-inflicted:** `finishCrossfadeNow()` flips
`activeDeck` to the incoming deck and then applies gains. beta.8 replaced
its direct `setGain(currentTrackGain)` with the new `applyDeckGains()`
**without moving `crossfading = false` above the call**. `applyDeckGains()`
branches on that flag, so it took the crossfade branch at t=1 and handed
the deck that had just become active `cos(90 degrees)` - zero. Every
completed crossfade landed on silence.

Order in that function is not cosmetic. The comment there says so.

**Why 155 checks missed it.** Every one of them drove the engine by
calling methods and inspecting state, and **not one ever let a crossfade
run to completion** - that needs `juce::Timer` to fire, which needs a
pumped message loop. The tests could only ever observe a fade *starting*
(`skipToNext` then `isCrossfading()`) or being *cut short* (`pause()`,
which re-applies gains afterwards and would have masked the bug anyway).
The failure lived exactly at the moment none of them reached.

**The fix for the gap**, not just the bug: a real playback check that
writes two test tones, prepares the engine, pulls audio from a background
thread at roughly real-time pace while the message loop runs, and asserts
the output is still non-silent **after a crossfade completes**. It needs
`JUCE_MODAL_LOOPS_PERMITTED=1`, set on the test target only (never the
app, where modal loops are a hazard).

Verified by reintroducing the bug: the new check fails, and the other 162
still pass. A regression test that has never been seen to fail is not
known to test anything.

**Worth generalising:** this project's engine is timer-driven, so any
behaviour that happens *at the end of a timed process* - a crossfade
completing, a fade-out reaching zero, an end-of-track transition - is
invisible to state-poking tests. Those need the pumped-loop harness.

## Looping, and the end-of-track problem underneath it

**Loop track** repeats the current track rather than starting the
playlist over - the case is a single ambient bed left running. Skip is
unaffected: looping only governs what happens when a track reaches its
own end.

The gap between repeats is 0-10 s. **Zero is not a special case**: it
hands over through the normal transition path to the same file, so with
crossfade on the track dissolves into itself and loops seamlessly, and
with crossfade off it cuts straight round. A gap greater than zero
instead lets the track play right OUT and then holds silence - handing
over early the way a normal transition does would eat the end of the
track and then add a gap on top of it.

### The real bug this exposed

`AudioTransportSource` **stops itself** when it reaches the end of its
source. The old end-of-track check was `if (! isPlaying()) return;`
followed by "is the remaining time small?", which means a deck that has
already finished was read as "not playing, nothing to do".

With a 3 s crossfade look-ahead that never mattered - the transition
always fired seconds before the end. But **beta.8's crossfade-off mode
uses a 50 ms look-ahead**, and the transport can finish and stop itself
between two 30 ms timer ticks, which would leave playback dead at the end
of the first track. Looping made it obvious because a gap-based loop has
to wait for the end deliberately.

Fixed with `hasReachedEndOfTrack()`, which treats "stopped while playback
was asked for" as finished, plus a `playbackRequested` flag - because
"the deck isn't playing" otherwise means either "it finished" or "you
pressed Pause", and those want opposite responses. Every place that
starts or stops playback maintains that flag; **`pause()` in particular
must clear it**, or Pause instantly starts the next track.

A length of zero (a file that never loaded) counts as neither playing nor
finished, so a bad file can't send the engine racing through the whole
playlist in a few ticks.

### The test harness needed fixing too

The first attempt at a looping test failed for a reason worth recording:
the audio-pulling thread slept 11 ms per 512-sample block, and
**Windows' default timer granularity is ~15.6 ms**, so it played audio at
about three-quarters speed. A two-second tone hadn't finished after two
and a half seconds of test time, and every timing assertion was
measuring the wrong thing. The pullers now pull however many blocks the
wall clock says are owed rather than trusting sleep_for.

## Voice FX: chosen plugins, and their own editors

Two complaints, both fair, both fixed:

**1. It listed every VST3 on the machine.** The app scanned the whole
system folder, which on a working machine is dozens of plugins - almost
none of which anyone would put on a microphone - and cost 15-20 seconds
on a first launch. Now there is an **Add VST3...** button that opens a
file chooser at the system plugin folder, and only what the user picks
goes on the list. `PluginScanner::addPluginsFromFile()` uses
`VST3PluginFormat::findAllTypesForFile` on ONE file (a single .vst3 can
legitimately contain several plugins, hence the count return value).

Stored in `voice-plugins.xml` via the same `KnownPluginList` XML
round-trip the cache used. **Deliberately a new filename**: reusing
`plugins.xml` would have shown an upgrading user all 40 scanned plugins
again, which is precisely what they asked to be rid of. The old file is
left alone, just unused.

The whole background-scan machinery from beta.6.1 is gone from the app -
no scan thread, no "Scanning..." button state, no startup scan at all.
`PluginScanner::scan()` remains for the standalone VstHostingTest.

**2. Adding a plugin loaded it at its defaults with no way to change
anything**, which for an EQ or de-esser is close to useless. Adding a
plugin now opens **the plugin's own interface** in a `PluginEditorWindow`,
and every plugin in the chain has an **Edit** button to reopen it. A
plugin with no interface of its own gets `GenericAudioProcessorEditor`,
so everything is at least adjustable.

**The lifetime rule that matters**: the editor belongs to the plugin
instance, so an open editor window MUST be closed before that instance
leaves the chain. `VoiceFxComponent::removeFromList` never touches the
chain, Remove closes the editor first, and the destructor closes them
all. `PluginChain::getPlugin()` is message-thread-only and its pointer is
valid only until removal - the header says so.

`PlayerComponent` no longer carries a copy of the plugin list. The panel
reads it straight from `PluginScanner`, because a second copy of the
truth is how the two drift apart.

### Verified

`INKWYRD_PICKTEST=<path.vst3>` on the VstHostingTest binary runs the
whole path against a real plugin: one chosen file yields a description,
a duplicate add is refused with a reason, the list survives
save/restore, a non-plugin file is refused, removal works - and then it
instantiates the plugin, creates its editor, checks the size is real,
and destroys it again, which is where a lifetime mistake would show up.
Confirmed against Bertom Phantom Center 2: its own editor, 425x271.

Then verified in a real launch of the Release build, driven by real
mouse input (a synthetic `element.click()` equivalent would not have
exercised focus properly - see the note on that above): the panel opens
empty rather than listing 40 plugins, **Add VST3...** lands on
`C:\Program Files\Common Files\VST3`, picking Bertom Phantom Center 2
puts it on the shelf and writes `voice-plugins.xml`, clicking it adds it
to the chain and opens **its own GUI** (sliders, preset gear, vendor
branding - not a generic parameter list). Startup was 4.7s with
`0 voice FX plugin(s) in your list` in the log, confirming no scan
happens at all now.

The lifetime paths were exercised deliberately, since that is where this
would go wrong: Edit with the editor already open brings it forward
rather than stacking a second window; **Remove with the editor open**
closes the editor and the app survives; closing the whole panel with an
editor open closes both and leaves the chain intact (reopening still
showed the plugin in the chain); **Forget** empties the shelf and the
XML while leaving the chain alone, as designed.

**One real bug found this way and fixed** (commit 121ef49): adding the
first plugin to the chain showed its row but not the hint line
explaining what the chain is and that Edit opens the plugin's own
window. `rebuildChainListUI()` made the hint visible without ever giving
it bounds, because it only re-laid the rows instead of calling
`resized()` - and showing the hint changes how much vertical room the
list gets. It appeared on a *reopen* of the panel, since the
constructor's own `resized()` runs after the rebuild there, which is
exactly why reading the code would not have caught it.

### Plugin settings are saved as the plugin's own presets

Asked whether the live chain and each plugin's state should persist
across restarts. The user's call: **no** - "users will have to make
presets in the VSTs themselves to save settings, same as they would do
if using them in a DAW." So the chain stays session-only by design, not
by omission. This avoids instantiating plugins during startup (time
cost) and avoids a badly-behaved plugin being able to block launch,
which was the real risk of the alternative.

## Agreed but not yet built

- **Host-selectable Opus bitrate.** `DiscordAudioSender::kDefaultBitrate`
  is currently a fixed 64000 (dropped from 128000 during beta testing -
  128k is a lot of sustained upstream for a home connection, and the
  host is usually also in the call sending their own voice). The user
  explicitly wants this exposed as a setting when the feature pass
  happens, so the host can pick their own quality/bandwidth tradeoff.
  It's a named constant specifically so that's a small change.
- **Per-playlist track position across restarts.** Currently
  session-only (`lastPlayedByPlaylistId` in the app, keyed by id and
  storing a FILE not an index, because shuffle reshuffles the order on
  wrap). A `"lastPlayed"` field is an additive, schema-v1-compatible
  change.
- **Crossfade duration** is a `const` member and doubles as the
  end-of-track look-ahead, so per-playlist fade times need care around a
  live ramp.
## Winamp-style multi-window layout (in progress)

The user's chosen direction after drop 3: instead of one fixed window,
five independent windows that can be dragged apart and snap magnetically
back together - Player (transport + a "digital screen" Now Playing
readout, planned), Playlist (tracks of whatever's currently playing),
Library (playlist management + a planned "master list" of every track
ever added), and Voice FX/Soundboard promoted to hideable satellite
windows toggled from the Player window.

Three things settled explicitly before building, since each forks the
whole approach:
- **Layout first, theme later** - re-confirming the standing agreement
  from when this was first scoped (see the feasibility notes this
  replaced): the black/dark-green skin is its own later drop, after this
  one ships and is verified.
- **True live-drag magnetism** over snap-on-drop, accepting the cost:
  custom (non-native) title bars on all 5 windows, so a drag can be
  intercepted - which means giving up Windows Snap Layouts, Aero Shake,
  and some native accessibility on all 5. Not yet built (Phase 2).
- **Playlist window is display-only** - shows the currently-playing
  list, double-click jumps to a track, same as before. All playlist
  editing (add/rename/delete/reorder) stays in the Library window only.

### Phase 0 - window-manager groundwork (shipped)

New `src/app/gui/WindowSnapping.h/.cpp`: pure-geometry `snapRectangle()`,
no `Component`/peer dependency - snaps a candidate rectangle's edges to
screen edges and/or a list of obstacle rectangles within a threshold.
This is the one function both today's screen-edge case and Phase 2's
multi-window magnetism will share. Covered by `INKWYRD_SNAPTEST=1` on
`AudioEngineTest` (screen-edge snap, single obstacle, no-snap-when-far,
multiple obstacles - confirms the near obstacle wins, not the far one).

New `src/app/gui/WindowLayoutStore.h/.cpp`: converts the whole layout
(bounds + visibility per window, keyed by a stable windowId string) to/
from one JSON blob - `AppSettings` only stores flat scalars, so this is
a single new string key (`getWindowLayoutJson()/setWindowLayoutJson()`)
rather than one key per field. `clampToNearestDisplay()` repositions
(never resizes beyond what the target display can hold) a rectangle from
a since-disconnected monitor back onto a currently-connected one, so a
laptop undocked from a multi-monitor setup doesn't come back up with a
window stranded off-screen.

New `src/app/gui/DetachableWindow.h/.cpp`: `class DetachableWindow :
public juce::DocumentWindow`, the shared base every window in the layout
uses. Persists its own bounds (debounced 800ms after the last
`moved()`/`resized()`, so a live drag doesn't hit disk on every pixel)
and visibility (immediately, on `visibilityChanged()` - a show/hide
toggle is one deliberate click, nothing to coalesce) to
`WindowLayoutStore`, and restores + clamps them at construction. A
static registry of every currently-constructed instance
(`getActiveWindows()`) exists for two reasons: Phase 2's magnetic
snapping will need to check every sibling's edges, and
`InkwyrdAudioApplication::showSetup()` needs to hide every window in the
layout before Setup takes over (see the crash risk below).

`MainWindow` converted to `DetachableWindow` first, proving persist/
restore/clamp on the one window that existed at the time, before
multiplying the base into five.

**A real bug found by the launch test, not by reading the code**:
`setContentOwned(component, true)` - `true` meaning "resize the window
to fit the content's size" - silently overwrote every restored window
size on every launch. `DetachableWindow`'s constructor correctly
restored e.g. the Player window to `(100,100,700,360)` (confirmed by
direct instrumentation of `getBounds()` at each step), but then
`setContentOwned(playerComponent, true)` immediately re-fit the window
back to `PlayerComponent`'s own hardcoded `setSize(640,320)`, via JUCE's
`ResizableWindow::childBoundsChanged()` calling `setSize()` internally -
which changes only width/height, never position, which is exactly why
POSITION kept restoring correctly while SIZE silently didn't, and why it
took real instrumentation (not guessing) to separate the two. Fixed by
passing `false` in all 5 window constructors: `resized()` is still
always called and still stretches the content to fill whatever the
window's real (restored or default) size is, but the window's own size
is no longer clobbered by the content's construction-time default. Each
window's `defaultXxxBounds()` deliberately matches its content's own
`setSize()` value, so first-launch sizing looks identical either way.

**A second, unrelated trap hit while diagnosing the above**: chasing it
down involved manually repositioning windows via `SetWindowPos` and
restarting the app mid-investigation with an *old, not-yet-fixed* build
still on disk - that intermediate run's own `persistNow()` (fired
immediately on its `setVisible(true)` during construction) overwrote the
test fixture with the bug's own corrupted values, which then looked like
the FIX had failed on the next run, when actually the fix was fine and
the on-disk data was poisoned by the run in between. Worth remembering:
when a "fixed" build still shows the old symptom, check whether the
*data* got corrupted by the *last unfixed run* before assuming the fix
didn't take.

### Phase 1 - split into five windows (shipped)

New `PlayerWindow`, `PlaylistWindow`, `LibraryWindow`, `VoiceFxWindow`,
`SoundboardWindow` (all `: public DetachableWindow`), replacing the old
single window's all-in-one layout:
- `PlayerComponent` slimmed to just transport/crossfade/loop/master
  volume + two new activator buttons ("Voice FX...", "Soundboard...")
  that toggle the two satellites' visibility - it no longer holds
  `PlaylistPanel`/`SoundboardGridComponent`/`scanner`/`voiceChain`/
  `soundboard` at all.
- New `NowPlayingTrackListComponent` (in `PlaylistWindow`): reads
  straight from `PlaylistEngine::getPlayOrder()`/`getCurrentTrackFile()`
  rather than re-resolving the playlist itself, so it can never drift
  from what's actually loaded (including shuffle order). Display-only,
  per the agreed scope.
- `LibraryWindow` re-hosts `PlaylistPanel` unchanged - playlist
  management, unaffected by any of this.
- `VoiceFxWindow`/`SoundboardWindow` are constructed ONCE and kept alive
  for the app's life, `closeButtonPressed()` overridden to hide rather
  than the old create-then-destroy `DialogWindow` pattern Voice FX used
  to use. Genuine improvement for Voice FX specifically: its open
  `PluginEditorWindow`s used to be destroyed and rebuilt from scratch on
  every reopen; now a hide/show cycle keeps them intact.
- `MainWindow` is Setup/Settings-only now (`showPlayerView`/
  `getPlayerComponent()` removed - dead once Player is its own window).
- `InkwyrdAudioApplication::showSetup()` hides every layout window first
  (closing the crash risk the old feasibility notes flagged: Setup's
  content-swap used to delete `PlayerComponent` while satellites still
  pointed into it - now nothing is destroyed, only hidden, since they're
  independent windows rather than its children).
  `showPlayer()` restores Player/Playlist/Library unconditionally
  (core, always-on) and Voice FX/Soundboard to exactly whatever they
  were right before Settings hid them - remembered in two booleans,
  not forced open.

**Verified via real launch** (backing up `%APPDATA%\Inkwyrd Audio\`
first, restoring it after, per standing practice): all 5 windows appear
correctly sized/positioned on first launch; both activator buttons open
their satellite and toggling again hides it (confirmed via a second,
independent mechanism after several early clicks landed on the wrong
pixel - `System.Windows.Automation`'s `InvokePattern` on the button's
accessible name, far more reliable than guessing screen coordinates
against a JUCE-drawn, non-native title bar of unknown height); a
satellite's own close button hides it without quitting the app or
destroying its state (confirmed by re-showing it via the activator and
getting back the SAME window handle, not a new one); Settings round-trip
hides everything and back correctly, including the Discord
restart-prompt dialog still anchoring to a real window rather than a
dangling one; window bounds/visibility genuinely persist across a full
close and relaunch for all 6 windows (Setup included); and the
off-screen clamp was verified by writing a deliberately impossible saved
position (9000,9000) directly into the settings file and confirming the
window came back on a real, reachable display.

### Phase 2 - magnetism and the master window (shipped)

Windows now snap flush to each other and to screen edges, dragging one
carries anything docked to it, satellites have no minimise button, and
minimising the Player window takes every open satellite down with it.

**Three JUCE mechanisms were tried before one worked. The two that
failed both LOOK correct and one of them compiles cleanly - worth
knowing about before reaching for them again:**

1. `ComponentBoundsConstrainer` + `setConstrainer()`. JUCE genuinely does
   route title-bar drags through the constrainer
   (`ResizableWindow::mouseDrag` -> `ComponentDragger::dragComponent` ->
   `constrainer->setBoundsForComponent`), so this is the textbook answer
   and it builds and runs. On Windows it cannot work for MOVES:
   `HWNDComponentPeer::getConstrainedBounds` takes the constrainer's
   modified SIZE, then explicitly forces the position back to the
   requested one (`.withPosition (requestedPhysicalClient.getPosition())`)
   - repositioning is only honoured for the edges being stretched during
   a RESIZE. Caught by real drags landing 3px and 7px from a flush edge
   with the snap silently doing nothing, not by reading the code.
2. `mouseDown`/`mouseDrag`/`mouseUp` on the window. The Windows peer
   reports the title bar as `HTCAPTION` (`WM_NCHITTEST` ->
   `Kind::caption`), so **Windows performs the drag itself and JUCE never
   sees those events** - drag-start bookkeeping keyed off them never
   runs at all.
3. What shipped: `moved()`. It fires throughout a native drag no matter
   who is driving it. Docked windows are translated live from there, and
   the snap is applied once movement settles (`kSettleMs` = 150ms after
   the last `moved()`), because Windows owns the position mid-drag and
   correcting it every frame produces judder rather than magnetism. Net
   feel: the group follows in real time, the window lands flush a moment
   after release.

**The subtle bug in (3), found by instrumentation not inspection**: the
docked group must be captured from the window's PRE-MOVE rectangle. By
the time the first `moved()` arrives the window has already travelled
~5px, which is enough to stop registering as flush against the neighbour
it was docked to a moment earlier (`kDockTolerance` is 4px), so capturing
from the current bounds reliably found an empty group and nothing ever
followed. `lastMovedPosition` still holds the pre-burst position and is
what the capture tests against.

Geometry lives in `WindowSnapping.h/.cpp` alongside `snapRectangle()`:
`areRectanglesDocked()` (flush within tolerance on one axis AND genuinely
overlapping on the other - the overlap half is what stops two windows
that merely clip past each other's corner from being dragged around
together) and `findDockedGroup()` (transitive, so A-B-C moves as one).
Both are pure and covered by `INKWYRD_SNAPTEST=1`, 19 checks including
the corner-touch negative case.

**Master window behaviour.** Satellites are constructed with
`closeButton` only; Player and Setup get `closeButton | minimiseButton`.
Minimise/restore is hooked via `Component::minimisationStateChanged` -
NOT `DocumentWindow::minimiseButtonPressed`, which only covers the in-app
button. `ComponentPeer::handleMovedOrResized` drives
`minimisationStateChanged` whenever the peer's state actually changes, so
one override covers the button, the taskbar, Win+D and Aero shake alike.
Verified specifically through the OS path (`ShowWindow SW_MINIMIZE`),
which is the one an in-app button handler would miss.

**beta.11 shipped with a crash in this, found by the user within
minutes - and the fix is a re-entrancy guard.** Moving a docked
companion fires that companion's own `moved()`, which without a guard
treats ITSELF as a drag leader, captures the window that just moved it as
its companion, and moves that one back. Every round adds the delta again:
a docked pair runs off the screen (reproduced: both windows at
x = -32768, matching the user's "both disappeared") and the recursion
eventually takes the stack with it - a real
`STATUS_FATAL_USER_CALLBACK_EXCEPTION` (0xc000041d) in the Windows event
log, an exception escaping a window callback.

Why the original testing missed it, which is the part worth remembering:
the automated drag moved ~5px per step, so by the time the companion
looked at the leader it had already travelled past `kDockTolerance`
(4px), found nothing to carry, and broke the loop **by luck**. A slow,
careful drag - 1-2px per move, exactly what a person does when easing one
window up against another - keeps every step inside the tolerance and the
loop never breaks. Fixed with a static `groupMoveInProgress` flag set for
the duration of the propagation; any window that moves while it's set is
being carried, not dragged, and skips leader logic entirely. Re-verified
against the same repro plus five consecutive 1px-per-step drags in both
directions and with leader/follower roles reversed.

**The persistence trap this creates, and the guard for it**: hiding
satellites on minimise runs through `visibilityChanged()` ->
`persistNow()`, so a naive version saves every satellite as
`visible: false` - quit while minimised and they all come back hidden
next launch. `DetachableWindow::setHiddenByMasterMinimise()` sets a flag
that `persistNow()` ORs into the saved visibility, so the layout records
what the user actually chose. Verified by closing one satellite by hand,
minimising, killing the app while minimised, and relaunching: the three
hidden-by-minimise windows came back visible and the hand-closed one
stayed closed.

### Phase 3 - the master track library and the window split (shipped)

The Library window's lower pane used to show the SELECTED playlist's
tracks, which meant clicking between playlists changed that pane while
the separate Playlist window showed something else entirely - the split
didn't match what the windows were called. Now:

- **Library window** = created playlists on top, and the master list of
  every track the app knows about underneath. That list is static: it
  only changes when tracks are added to or removed from the library.
- **Playlist window** = the tracks of whichever playlist is SELECTED,
  following the Library's selection. Selection is still browsing only -
  activating (double-click / Play) is what starts audio.

**New `src/audio-engine/TrackLibrary.{h,cpp}`** - genuinely new ground,
not a view over existing data. `PlaylistLibrary` is deliberately "a
playlist is a list of ENTRIES, not a flat list of files", so before this
a track existed only inside one particular playlist and there was no way
to ask what music the app knows about. Modelled on `TrackSettingsStore`
(one flat table keyed by lowercased path) rather than `PlaylistLibrary`
(one file per named document), because it's a single set, not a
collection of documents. `track-library.json`, schema-versioned, atomic
write, newer-schema files left alone - the same discipline as every
other store here.

Membership is independent of playlist membership in BOTH directions:
adding to a playlist registers the file here too, but removing a track
from the library never touches a playlist that references it. A track
can therefore vanish from "all tracks" while still playing fine inside a
playlist - surprising enough to be worth stating in the confirmation
dialog, which it is.

Migration seeds the library by resolving every existing playlist, once,
behind the `trackLibraryMigrated` flag (explicit flag, not "is it
empty?", same as the other two migrations - clearing your library must
not refill it on the next launch). Verified on a real upgrade: 59 tracks
seeded from the existing playlists.

**Getting music in and out**: "Add files..."/"Add folder..." add to the
LIBRARY now, not to a playlist. Tracks get into a playlist by dragging
them from the master list onto the Playlist window, or with "Add to
playlist". Deletion exists in both directions at last - "Remove" takes
tracks out of the library, "Remove from playlist" (or the Delete key)
takes one out of the shown playlist.

A track that came from a LINKED FOLDER can't be removed individually -
it exists because the folder does, and removing the entry would silently
take every other track from that folder with it. That case explains
itself in a dialog instead of doing something drastic.

**The cross-window drag is a real OS file drag**
(`DragAndDropContainer::performExternalDragDropOfFiles`), not JUCE's own
drag-and-drop. A `DragAndDropContainer` only covers its own component
hierarchy and these are separate desktop windows, so the in-app route
would never have worked. The upside is that a drag from the Library and
a drag from Explorer arrive at the Playlist window through exactly the
same `filesDropped` path rather than being two subtly different ways in.

**What's covered by tests and what isn't**: the receiving half (a drop
landing in the shown playlist, the wrong playlist staying untouched, the
edit reaching disk) is in `INKWYRD_SELFTEST`, along with the library's
dedup/case-insensitivity/round-trip/removal/sorting/newer-schema
behaviour. The SENDING half - dragging a row out of the Library window -
is an OS-level modal drag loop that synthetic mouse input can't drive
(attempted, didn't register; this project has been bitten by synthetic
input before), so it stays a by-hand check.

### Phase 2b - live magnetism, resize snapping, and a way back to every window (shipped)

Three follow-ups after beta.12, and the first of them replaced the whole
snapping mechanism.

**The snap is now live, mid-drag.** beta.12 applied it 150ms after the
drag settled, because neither of the mechanisms tried at the time could
change a position during a native drag. The one that CAN is hooking the
window's own `WM_MOVING` (and `WM_SIZING`) via `SetWindowSubclass` -
the standard Win32 way to build magnetic windows. Windows asks "where
should this go?" before moving anything, and the answer can be
adjusted. That also made resize snapping possible, which nothing before
it could do. Threshold raised 12px -> 24px, so windows visibly pull
themselves into place.

Everything in the hook works in PHYSICAL screen pixels - the units these
messages use - so no logical/physical conversion is involved and it
behaves the same at any display scaling.

**Two real bugs found doing it, both by instrumenting rather than
reading:**

1. **Don't pass WM_MOVING/WM_SIZING on to JUCE after adjusting them.**
   JUCE's own handler re-runs a physical<->logical border round-trip on
   the rectangle, and the small error that introduces accumulates over
   the hundreds of messages a single drag produces. Measured: a window
   dragged 142px LEFT ended up 377px to the RIGHT and pinned to the top
   of the screen. Both messages only mean "you may adjust this"; the
   move that actually happens still reaches JUCE as
   `WM_WINDOWPOSCHANGED`, so answering them outright is correct. The
   cost is that JUCE's constrainer no longer enforces a minimum size,
   hence `kMinimumWindowWidth/Height` in the hook.

2. **Snap the position rebuilt from the CURSOR, not the one Windows
   proposes.** Windows derives each proposal from where the window
   currently is plus the mouse movement since the last message. Snapping
   that feeds the snap back into its own input: every proposal is a few
   pixels from the snapped position, still inside the threshold, and
   gets pulled straight back. **A window that touched something could
   never be dragged off it again** - measured, one glued to a
   neighbour's top edge ignored a 200px drag entirely, and it only
   looked like it worked horizontally because nothing happened to be
   near it on that axis. The cursor moves independently of anything done
   to the window, so rebuilding the true position from
   `dragStart + (cursorNow - cursorAtStart)` and snapping THAT gives a
   magnet you can always pull away from. The same applies per-edge to
   resizing.

**Every window has a way back.** The Player window now has four
activator buttons - Playlist, Library, Voice FX, Soundboard - rather
than two. Closing Playlist or Library with its X used to strand it,
since only the latter two had buttons. All four satellites now also
remember their own visibility across a trip through Settings rather
than Playlist/Library being forced open.

### Satellites are Win32 OWNED windows (beta.14.1)

Reported as two bugs and it was one: windows vanishing while the app was
dragged over Discord, and not all of them coming back after a minimise.
Both intermittent.

The cause: the satellites were independent top-level windows with no
z-order relationship to the Player window. Grabbing the Player's title
bar raises only the Player, so dragging it over another app left the
satellites at their old depth - BEHIND that app. They hadn't gone
anywhere, they were covered. Restoring from minimise has the same shape:
`setVisible(true)` shows a window without RAISING it, so any satellite
that had been below another app stayed below it. Intermittent in both
cases because it depended entirely on where the other app happened to
sit in the stack.

Fixed by setting each satellite's Win32 owner
(`SetWindowLongPtr(hwnd, GWLP_HWNDPARENT, playerHwnd)` - on a top-level
window that field is the OWNER, not the parent, which is a genuinely
confusing bit of Win32 naming). An owned window always sits above its
owner, the group rises together when any of them is activated, and
Windows hides and restores them with the owner. That last part is the
behaviour the Winamp-style layout wanted anyway.

**Reproduced before it was fixed, which is what made this quick.** The
symptom arrived as a phone video, and three plausible theories died
against real data first: not per-monitor DPI (all three displays are
96 DPI), not a second GPU or DisplayLink (one RTX 4060 Ti drives all
three), and not a UI-thread hang (the watchdog runs on its own thread
and logs after a stall ENDS, and the log's mtime predated the video). A
`GetWindowLongPtr(GWLP_HWNDPARENT)` dump then showed `(none)` on all
four windows, and raising Discord and clicking the Player put Discord
between the Player and its satellites **every time**. Setting the owner
externally, on the still-running app, fixed both halves in the same
session - so the mechanism was proven before a line of app code changed.

### INKWYRD_NO_DISCORD=1

Runs the whole app without connecting to Discord. Added while fixing the
above: launch-testing the UI otherwise meant connecting the bot, and a
second instance identifying with the same token knocks the user's live
session out of its voice channel. So any UI check made while they were
actually using the app was disruptive, which is a bad reason not to
test. Same family as `INKWYRD_ALLOW_MULTIPLE_INSTANCES`.

**It now disables the RPC auto-mute client too** (sprite-skin branch).
Before, it only stopped the bot: a launch test reading the user's real
settings would still start `DiscordRpcClient` - able to mute/unmute
their actual Discord client and spend their RPC refresh token. It does
NOT stop audio: a test launch plays through the speakers if the user's
saved Monitor setting is on.

## The black/dark-green theme (beta.15) - skin pass

Built from a design mockup supplied as an image. Staged deliberately:
this drop is the SKIN (palette, fonts, controls, panels, title bars)
over today's layout and features. The things the mockup implies but the
app has no concept of - album art, a spectrum visualiser, a seek bar, a
library folder tree - are a later drop, agreed up front rather than
half-started.

- **`InkwyrdTheme.h`** is the palette, in one place, because it is the
  thing most likely to be adjusted by eye. The mockup arrived as an image
  in conversation rather than a file, so the values are close readings,
  not sampled - if something looks wrong against the original, that table
  is the only place to change it.
- **`InkwyrdLookAndFeel`** does the rest. A LookAndFeel rather than
  per-component painting wherever possible: every TextButton, Slider,
  ListBox, ScrollBar and TextEditor picks it up untouched, which is what
  makes a skin this size tractable. Components that already paint
  themselves (soundboard pads, playlist rows, volume bars) read the same
  palette so they can't drift.
- The logo is **drawn as vectors and is an approximation**, deliberately
  replaceable: redrawing someone's artwork from a low-resolution
  screenshot gets the gesture, not the detail. Given the original SVG or
  PNG it becomes a Drawable load and `drawLogo()` goes away.
- Boost on a volume bar deliberately stays a **warning colour** rather
  than becoming another green. It's the one state on those bars that can
  clip, and making it match everything else would hide that.

### Custom title bars do NOT change how dragging works, and that cost a detour

The design's title bar carries a logo and two lines of text, which a
native Windows caption cannot do - the OS only exposes its colour. So
`setUsingNativeTitleBar(false)`.

The obvious conclusion - "JUCE draws the title bar, so JUCE must perform
the drag, so the magnetism should move onto a ComponentBoundsConstrainer"
- is **wrong on JUCE 8**, and it was acted on before being checked. Its
Windows peer handles `WM_NCHITTEST` for borderless windows too, asks
`Component::findControlAtPoint()`, and returns **HTCAPTION** for a
DocumentWindow's title bar so Windows keeps running its own move loop
(deliberately - the comment in `juce_Windowing_windows.cpp` says it's so
Aero Snap still works). JUCE never sees the mouse events either way.

Two failed rebuilds, both instructive:

1. **Constrainer.** The snap computed perfectly and was thrown away -
   logged `in=420 out=443`, exactly flush against the neighbour, window
   landed at 420. `ResizableWindow::setConstrainer` also hands the
   constrainer to the PEER, and `HWNDComponentPeer::getConstrainedBounds`
   keeps only its SIZE for a move, forcing the position back to the
   requested one. This is the same failure the header already warned
   about; the warning was assumed not to apply any more.
2. **Overriding `mouseDrag`.** Did nothing whatsoever, and the log said
   so plainly: zero calls. See HTCAPTION above.

The WM_MOVING/WM_SIZING subclass hook was restored unchanged and works
with the custom title bar, because it depends on Windows running the move
loop - not on `WS_CAPTION`. Verified by real synthetic drags: a window
dragged near a neighbour snapped flush (gap 0), and the master carried
its docked group (both moved -104px, still flush).

### Two traps in the drag-test harness itself

Worth knowing, because both produced convincing false failures:

- **Aim to OVERLAP the neighbour, not to stop short of it.** A synthetic
  drag consistently undershoots (Windows tracks the real cursor, and
  stepped `SetCursorPos` calls get coalesced), so aiming for a 14px gap
  landed 31px away - outside the 24px threshold, reading as "no snap"
  when it was really "never got close enough to test". The harness now
  says INCONCLUSIVE for that case rather than failing.
- **Put windows at KNOWN absolute positions first.** Aiming relative to
  wherever they happen to be made the second run of the same test a 1px
  drag.

And the standing one, which ate a whole run again: **the first click on
an inactive window is consumed activating it.** Throw one away.

## The now-playing display (beta.16) - first fully-drawn component

Agreed direction after the skin pass: a **rich version of the existing
green design**, drawn entirely in code, rather than Winamp-style
skeuomorphism or real `.wsz` skin support. (The user raised Winamp only
as an example of a fully-drawn GUI, not as a target - worth not
misreading if it comes up again.) `.wsz` was considered and rejected on
its merits: those sprite sheets assume Winamp's exact window geometry,
have no sprite for a soundboard or a Voice FX rack, and are fixed-size 1x
bitmaps that look small and soft on a 1080p display.

`NowPlayingDisplay` is the first component with no stock JUCE widgets in
it at all: art slot, artist/title/time readout, live spectrum, draggable
seek bar. **No image assets anywhere** - the ink-bottle mark is still the
vector approximation in `InkwyrdLookAndFeel::drawLogo()`.

- **`SpectrumTap`** splits the work so the audio thread never does any:
  it only copies samples into a circular buffer and bumps an index - no
  FFT, no allocation, no locks. The UI thread transforms at its repaint
  rate. Deliberately NOT a lock-free FIFO with claim/commit: the reader
  wants "the most recent N samples", not "every sample exactly once", and
  a dropped frame in a visualiser is invisible.
- Bands are spaced **logarithmically** and measured in **dB over a 60dB
  window**. Linear spacing gives forty bands of inaudible treble and
  three doing all the work; linear magnitude leaves everything quiet
  pinned to the bottom pixel.
- **The glow around the mark is drawn, not baked** - concentric fading
  rings driven by the spectrum peak. That's what lets it breathe with the
  music, and it's why the real logo artwork should arrive WITHOUT a glow:
  JUCE's SVG renderer ignores blur filters, so a baked one would silently
  vanish.
- Artist/title come from **splitting the filename on " - "**. Nothing in
  the app reads embedded tags, and inventing an artist would mean being
  confidently wrong rather than honestly blank.
- Seeking needed three new `PlaylistEngine` accessors. They read the
  **active deck only**: during a crossfade the outgoing deck is still
  running, and reporting whichever was louder would make the readout jump
  backwards mid-fade.

### Two layout lessons

- **Fixed row heights, not fractions.** Deriving them from the available
  height produced a font sized at 1.5x its own row, which overflowed
  upward and drew the time readout straight through the TIME caption. It
  then happened AGAIN one size down, because the rows needed 122px and
  the block only had 96 - a fraction-based layout fails silently, by
  overlapping, instead of clipping visibly.
- **Anchor the bottom row to the bottom.** The window is sized for its
  worst case (warning banner and monitor hint both showing); stacking
  every row from the top left that spare height pooled as dead space
  under the last row instead of above it.

### Saved layouts are a preference about a DIFFERENT window

Anyone upgrading has a player height from before this display existed,
and restoring it verbatim buried the transport off the bottom of a window
they never chose to make that small. `PlayerWindow` grows it once, on
construction, keeping their position and width.

## Embedded tags, and the sortable All Tracks table (beta.17)

Both windows showed filenames. They now show real titles, and the
Library's track list is a `juce::TableListBox` with Title / Artist /
Album / Genre columns you can click to sort.

### Why the Windows property system rather than tag parsers

This is the decision worth not re-litigating, and it was made by
measuring rather than guessing. A probe over the REAL library (the same
one the app is used with) found **70 of 73 tracks are MP3** - and MP3
here goes through dr_mp3, which decodes audio and knows nothing about
ID3. JUCE's `metadataValues` only covers formats whose readers bother
(FLAC, Ogg, some WAV), so "what JUCE gives us" was close to nothing for
this library.

The choice was: write an ID3v2 parser, then an MP4 atom parser, then a
WMA one - or ask Windows, which already has a property handler for every
format the app can play. `SHGetPropertyStoreFromParsingName` returned
complete tags for all 70 MP3s. Windows-only is not a new constraint;
WASAPI and Media Foundation already are.

JUCE's reader is still tried FIRST (in-process, no COM, and the only
path for anything Windows has no handler for); the property store is the
fallback that does the actual work.

Two details that matter:

- Property keys are looked up **by canonical name**
  (`PSGetPropertyKeyFromName(L"System.Music.Artist", ...)`), not by
  hand-written GUID/PID pairs. Typing `{56A3372E-CE9C-11D2-...}` from
  memory fails by silently returning the wrong property.
- The scan thread must `CoInitializeEx` **apartment-threaded**. Shell
  property handlers are overwhelmingly STA.

### The cache is the reason it's usable

`track-metadata.json`, keyed by lowercased path, invalidated by file
size AND modification time. Startup loads it instantly; anything new or
changed is scanned on a background thread after the windows are up, so a
first run on a big library shows filenames briefly and fills in rather
than blocking on a few thousand COM calls. Unscanned tag cells are drawn
DIMMED rather than blank, so a library still filling in reads as
"working" rather than "these files have no tags".

`INKWYRD_TAGTEST=1` checks extraction against the user's real library
rather than a fixture - a fixture would prove the code runs, not that it
can get tags out of the formats real libraries are made of. It fails
only if it can read nothing, since genuinely untagged files are a
legitimate result. (Three FLACs in that library are exactly that -
confirmed untagged, not a bug: Windows reports nothing for them either.)

### Table details worth keeping

- The now-playing marker is a bar on the **row background**, not a glyph
  in the Title cell. Sorting moves columns around, and a marker living in
  one would vanish the moment you sorted by something else.
- Sorting **remembers the selection, not the row numbers** - re-sorting
  moves every row, so restoring indices would leave a different set of
  tracks selected than the one the user picked.
- Sorting by album tie-breaks on **track number**. Alphabetical-by-title
  scrambles a record.
- Sort state lives on the panel, not read back off the header, so the
  order survives the list being rebuilt when the background scan
  finishes and changes what half the rows say.
- The Vol column is deliberately **not sortable** - it's a control, not a
  value.

### Tags everywhere, and the scan-coverage gap beta.17 shipped with (beta.18)

The Player's now-playing display and the Playlist window now read tags
too. The display looks the playing file up on every paint (one map
lookup at 30 Hz) rather than caching per track, so tags that arrive
mid-track just appear; each field falls back to the filename's
`Artist - Title` split on its own. The Playlist window is a two-column
Title/Artist `TableListBox` whose headers are deliberately NOT
sortable: its order is the playlist's own, which is the play order with
shuffle off, and a re-ordered view would lie about what plays next.

**The gap:** beta.17 scanned `trackLibrary.getAllTracks()` once, at
startup, and never again. Tracks added mid-session (Add files, Add
folder, Explorer drops) showed filenames until the next launch, and
tracks that were only ever in a PLAYLIST (dropped onto the Playlist
window, or new files in a linked folder) were never scanned at all -
which would have left the Player's display on the filename for exactly
those tracks. Fixed with one `InkwyrdAudioApplication::rescanTrackMetadata()`
over the library AND every resolved playlist, run at startup, from
`TrackLibrary::onTracksAdded` (fires only when a batch added something
new, so re-adding a folder doesn't rescan), and from every
`handlePlaylistEdited`. `scanAsync` de-duplicates its input by key,
since those two sources overlap heavily.

**A second bug that fix would have created:** a cancelled scan didn't
save. Scans now get cancelled routinely (a restart cancels the running
one), and the restarted scan often finds nothing left to do - so it
returned early without saving either, and everything was re-read next
launch. The scan thread now saves whenever it read anything, cancelled
or not; each entry is a complete read of one file, so partial results
are valid results.

**`TableListBox` only fits its columns in `resized()`** (checked in
`juce_TableListBox.cpp`, not assumed). Rows that arrive after sizing can
bring in the vertical scrollbar, narrowing the space while the columns
stay sized for the wider area - a horizontal scrollbar appeared under
the Playlist table in the first launch test. Both tables now re-fit
(`resizeAllColumnsToFit(getVisibleContentWidth())` +
`setMinimumContentWidth`) after every `updateContent()`.

Table headers are now skinned (`TableHeaderComponent` colour ids). V4's
header was flat light grey. `drawTableHeaderColumn` is overridden solely
because V2 hard-codes the sort arrow as `0x99000000`, which vanishes on
a dark header.

### The Library's folder tree (beta.19)

`src/app/gui/LibraryFolderTree.{h,cpp}` - the second view of the master
track list, switched by a Table/Folders pair on the "All Tracks" caption
row. Decisions worth keeping:

- **`buildFolderTree()` is pure** (paths in, node tree out, no disk
  access), which is why it is covered in `INKWYRD_SELFTEST` rather than
  only by opening the window. The .cpp is in the test target's sources
  for that reason, like `WindowSnapping.cpp`.
- **Ordering is `StrCmpLogicalW`, not `juce::String::compareNatural`.**
  A view of folders on disk should match the order Explorer shows, and
  compareNatural does NOT: it falls back to plain text comparison as soon
  as either number has a leading zero (see `naturalStringCompare` in
  juce_String.cpp), so a folder mixing "1 Seance" with "02 Alone" comes
  out in an order no file manager would produce. Caught by a self-test
  that mixed padded and unpadded names on purpose.
- **Single-child chains collapse into one row**, so a path that branches
  nowhere isn't several clicks deep. The invisible root is deliberately
  NOT collapsed - that would swallow the top-level row.
- **Selecting a folder means every track under it**, which is what makes
  "add this album to a playlist" one click. `collectTracks` walks the
  MODEL, not the sub-items: a folder never opened has no sub-items yet.
- **Sub-items are built on first open.** A few thousand tracks would
  otherwise cost every row in every folder before anything showed.
- **Openness and selection survive a rebuild** (a track added, the tag
  scan finishing) - captured and restored by unique name, which is why
  the items have real `getUniqueName()`s.
- **The view preference is passed IN** (`startInFolderView` plus an
  `onTrackViewChanged` callback, defaulted so existing call sites still
  compile) rather than PlaylistPanel reading AppSettings: the headless
  tests build this panel, and they must never touch the real settings
  file. LibraryWindow does the reading and writing.
- Both views exist at once and one is hidden - rebuilding the hidden one
  on every switch would lose which folders were open.
- JUCE fills a selected tree row itself from
  `TreeView::selectedItemBackgroundColourId` (`ItemComponent::paint`),
  so the items' own `paintItem` draws no selection.

### Soundboard fades and random play (after beta.32)

Two features, designed with the user's answers (don't re-ask):

- **Fade in / fade out per button**, each Off or 0.5-10 s, from the
  button's right-click menu (preset lengths). Fade in applies to EVERY
  start (click, Stream Deck, random play, scene). Fade out applies to a
  loop being stopped and to a one-shot's own ending (its last N seconds
  fade - the engine's fade timer watches one-shots with a fade-out until
  they get there). The Killswitch ignores fades.
- **Play randomly** per one-shot: Low 2-5 min, Medium 45 s-2 min, High
  15-45 s, a fresh random gap each time; the first play comes within the
  shortest gap (quarter-to-whole of it) so switching it on is answered
  soon. Clicking still plays it at once. Never overlaps itself (a due
  play is skipped while the last is still going). Loops can't be random.
  Runtime state only - doesn't switch itself on at launch, like loops -
  so it's NOT in soundboard.json; scenes carry it. A die mark in the
  button's top-right shows it. The Killswitch (`stopAllVoices`) switches
  random play off too.
- **Scenes keep their own per-sound fades** (`Scene::soundFades`, by
  sound name) and a `randoms` list with each one's pace, both following
  the "complete set" rule like loops. scenes.json went to schema 2;
  soundboard.json to 4.

**The compatibility rule that shaped the fade model:** every existing
button starts with fades Off, and scenes always faded loops over the
scene transition. So in a scene a loop's fade is "Scene transition"
(`SceneFades::kSceneTransition`, -1, the default and what old scenes
read as), "Off" (a deliberate cut) or a length. A button's own Off means
"no fade of its own", so capturing a scene turns a hand-started loop's 0
into Scene transition - otherwise every scene saved from unconfigured
buttons would cut its ambience dead. The engine records per voice
whether a SCENE started it (`startedByScene`): `stopLoopForScene()`
uses a scene-started loop's fade exactly (a cut stays a cut) and a
hand-started one's button fade-out, or the transition if it has none.

Random play is testable without waiting minutes:
`setClockForTesting()` / `setRandomSeedForTesting()` /
`runRandomScheduler()`. The one-shot end-fade and "never over itself"
checks were seen to FAIL against sabotaged code before being trusted.

### Reordering a playlist (beta.30)

Drag a selected track (or several) to a new place, or press Up/Down.

- **A playlist's order IS its entry order** (see `resolve`), so this is
  `PlaylistLibrary::moveEntriesTo` / `moveEntriesBy`: move the ENTRIES,
  save once. `moveEntriesTo` takes "before the entry currently at this
  index" and works out where the block lands once the moved entries are
  out of the list (every moved index below the target shifts it up one).
- **A LINKED FOLDER is one entry**, so its tracks can't be reordered
  individually - they're in the folder's order, not the playlist's.
  Selections containing them are refused with a message rather than
  moving a whole album because one of its tracks was selected. Same
  reasoning as removal.
- **Drag conflicts with the drag-SELECT added in beta.29.** Resolved the
  way Explorer does: dragging a row that is ALREADY selected moves it,
  dragging anything else rubber-bands a selection. `mouseDown` decides
  which, `dragMoving` carries it. If either is ever changed, check the
  other still works.
- **Up/Down move the tracks, not the selection** - what the user asked
  for. That means giving up JUCE's own arrow-key navigation in this
  list; the component is a `juce::KeyListener` on the table, which gets
  first refusal before the table's own `keyPressed`. Selection follows
  the moved files (`reselectFiles`), so repeated presses keep walking
  the same track.
- 17 checks on the move arithmetic (single, block, both ends, drag to
  top/end, no-op cases, persistence). The UI half - the drop line, the
  Explorer-style drag rule - is by hand only.

### Selecting many tracks in a playlist, and a mic volume (beta.29)

**Playlist window multi-select.** `setMultipleSelectionEnabled(true)`
gives JUCE's own Ctrl+click, Shift+click and Ctrl+A. JUCE has NO
click-and-drag selection, so `PlaylistTrackListComponent` adds it as a
mouse listener on the table and its rows (the rows eat their own mouse
events - same reason the Library's drag lives in PlaylistPanel):
plain left press records an anchor row, dragging past 4px selects the
range, dragging past an edge autoscrolls.

- **The trap:** pressing on an ALREADY-selected row makes JUCE's row
  select just that row on mouse-up (`selectRowOnMouseUp`), collapsing
  the dragged range. The listener hears the release after the row does,
  so `mouseUp` re-applies the range. Keep that if touching this.
- Safe only because the Playlist window has no drag SOURCE of its own.
  If reordering by drag is ever added, it will compete with this.
- **Removing a selection** goes through `PlaylistLibrary::removeEntries`
  - one save, and entries removed HIGHEST INDEX FIRST, since each
  removal shifts every later index. The check for that was confirmed to
  fail with a naive lowest-first loop (it removed the wrong tracks, and
  "remove everything" left some behind).
- Linked-folder tracks in a selection are left in and explained, as the
  single-track case always did; the rest are removed. More than one
  removal asks first - there's no undo, and Ctrl+A then Delete empties a
  playlist in two keystrokes.
- Not unit-tested: the drag-select itself (needs synthetic mouse events
  on private overrides) - by hand only.

**Mic volume** (`MasterEngine::setMicGain`, the Player's **Mic** slider,
setting `micVolume`). Applied at step 2c of the callback: AFTER ducking
reads the mic level (turning yourself down must not change what counts
as speaking) and BEFORE the voice is summed into the mix. Ramped per
block like the master. Voice only - music and soundboard untouched.
Separate from Mic mute.

### First-run library, and a clickable update link (beta.28.1)

**First run never put the Setup music folder's tracks into All Tracks.**
Setup made a linked playlist from the folder and started it playing, but
`trackLibrary` was only ever seeded by `migrateTrackLibraryIfNeeded`,
which on a genuine first run runs BEFORE Setup (no playlists yet) and
then sets its flag for good. So a new user had music playing and an
empty All Tracks - the only place to preview, search or tag from. It is
very likely why a tester couldn't find how to preview.

- `PlaylistLibrary::tracksLinkedToFolder(folder)` returns only tracks
  that reached a playlist through a folder entry for exactly that folder
  - not files added to the same playlist by hand.
- `addSetupFolderToLibraryIfNeeded()` registers them, once, behind the
  `setupFolderTracksInLibrary` flag. Called in `completeSetupAndLaunch`
  (the fix) and at startup (the REPAIR for installs made before this).
  It leaves the flag unset when no playlist links the folder yet - on a
  genuine first run that's the startup call, before Setup exists - so
  the Setup call still gets to do it.
- Deliberately NOT extended to "every playlist edit registers its
  tracks": the library and playlists are separate by design (removing a
  track from the library must not be undone by the next playlist edit).
  A linked folder's NEW files after Refresh still don't join All Tracks;
  noted, not changed.

**The update notice is a real link now.** It was a line of text in the
warning banner - neither clickable nor copyable. It is a
`juce::HyperlinkButton` in the Player's header row, beside Settings,
visible only when there is an update (so it costs no height). Tooltip
shows the address. `showUpdateLinkIfAny()` runs from both the check's
callback and `showPlayer`, because on a first run the answer can arrive
while Setup is still up and no Player exists.

- **`safeReleasePageUrl` decides what the link may open**, because the
  address comes from GitHub's reply: only
  `https://github.com/Troyificus/InkWyrd-Audio/...`, with the trailing
  slash (else `InkWyrd-Audio-evil` passes), no `..` (a browser tidies it
  out of the repository), no backslashes, quotes, spaces or angle
  brackets. Anything else becomes the Releases page. 7 checks.

**Test isolation gotcha:** `PlaylistLibrary::loadAll` reads every `.json`
at the top of its directory as a playlist, and several self-tests point
it at `scratch` itself. A new test that saved a track-library file into
`scratch` broke two unrelated playlist checks. Give new tests their own
subfolder.

### Length columns (beta.28)

A **Length** column in the Library table (sortable) and the Playlist
window, from `TrackMetadata::lengthMs` / `displayLength()`.

- **Read in the SAME TagLib open as the tags** (`TagEditor::read` now
  opens with audio properties, `Average` style - accurate for VBR files
  with a header, and it doesn't decode). A second open per file would
  have doubled the cost of every library scan. Falls back to the app's
  own decoders via `AudioFormatReader` only when TagLib can't say.
- **No cache version bump, deliberately.** An existing cache has no
  lengths, and unchanged files are never re-read, so without care the
  column would stay blank forever for an existing library. Instead an
  entry loaded without `lengthMs` has `lengthRead = false`, and
  `isStale()` treats that as stale - so the next scan measures it, once.
  Bumping `kCurrentSchemaVersion` would also have worked for this build
  but made every OLDER build refuse the whole cache as "from a newer
  version" (beta.27.1's protection). Additive fields beat version bumps
  for a rebuildable cache.
- `lengthRead` is set even when nothing could measure the file, so an
  unmeasurable file isn't re-read on every scan. It shows blank, never
  "0:00" - blank reads as unknown.
- Sorting by Length compares the NUMBER ("10:00" sorts after "9:59",
  which text wouldn't), with unmeasured tracks last, like empty tags.
- Its column id is `6`, after `volume`, even though it's displayed
  before it: column ids end up in the saved sort state and must never
  change meaning.
- Checked against an exactly 8 s test tone: measured 8000 ms.

### Stores no longer overwrite files they refused to load (beta.27.1)

**The bug:** `SoundboardLayout`, `TrackLibrary` and `TrackSettingsStore`
all "refused" a newer version's file (and an unreadable one) at LOAD -
then the very next edit overwrote it, because every setter calls
`save()` and `save()` had no guard. Running an older build after a newer
one, or hand-editing a file with a typo, lost that data on the first
click. `TrackMetadataStore` had the same flaw for a newer-version file.

**The fix** is `SceneLibrary`'s pattern: a `fileMustNotBeOverwritten`
flag set in `load()`, checked at the top of `save()` - in `save()` itself,
because every mutator saves. Two deliberate exceptions:

- **The tag cache is only protected from a NEWER version**, not from
  unreadable JSON. It is a cache of tags re-readable from the tracks, so
  a corrupt one is rebuilt; refusing would stop it ever recovering. (Its
  flag is atomic: the scan thread saves too.)
- **`TrackSettingsStore` only protects its own file**, not the legacy
  `track-gains.json` it can migrate from - that one is never written.
- `PlaylistLibrary` was checked and is safe: one file per playlist, a
  skipped file never becomes a save target.

**Protection without a warning would look like the app forgetting
things.** Only the playlists' load warnings used to reach the screen;
soundboard, track library, track volume and scene warnings went nowhere.
They now all go to the Player's warning banner, and each says in plain
words that changes won't be saved until the file is fixed (or, for a
newer version's file, in this version).

**The checks were proven to catch the bug** by switching the guard off in
all four stores: all seven protection checks failed. On the first
attempt the TRACK LIBRARY checks still passed with the guard off -
`registerTrack` (singular) doesn't save, so the test's edit never
reached the disk. It now uses `registerTracks`, the path the app uses.
When writing a "must not overwrite" test, check the edit actually SAVES.

**Process note:** this was first started as a separate background task,
which was created in the WRONG repository (spawn_task defaulted to this
session's primary folder, Adventure-PDF-Forge, while its prompt pointed
at G:\Inkwyrd-Audio by absolute path - so it edited the same working
tree as the main session). Its engine edits were good and were kept
after review; the session was stopped to avoid two sessions editing one
folder. When spawning a task for this repo, set its `cwd` to
G:\Inkwyrd-Audio.

### Scenes (beta.27)

One press - Scenes window or Stream Deck - sets the playlist, the running
loops and optionally the master volume. Designed with the user before
building: a SEPARATE window (not a row on the Soundboard: a scene
changes the room, an effect is momentary, and one grid invites the wrong
press); volume per-scene, off by default; number-key shortcuts
deliberately deferred to global hotkeys.

**The rules are all in `planScene` (`SceneLibrary.{h,cpp}`)**, a pure
function from (scene, what's playing) to a plan. The app only carries
the plan out (`InkwyrdAudioApplication::activateScene`). Keep it that
way: every rule that makes scenes feel right is checked headlessly there.

- **A playlist already playing is never re-activated.** Checked in the
  code before planning this: `activatePlaylist` on the running list
  crossfades and JUMPS TRACK. Pressing Combat during combat must be a
  no-op for the music.
- **A scene's loops are the complete set.** Listed loops start, unlisted
  running loops stop, and a loop in both is in NEITHER list - so it is
  never touched and carries across scenes without a hiccup.
- **Pressing the scene in effect restores it** (drifted things come
  back, correct things are left alone). Falls out of the two rules above
  for free; there is a check for it after a Killswitch.
- Missing pieces (deleted playlist, cleared button, button no longer
  looping) are skipped and reported, and the rest still happens.
- Same playlist merely PAUSED: `resume()`, not a restart.

**Loops needed fades first.** `SoundboardEngine::startLoop/stopLoop` are
"make this true", not toggles, and fade on a 30 Hz message-thread timer
(the same pattern PlaylistEngine's crossfade uses). A voice keeps its
trim (`baseGain`) and fade level apart so a fade never loses the trim. A
loop fading out is NOT reported as running, so a scene that wants it
brings it back up - from where it is, without restarting the file. The
Killswitch stays instant, fades and all. The button latch
(`trigger`) is still instant too; only scene changes fade.

**A pre-existing bug found while planning, fixed here:** starting a new
playlist during a Fade out let the fade carry on and stop the NEW music
at the bottom (press Fade out, double-click a playlist: silence). Every
scene pressed mid-fade would have hit it. `abandonFadeOutKeepingLevel()`
folds the fade level into the OUTGOING track's gain so the crossfade
continues down from where it really is - simply cancelling would snap
the old track back up to full. **Order matters:** it runs AFTER
`finishCrossfadeNow()`, which replaces `currentTrackGain`; the first
draft had it before, which would have lost the level. The regression
check was confirmed to FAIL with the fix switched off.

**Scenes refer to loops by button NAME**, like the Stream Deck. Renames
propagate through `SoundboardLayout::onSlotRenamed` - on the model, not
the grid, so every rename path is covered.

**`SceneLibrary` refuses to overwrite a file it couldn't use** - newer
schema OR unreadable JSON - even after later edits. (The other stores
didn't, which was found here and fixed in beta.27.1 - see below.)

**There was no `juce::TooltipWindow` anywhere in the app**, so no
tooltip had ever appeared - including the Settings ones added in
beta.24. One now exists for the app's lifetime (created after the
LookAndFeel, reset before it).

**`INKWYRD_SCENESNAPSHOT=<folder>`** on the harness draws the Scenes
grid and the editor to PNGs off-screen, with the real LookAndFeel. It
exists because new UI must be looked at, and launching a second copy or
driving the mouse is off-limits while the user may be at the machine.
It caught a warning line truncated mid-word before release. The
component was split out of `ScenesWindow.cpp` into `ScenesComponent.cpp`
so the harness can build it without the window machinery.

### Stream Deck presses are never replayed

`audioAppClient.ts` used to QUEUE every command sent while the app
wasn't connected and flush the whole queue on the next connect. Five
presses of Skip with the app closed skipped five tracks at the next
launch; soundboard presses all fired into the call at once. Found by
reading the plugin while writing test instructions, not by a report.

- `sendCommand` now sends immediately or drops the command, and returns
  which. Every action shows a tick only when the app really got it, and
  the warning triangle otherwise. The old tick meant "sent", including
  "queued for later" - it never told the user anything was wrong.
- **A press is a request for something to happen NOW.** One that can't
  must not happen later by surprise. Don't reintroduce a queue, even a
  short one "for presses during the reconnect window": any delay turns
  a Skip into a surprise skip.
- `test-no-replay.mjs` runs the real client against a stand-in server on
  port 39299 (safe while the real app holds 39231). **Proven to catch the
  bug:** against the old client it received all three presses made
  while "closed". `INKWYRD_CONTROL_URL` exists only for that test.
- Plugin-only: no app binary changed, so no app release was cut for it.
  The plugin ships from source and a linked install picks it up on a
  plugin restart.

### "Soundboard Killswitch" and a Music Fade Out key (beta.26)

The panic control was called **Stop all** / **Stop All Sounds**, and the
user pointed out the name promises the opposite of the behaviour: "stop
all sounds" reads as everything, music included, and it deliberately
never touches the music. Renamed to **Killswitch** in the app and
**Soundboard Killswitch** on the Stream Deck.

- **Only the LABELS changed.** The action's UUID is still
  `com.inkwyrd.audiodeck.stopallsounds` and the wire command is still
  `stopAllSounds`. The UUID is what every key the user has already
  placed points at - renaming it would silently orphan them - and the
  command name is kept so an older plugin build keeps talking to a newer
  app. Don't "tidy" either to match the new name.
- **Music Fade Out** (`fadeOutMusic`) reads its duration through
  `ControlServer::getFadeOutSeconds` at the moment of the press, which
  returns the saved setting the Player's Fade out slider writes. One
  setting, not a Stream Deck copy that drifts from it. It carries the
  Player button's own guard - nothing to fade if nothing plays, and a
  second press mid-fade must not restart the fade and drag it out.

### Looping soundboard slots and drag-to-rearrange (beta.25)

**A looping sound is a LATCH, not a one-shot.** `SoundboardEngine`'s
voices were all one-shots; a loop sets `AudioFormatReaderSource::
setLooping` and `trigger()` on an already-running loop STOPS it. That
one decision is what makes the board, the keyboard and a Stream Deck
button all behave the same with nothing extra wired up - a Stream Deck
press already goes through `trigger`, so it started and stopped loops
the moment the engine did.

- `Voice` now remembers its `name` and whether it `looping`s, which is
  the only way to find a running loop again and stop it.
- **Voice stealing never takes a running loop while a one-shot is
  available.** Pulling the rain out from under a battle to play a door
  creak is worse than losing the creak. With 16 voices this is rare, but
  a board with several ambience beds makes it reachable.
- `stopAllVoices()` (the panic button) stops loops too, and there is a
  check for exactly that - a loop would otherwise be the one thing Stop
  all couldn't silence, which is the opposite of what a panic button is
  for.
- The board polls `getPlayingLoopNames()` at 4 Hz rather than being told,
  because a loop can stop from places the grid never sees: the panic
  button, a Stream Deck press, or stealing.

**Drag-to-rearrange is a SWAP, not an insert** (`swapSlots`). An insert
would shift every button after the target, moving buttons the user never
touched; a board is arranged by where things physically are.

- **Everything travels with the slot, name included.** The name is the
  engine's key and the Stream Deck's payload, so a move that renamed or
  renumbered anything would silently retarget real hardware. There is a
  check for this specifically.
- `SlotButton::mouseUp` swallows the click after a drag: without it,
  rearranging a board mid-session would play half of it into the call.
- Schema 3 adds the loop flag. Same convention as 2: an older build
  refuses the file rather than rewriting it without what it can't see.

### Ducking, the update check, and revealing search matches (beta.24)

**Ducking** (`src/audio-engine/DuckEnvelope.h`, applied at step 2b of
`MasterEngine::audioDeviceIOCallbackWithContext`).

- **It ducks the MUSIC buffer before the voice is summed in.** Ducking
  the finished mix would duck the speaking voice along with it, which is
  the opposite of the point. That ordering is the whole reason this sits
  between steps 2 and 3 rather than anywhere more convenient.
- **The mic level is read AFTER the suppressor and the VST chain**, so
  whatever gate the user already runs decides what counts as their
  voice. A muted mic was cleared in step 1, so it can never hold the
  music down - worth keeping true if that ordering is ever revisited.
- **The envelope is a separate class purely so it can be tested.** All
  the behaviour worth checking (drops on speech, STAYS down through a
  pause, comes back after, inert when off, never overshoots, releases
  when switched off mid-duck) runs on made-up mic levels with no audio
  device at all. 6 checks.
- **Three test failures on the first run were the TEST being wrong, not
  the engine**: the move is exponential, so 100 ms against a 30 ms
  attack is still 3% short, and 3 s against a 600 ms release is still
  0.5% short. Confirmed by working the maths out separately before
  touching either side. If these fail again, check the expected TIMES
  before suspecting the envelope.
- Attack/hold/release are fixed rather than exposed. They are the
  numbers nobody tunes well by ear, and a badly tuned one is what makes
  ducking sound like a fault. Only amount and threshold are settings.

**The update check** (`src/app/UpdateCheck.{h,cpp}`).

- **It reports and never downloads.** An app that fetched and ran an
  executable would be doing exactly what this project's Defender history
  says not to do (see above).
- Reads `/releases`, NOT `/releases/latest`. Releases stopped being
  marked pre-release at 0.1.1-beta so "latest" would now resolve, but the
  list stays the safer read: it doesn't depend on a flag someone has to
  set right on every future release, and one accidentally published as a
  pre-release would make the update check go silent with nothing to show
  anything was wrong.
- GitHub rejects requests with no `User-Agent`. Failure of any kind -
  offline, rate-limited, captive portal, an error body - is silent by
  design; the parse simply returns invalid.
- **`isNewerRelease` compares numbers as numbers**, which is the whole
  reason it exists: a string comparison puts beta.9 above beta.23. A
  version with a qualifier is EARLIER than the same version without one
  (0.1.0 beats 0.1.0-beta.24), and an unparseable tag is never an
  update. 17 checks, including real GitHub JSON shapes.
- **`INKWYRD_UPDATECHECK=<version>` on the test harness poses as an
  older build** and hits the real API. Without that, a run on the newest
  release prints the same "nothing newer" as a run with no network,
  so the request itself would never actually be proven. Verified both
  ways: posing as beta.1 reported beta.23 with its real URL.
- `INKWYRD_VERSION_STRING` moved from `src/app/CMakeLists.txt` to the
  ROOT CMakeLists so the harness compiles against the same string the
  app does.

**Revealing search matches**: `LibraryFolderTree::setTracks` takes
`revealEverything`, and opens every folder when a search is running.
The openness from BEFORE revealing started is kept and restored when the
search clears - otherwise clearing a search would leave a whole library
hanging open, which is not the state the user left it in.

### The panic button and the Library search box (beta.23)

Both came out of a "what would improve this for its actual use" review -
running a game night, not editing audio.

**The panic button** is wiring, not new audio code:
`SoundboardEngine::stopAllVoices()` had existed since the soundboard
landed and nothing had ever called it. Now four things do - a Killswitch
button on the Soundboard window, **Esc** in `PlayerComponent::keyPressed`,
a `stopAllSounds` command in `ControlServer`, and a Stream Deck action.

- **It deliberately does NOT stop the music.** "I fired the wrong
  effect" and "end the session" are different emergencies, and Stop
  already covers the second. With 16 voices able to overlap, the first
  one had no undo at all before this.
- `MasterEngine::getSoundboard()` exists so anything already holding the
  master engine (the Player window) can reach the panic without also
  being handed the soundboard separately.

**The search box** filters `libraryTracks` in `refreshLibraryTracks()`,
which both views already rebuild from, so the folder tree follows for
free - folders whose tracks all filter out simply stop existing in the
rebuilt tree.

- **The matching rule lives in `TrackSearch.h`, not in PlaylistPanel**,
  purely so the self-test can check it without a window. It is worth
  testing because a filter that silently drops a track is
  indistinguishable, to the user, from a library that lost it. 14 checks.
- Every WORD must match somewhere, in any order ("drake blue" finds
  "Blue Drake"), rather than the query matching as one run of text.
- The haystack includes the FILENAME as well as the tags: plenty of
  libraries have untagged tracks, and that is the only way to find them.
- **Not persisted**, deliberately. A library that opened with a filter
  still applied would look exactly like one that had lost most of its
  music.

### Preview, a drag source that actually works, and the tag editor (beta.21)

**The drag from the Library to the Playlist window had NEVER worked**,
from the drop that introduced it through four releases.
`PlaylistPanel::DraggableTrackTable` overrode `mouseDrag` to start an
external file drag - but a TableListBox never receives a drag that starts
on one of its ROWS. JUCE's row components handle `mouseDrag` themselves
and start an *internal* drag from
`ListBoxModel::getDragSourceDescription` (see `RowComponent::mouseDrag`
in `juce_ListBox.cpp`); the override only ever fired on the empty space
below the last row. Fixed by listening on the table AND its children
(`addMouseListener(table, true)`) and starting
`performExternalDragDropOfFiles` from there. `LibraryFolderTree` does the
same, so the tree drags out too. It stays an OS file drag because the two
windows are separate desktop windows, which JUCE's own drag-and-drop
can't span.

**Preview** (`MasterEngine::startPreview`) is summed into the LOCAL
OUTPUT ONLY, after the Discord send and outside the local-monitoring
switch: the room never hears an audition, the spectrum display keeps
showing what Discord actually gets, and a preview is audible even with
Monitor off (which is the default while Discord is connected - obeying it
would make preview silent exactly when it's wanted). The playlist pauses
while a preview plays, and the app remembers whether IT paused it, so a
playlist the user had already paused doesn't start playing when a preview
ends. `AudioTransportSource` broadcasts a change when the stream
finishes, which is how the end of a preview is noticed without polling.

**beta.22.1 corrections, worth knowing before touching either again:**

- **`Graphics::drawImage` takes its opacity from the current colour.**
  The now-playing art was drawn straight after the glow rings, whose
  last colour was ~2% alpha, so the cover art came out nearly invisible
  and looked like the glow was on top of it. `g.setOpacity(1.0f)` before
  drawing an image that follows translucent fills. The rings are also
  skipped when there is art.
- **The preview symbol shows on HOVER, in both views** (the user's actual
  ask; beta.22 showed it only on the single selected row, and only in the
  table, so in Folders view it looked like preview had gone).
  `inkwyrd::drawPreviewGlyph` / `previewGlyphBounds` live in
  LibraryFolderTree so the test harness still links. Hover is recomputed
  from the current mouse position on move AND exit, because mouseExit
  also fires when crossing from one row's component to the next.
- **`TableListBoxModel::cellClicked` positions are relative to the ROW
  component, not the table** (beta.22.2). The table's play symbol was
  hit-tested against `getCellPosition(..., true)`, so it never matched
  below the first row. Use the header's column x and y 0.
- **MainWindow's X quits the app only on first run** (beta.22.3). It
  called systemRequestedQuit unconditionally, which was correct when
  Setup was the entire app but took the whole program down once Settings
  started floating over a running session. `MainWindow::onCloseRequested`
  now carries what the X means; showSetup leaves it unset on first run.
- **One right-click menu for both Library views**: no Volume and fade
  (the Vol column already is that control).

**The tag editor** writes through **TagLib** (vcpkg, dual LGPL-2.1 /
MPL-1.1, linked as a DLL and unmodified - see
docs/THIRD_PARTY_LICENSES.md, which now has a section on it as the one
copyleft dependency).

- `TagEditor::write` **never edits in place**: copy, tag the copy,
  re-read it to prove it still opens, then swap it in with
  `juce::TemporaryFile`. A failure anywhere leaves the original
  untouched. The cost is a file copy per save, which is nothing next to
  corrupting an album nobody has a second copy of.
- **A file the player has loaded can't be replaced** (Windows holds it
  open), so the app reports that and asks for Stop. A file being
  PREVIEWED is stopped automatically, because that one we own.
- **`TrackMetadataStore` now reads through TagLib first**, with JUCE and
  the Windows property store as fallbacks. Two readers would mean the
  lists and the editor disagreeing the moment someone saved a change.
  Verified against the real library: 56/56 MP3s still read.
- Multi-track editing: a field only gets written if the user actually
  edited it, which is what `TagField`'s leave/set/clear is for. Fields
  that differ across the selection show `<keep>`.
- The headless suite covers the write path on copies of REAL files and,
  most importantly, **decodes each file before and after tagging and
  compares every sample**. MP3 and FLAC both pass.

### Don't drive the UI with synthetic input while the user is at the machine

The launch test for this drop injected mouse clicks and keystrokes to
open a right-click menu. A screen capture showed why nothing was being
found: **the user was playing a game full-screen, and the clicks were
landing in it.** Synthetic input goes to whatever has focus, not to the
app you meant.

So: before any test that moves the cursor or sends keys, check whether
the user is actually using the machine, and prefer tests that need no
input at all (headless suites, or PrintWindow screenshots of a window
that is simply open). `PrintWindow` also returned black frames for an
occluded window in this session - JUCE 8 renders with Direct2D - so a
capture that comes back empty is a reason to stop and look, not to
retry.

### User-made skins (beta.20)

Colours, fonts, two metrics and the logo now come from a file a user can
write: `%APPDATA%\Inkwyrd Audio\skins\<Name>\skin.json`, plus an
optional logo image. A folder per skin rather than a bare .json, so it
can carry that image and be zipped and shared as one piece.

- **The palette stayed as plain names.** `inkwyrd::theme::accent` and
  friends are now mutable globals assigned by `applyPalette()` rather
  than constants - 40-odd paint sites were left untouched instead of
  becoming `palette().accent`. They are MESSAGE-THREAD ONLY; painting is
  their only reader and nothing on the audio thread may touch them.
- **`SkinLoader` is pure over `juce::var`** and lives in the test
  target's sources, so a skin author's real mistakes (a typo, a missing
  key, a file from a newer version) are covered by `INKWYRD_SELFTEST`.
  Same skip-if-newer rule as every other stored file here.
- **Everything is optional and unknown keys are ignored**, which is what
  keeps skins working in both directions as the app gains colours.

**THE TRAP, and it bit three times in one launch test: anything that
COPIES a palette colour rather than reading it at paint time has to be
told a skin changed.** Three kinds turned up:

1. JUCE's own colour IDs - `InkwyrdLookAndFeel`'s 86 `setColour` calls
   are copies, hence `refreshColours()`.
2. Components that set their own label colours in a constructor
   (`PlayerComponent`, `VoiceFxComponent`, `SoundboardGridComponent`).
   Fixed by moving those into `lookAndFeelChanged()` - JUCE calls it on
   every child when a window's look and feel changes - and calling it
   once from the constructor.
3. Soundboard pads, which are HANDED their colours by `applyAppearance()`
   rather than reading them; empty pads stayed green under an amber skin
   until `lookAndFeelChanged()` re-applied all of them. A filled pad
   keeps the colour the user chose for it, which is correct.

Grep for `setColour(` outside a `paint()` before adding a component: if
it takes a palette value, it needs the same treatment.

- **`titleBarHeight` is clamped 28-80** and re-applied by
  `DetachableWindow::applyThemeMetricsToAll()`, since a window holds it
  rather than reading it. A two-pixel title bar is a window that can't be
  dragged.
- **A bad skin never breaks the app**: it keeps the previous look and
  reports under the Skin picker. Verified with a deliberately corrupt
  `skin.json`.
- The Settings picker **applies and persists immediately** rather than on
  Save & Apply - previewing is the point of choosing a skin.
- Three example skins (Amber, Midnight, High Contrast) are written once,
  guarded by an explicit `AppSettings` flag like the other one-time
  steps, so deleting them is permanent.

### Sprite skins: per-widget images (branch `sprite-skin`, not yet released)

The user asked for a sprite-based, Winamp-STYLE skin (their words: plan
"a sprite-based LookAndFeel for a classic Winamp-style skin"). That
supersedes the beta.16 note above that Winamp was "only an example" -
but the constraints they set keep it far from a Winamp clone:

- **Every Player control stays on the Player's main face** (positions may
  move, nothing moves to another window).
- **Resizable nine-slice everywhere** - no fixed-size bitmap faces.
- **Original art only.** Never Nullsoft's bitmaps, no `.wsz` loading.
- Their local **ComfyUI** as a starting point for the art.

How it's built:

- **An optional `"sprites"` section of the existing `skin.json`**, not a
  separate skin system: sheet + `items` of `{rect, slice, tile}`. Parsed
  by `SkinSprites` (`src/app/gui/SkinSprites.{h,cpp}`), pure over
  `juce::var` + `juce::Image`, compiled into the test target. Schema
  stays 1: an older build ignores the unknown key and shows the palette.
- **Every LookAndFeel method asks for a sprite first and falls back to
  the drawn code**, so a skin can supply one sprite and the built-in look
  (no sprites) is untouched. Covered: window body
  (`fillResizableWindowBackground`), title bar (+`@inactive`), title
  buttons, buttons, icons, tick boxes, sliders (track/fill/thumb, fill is
  CLIPPED not squeezed), scrollbars, text fields, combos, popups,
  `drawPanel`/`drawInsetWell` (the Player display asks for `display`,
  falling back to `well`).
- **States fall back through chains** (`@ondown` -> `@on` -> `@down` ->
  plain). **Per-control sprites** are `<base>.<componentId>` and win over
  the generic one through the whole chain. `icon.<id>` replaces a
  button's LABEL, drawn at natural size - that's how glyph buttons stay
  resizable (background nine-slices, glyph doesn't). The label text stays
  set, so UI Automation still finds buttons by name.
- **`SkinSpriteNames.h` is the single list** of sprite names and
  component IDs. The C++ typo check, the self-test, and
  `tools/skin-builder` all read it. `build_skin.py --check` greps every
  `setComponentID` against it.
- **The Player's on/off buttons now carry real toggle state**
  (`setToggleState(..., dontSendNotification)` alongside the existing
  text) - a sprite needs it to light up. Visible in the DRAWN look too:
  engaged toggles now fill with `accentSoft`, and **Mic muted lights in
  `warning`** (the button's own `buttonOnColourId`), not green.
- Pixel art: `lowResamplingQuality`, which JUCE 8's Direct2D renderer
  maps to `D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR` (checked in
  `juce_Direct2DGraphicsContext_windows.cpp`, not assumed). `scale` is
  screen px per sheet px; optional `sheet2x` is used once a sheet pixel
  covers >= 1.5 physical pixels.
- **Pixel Phosphor**, the example sprite skin, is generated by
  `tools/skin-builder/build_skin.py`, committed under
  `src/app/skins/Pixel Phosphor/`, embedded with `juce_add_binary_data`
  and written once on first run behind its own flag
  (`spriteExampleSkinWritten`, separate from the palette examples' flag
  so existing users get it). It never overwrites a folder of that name.
- `comfy_textures.py` drives ComfyUI (Flux dev fp8) for the window and
  display textures only; `build_skin.py --textures` crops, flattens the
  lighting, pixelises, tiles and posterises them. **The shipped example
  uses no generated textures** - model licence not yet checked. See
  `tools/skin-builder/README.md` for what made textures tile.

Verification: 40-odd sprite checks in `INKWYRD_SELFTEST` (fallback
chains, every author mistake, and actual pixels: corners keep their
size, the middle stretches without blending, scale 2 doubles, tiles
repeat). The drawing checks were **seen to fail** against deliberately
broken nine-slice/tiling code before being trusted. **`INKWYRD_SKINRENDER=<dir>`
(+ `INKWYRD_SKIN=<skin folder>`)** paints a gallery of real widgets through
the real LookAndFeel at 1x and 2x - use it to judge art without launching
the app. One real launch confirmed Player/Library/Playlist all skinned.

**Gotcha that made every pixel check fail at first:** on Windows a
`juce::Image` is a Direct2D bitmap by default, and nothing drawn reaches
its pixels until the `juce::Graphics` is DESTROYED. Scope the Graphics
before `getPixelAt()`.

**Gotcha in the build:** editing a header while MSBuild is mid-build can
leave an .obj compiled against the OLD header but timestamped after the
edit - it isn't rebuilt, and a struct layout mismatch between two .objs
shows up as heap corruption in a destructor (here: `~SkinLoadResult`).
Touch the edited files and rebuild.

Not done: a pixel/bitmap FONT (fonts stay installed-family names - a
bundled font is a licensing decision), sprite soundboard pads (pads carry
the user's own colours), table headers, and deriving layout row heights
from sprite metrics (short controls shrink corners proportionally
instead).

### Skin fonts: bundled font files, and Silkscreen in Pixel Phosphor

The standing rule "nothing is bundled - a font is a licensing decision"
was the right default; the user chose **Silkscreen** (SIL Open Font
License) for the pixel skin, which permits bundling in a closed-source
app with the licence alongside. So a skin can now carry font files:
`"fontFiles": [...]` in skin.json, loaded by
`InkwyrdLookAndFeel::setSkinFonts()` via `Typeface::createSystemTypefaceFor`.
The font and `OFL.txt` live in `tools/skin-builder/fonts/Silkscreen`
(downloaded from google/fonts with the user's OK), are copied into the
generated skin, embedded, and listed in docs/THIRD_PARTY_LICENSES.md.

Two things about JUCE 8 fonts that cost time:
- **`getTypefaceForFont()` override** is the one hook every font lookup
  goes through, so skin families resolve there, and JUCE's default sans
  maps to the skin's `label` family - which is how a skin font reaches
  labels, lists and hand-painted text, not just buttons and titles.
- **...but a `Font` caches the typeface it first resolved to**
  (`SharedFontInternal::getTypefacePtr`), and a Label's default font never
  asks again - labels, slider value boxes and combo boxes stayed Segoe UI
  after the override worked everywhere else. `getLabelFont()` rebuilds a
  default-family label font in the skin's family at paint time.

**Layout now measures text.** A wide font made JUCE squeeze captions to
fit fixed widths (that's what looked "crushed"). `PlayerComponent::resized`
sizes buttons, captions and slider value boxes from their widest possible
text (`InkwyrdLookAndFeel::buttonFont()` is the one font both drawing and
measuring use), with the old fixed widths as minimums and sliders capped
at their old 140px - so the built-in look lays out exactly as before.

Not done: snapping pixel-font sizes to multiples of 8 (Silkscreen is
sharpest there; at the app's 12-15px it's slightly soft but readable), and
the same text-measured layout for windows other than the Player.

### Example skins are versioned and kept current (after beta.31)

beta.31 exposed it: a user who already had Pixel Phosphor never got the
Silkscreen update, because example skins were written ONCE behind a
settings flag and never touched again. Now:

- **Every shipped skin is a folder in `src/app/skins`** - the flat ones
  too (Amber/Midnight/High Contrast used to be palettes in C++). CMake
  zips the lot at configure time (`execute_process` + `cmake -E tar`,
  with the files in `CMAKE_CONFIGURE_DEPENDS`) and embeds the one zip, so
  adding a skin is adding a folder.
- **skin.json has a `"version"`**, read into `SkinLoadResult::version`
  and written by Export. For shipped skins it drives updates.
- **`ExampleSkins::install()`** (pure over files, fully self-tested):
  installs a new skin; replaces a user's copy ONLY if it's an older
  version AND every file of ours still matches the fingerprints in the
  folder's `.inkwyrd-example.json` manifest; never touches an edited
  copy; never recreates a deleted one (the last-installed version per
  skin is kept in `AppSettings::exampleSkinVersions` for exactly that).
  Files the user ADDED to a skin folder are ignored and survive updates.
- **Copies from before manifests** (beta.30 flat skins, beta.31 Pixel
  Phosphor) count as ours when skin.json matches apart from `version`
  (compared as values: key order and 6 vs 6.0 don't matter) and every
  other file matches byte for byte. Checked against the user's real
  skins folder before shipping: all four matched.
- The old flags (`exampleSkinsWritten`, `spriteExampleSkinWritten`) are
  read once to seed those versions at 1.
- `INKWYRD_INSTALLSKINS=<folder> INKWYRD_SKINSZIP=<zip>
  [INKWYRD_SKINRECORD=<json>]` runs the installer on any folder - use it
  on a COPY of a user's skins folder to see what an upgrade will do.

**When changing a shipped skin: bump its number** (`VERSIONS` in
build_skin.py for pixel skins, the `"version"` in skin.json for flat
ones). An unbumped change reaches new installs only.

Seven shipped skins: the built-in flat green (code, not a folder), flat
Amber/Midnight/High Contrast, and Pixel Phosphor/Amber/Midnight/High
Contrast from `build_skin.py --all` (`THEMES` holds each scheme; Phosphor's
values are its original ones exactly - regenerating it was checked to be
byte-identical apart from the version).

### The white band when resizing a window (fixed on `sprite-skin`)

Reported with the sprite skin, but present since the custom title bars
(beta.30 did it too): dragging a window's corner showed a white band at
the growing edges before the content caught up.

**Cause:** while a window is being resized, Windows 11's compositor fills
any area the app hasn't drawn yet itself, in a colour taken from the
window's light/dark theme - and an unset theme means light.
**Fix:** `DWMWA_USE_IMMERSIVE_DARK_MODE` on every layout window
(`applyCompositorTheme()` in DetachableWindow.cpp), following the skin:
dark for a dark `panel` colour, light for a light one, re-applied when the
skin changes. Real Player, real drag: white on 10/24 moves -> 0/24, with
JUCE's Direct2D renderer left as it was.

**Three fixes that looked right and measured as nothing** - don't re-try:
a dark window-class background brush (`GCLP_HBRBACKGROUND`), filling
`WM_ERASEBKGND` dark, and JUCE's software renderer. Each was shipped to the
user for a hand test first, which is how a day went: after the third, the
flash was measured instead - `INKWYRD_RESIZETEST` (see
`src/audio-engine-test/ResizeFlashTest.cpp`), which found the answer in
two runs. `=dragapp` drags a RUNNING Inkwyrd window with the real mouse:
back up `%APPDATA%\Inkwyrd Audio` first, get the user's go-ahead, and tell
them right before, because it takes over their mouse. The header of that
file records three measurement traps, each of which gave a confident
wrong answer first.

**Same function, second fix - the "gap" between docked windows.** Docked
windows are exactly flush (GetWindowRect and the DWM visible bounds
agree to the pixel), but Windows 11 draws a 1px semi-transparent border
just INSIDE every window, so a join showed two of them: a 2px grey line.
`DWMWA_BORDER_COLOR = DWMWA_COLOR_NONE` removes it (`INKWYRD_RESIZETEST=seam`
measures two flush test windows; the real Player/Playlist join was
checked the same way). Corners follow the skin: `cornerRadius` 0 ->
`DWMWCP_DONOTROUND`, so a square pixel skin docks without notches.

Also learned: Debug builds paint ~10x slower than Release (46 vs 5 ms for
a full Player paint), which makes any resize artifact look far worse -
judge UI smoothness on Release.

### Not yet built

- **Dragging from the folder tree onto the Playlist window.** The table
  is a drag source (a real OS file drag); the tree isn't yet, so it uses
  the "Add to playlist" button.
- The same fully-drawn treatment for the other four windows - their
  content is still stock widgets wearing the palette.

## Auto-muting the user in Discord: the RPC spike (answered - it works)

The problem: in a Discord call there is the user, and there is Inkwyrd as
a separate bot "person". The moment the user's mic goes live through
Inkwyrd's voice FX, their voice arrives twice. Manually muting yourself
in Discord every time is the obvious workaround and a bad one.

**Confirmed working**: Inkwyrd can mute the LOCAL Discord client over
Discord's RPC socket, authorised by the user themselves, with no
whitelist application. Since every Inkwyrd user creates their own Discord
application, every user is the OWNER of the app they're authorising -
which is the case that turns out to be permitted.

Note this is a completely different mechanism from server-muting via
`PATCH /guilds/{id}/members/{user}`, which is blocked by role hierarchy
and impossible for a guild owner. This mutes the user's own client
locally, needs no server permissions, and works in any guild.

- Transport: named pipe `\\.\pipe\discord-ipc-0`, 4-byte LE opcode +
  4-byte LE length + JSON body. Opcode 0 = HANDSHAKE, 1 = FRAME.
- HANDSHAKE with `{"v": 1, "client_id": ...}` returns READY and
  identifies the logged-in user.
- Then AUTHORIZE with scopes `["rpc", "rpc.voice.write"]`, which puts a
  consent dialog in front of the user and returns a short-lived OAuth
  code.
- `rpc.voice.write` is what `SET_VOICE_SETTINGS` (the actual mute) needs.

### The payload shape is the whole trick, and its error message lies

**Send AUTHORIZE with NO `redirect_uri` field at all.** Discord defaults
to the first redirect URI registered on the application. The app does
need one registered - any real https URI; `https://inkwyrd.com/rpc` is
what this was proven with - but it must not be SENT.

Sending it, even a byte-exact match of the registered one, is refused
with `code=5000 'Redirect URI cannot be used in the RPC OAuth2
Authorization flow'`. Userdoccers' RPC reference explains why:
`redirect_uri` is "only applicable if using the ws transport", and this
is the IPC transport, where the field simply doesn't belong.

The trap that cost the most time here: with NO redirect URI registered
on the application, omitting the field returns `Missing "redirect_uri"
in request`. That reads as "this field is required" and is not what it
means - it means "there is no registered URI to fall back on". Acting on
the plain reading sends you down the path of supplying the field, which
is refused by a *different* message, and the two together look like a
whitelisting wall. They aren't one. Registering a URI and then not
sending it is the combination that works.

Also worth knowing: the desktop client caches the application's OAuth
metadata at startup, so a redirect URI added while Discord is running is
invisible until a full **Quit Discord** from the tray (closing the window
leaves it running). Ruled out as the cause here, but it will waste a
session if it isn't.

### Proven end to end (`scratchpad/rpc_mute_spike.py`)

The full chain runs: HANDSHAKE -> AUTHORIZE -> token exchange ->
AUTHENTICATE -> GET_VOICE_SETTINGS -> SET_VOICE_SETTINGS -> restore. It
really does mute and unmute the local client.

Measured details worth keeping:

- The access token comes back with `scope='rpc.voice.write rpc'`,
  `expires_in=604800` (7 days), and a refresh token. So this needs
  ordinary refresh handling, not a re-consent every session.
- `AUTHENTICATE` with that token is required before `SET_VOICE_SETTINGS`
  will be accepted; the handshake alone is not enough.
- `GET_VOICE_SETTINGS` returns the current `mute`/`deaf` state. **Read
  it before muting and put it back afterwards.** Someone who was already
  muted must not be silently unmuted when Inkwyrd's mic stops.
- The OAuth code is single-use and expires in about a minute, so the
  exchange has to happen immediately in the same flow.

### Two more traps, both of which look like auth failures and aren't

- **`redirect_uri` is required for the TOKEN EXCHANGE but must be absent
  from AUTHORIZE.** Opposite rules for the two calls. The token endpoint
  is ordinary HTTP OAuth, where the URI must match the one the
  authorisation was issued against - so send the application's first
  registered URI, the one AUTHORIZE silently defaulted to.
- **Send a real `User-Agent` on the token request.** Python's urllib
  defaults to `Python-urllib/3.x`, and **Cloudflare** - not Discord -
  rejects that with `HTTP 403: error code: 1010`. It reads exactly like
  a bad client secret or a refused scope. It is neither. Discord's API
  docs require a descriptive agent; any real one works.

### Wired into the app (`src/app/DiscordRpcClient.{h,cpp}`)

Everything runs on one background thread: the pipe reads block, the
token exchange is network I/O, and AUTHORIZE waits on a human clicking a
consent dialog. None of that belongs on the message thread.

Three decisions worth not re-deriving:

- **No client-id setting.** Bot tokens are
  `base64url(application id).timestamp.hmac`, so the id the RPC flow
  needs is already inside the bot token the user configured -
  `deriveApplicationId()` pulls it out. One less field, and one less
  chance to paste the wrong value. Confirmed against a real launch: the
  log's `bot user id 1543399962723745792` matches the application id
  exactly. Unit-tested under `INKWYRD_RPCTEST=1`, including that a
  malformed token derives NOTHING rather than something plausible - a
  wrong id fails at the handshake, a long way from its cause.
- **The mute hangs off `MasterEngine::onMicMuteChanged`, not off the
  Player window's button.** The Stream Deck control socket toggles the
  same mic, and a listener attached to the button would have missed it
  entirely. Fires on real transitions only.
- **`GET_VOICE_SETTINGS` before muting, always.** That captured value is
  what gets restored - reading it afterwards would only ever read our
  own mute back, and someone who was already muted before Inkwyrd
  touched anything must not find themselves unmuted later. The worker
  also restores it on shutdown, which needs
  `ignoreExitSignalForRead`: without it, the exit signal that triggers
  the unmute aborts the very read that confirms it.

Not started automatically: `applyDiscordRpcSettings()` requires the
toggle, a derived application id, a client secret AND a refresh token
before it enables anything. Enabling with a missing piece would sit
there failing to connect, which reads as a bug rather than an
unfinished setup.

### Verified, and the one step that can't be automated

Launch-tested for real: Settings renders the new section, the app
connects as before. The final Authorise click happens in **Discord's own
consent dialog**, which is a grant of access to the user's account - not
something to automate on their behalf. The protocol underneath it is
already proven end to end by `scratchpad/rpc_mute_spike.py`, which sends
the identical payloads.

Also worth knowing for any future launch test: JUCE's `TextEditor` does
**not** expose UI Automation's `ValuePattern`, so a password-style field
can't be filled that way. Focus-plus-clipboard-paste didn't land either.
Typing into these fields is a manual step.

Design constraint already agreed: **do not override the user's mic at
session start.** Plenty of people will never touch the voice FX feature,
and an app that mutes you in Discord the moment it launches is hostile.
The mute follows the mic going live, not the session opening.

## Mic noise suppression: the RNNoise spike (measured, not assumed)

The ask was noise suppression and echo cancellation "as close to
Discord's own as possible", built in. This spike answers the noise
suppression half. `src/mic-spike/` is a standalone, JUCE-free executable
that measures the library rather than the plumbing around it: it takes a
CLEAN speech recording, mixes in synthetic mic noise (broadband hiss plus
50Hz hum) at a stated SNR, runs it through RNNoise, and compares clean vs
noisy vs denoised sample by sample.

**Results, 16s of speech, portable (non-AVX2) build:**

| input SNR | background in the PAUSES | SNR during SPEECH | cost |
|---|---|---|---|
| 5 dB  | -48.4 dB | +5.1 dB | 2.4% of one core |
| 10 dB | -48.8 dB | +0.5 dB | 2.5% of one core |
| 20 dB | -39.1 dB | -9.2 dB | 2.5% of one core |

RNNoise's own VAD came out at 0.90 on speech frames and 0.011 on silent
ones, so it is genuinely classifying rather than applying a blanket gain.

Two things worth taking from that table. The pauses go essentially
silent in every case - that is the effect people actually notice on a
call. But during speech it only helps on a genuinely noisy mic; on a
clean one (20dB SNR) it measurably *damages* the voice. Some of that
-9.2 dB is benign spectral shaping that a waveform-domain SNR punishes
harshly, but the direction is real. **So this ships as a user toggle,
not always-on**, and the default should probably be off for anyone whose
mic is already quiet.

**Echo cancellation is NOT covered by this.** RNNoise is a suppressor,
not an AEC - it has no reference signal and cannot know which part of
the mic input is the user's own speakers playing Discord back at them.
That needs a separate component (WebRTC's APM or speexdsp's echo
canceller). Inkwyrd's case is unusually favourable there and worth
remembering when it's built: the bot's own output is a signal we
generate, so we already hold a perfect reference for at least that half
of the echo path.

### Two real traps, both of which fail silently

1. **vcpkg's `rnnoise` port is unusable AND its model is wrong.** It
   declares `"supports": "!windows & !arm"` (it's an autotools wrapper,
   so it can't configure with MSVC), which is why
   `third_party/rnnoise/CMakeLists.txt` builds the C sources directly
   instead. Fine. The trap is the model URL: copying the port's
   `vcpkg_download_distfile` line pairs the v0.2 SOURCE with a model
   generated for upstream's `main` branch, after the network gained skip
   connections feeding its output layer. That model declares `dense_out`
   with **1536** inputs; v0.2's `rnn.c` feeds `dense_out` from
   `gru3_state`, a **384**-float buffer. Nothing errors - `linear_init`
   succeeds, `rnnoise_create` returns non-NULL - and the net reads 1152
   floats of adjacent struct memory as activations. Symptoms, measured:
   VAD a coin flip (55% "speech" on speech frames, 47% on silent ones),
   band gains stuck near 0.5, and a flat -3.3 dB applied to noise and
   -3.9 dB to voice alike. The right model version is in the source
   tarball's own `model_version` file (`0b50c45` for v0.2), which
   upstream's `download_model.sh` reads. The CMakeLists now reads that
   file and hard-fails on a mismatch, because there is no runtime
   symptom that says "wrong model" rather than "RNNoise isn't very
   good".
2. **RNNoise works in int16 RANGE as floats** (-32768..32767), not
   -1..1. Feed it normalised audio and it does almost nothing, because
   everything looks like silence. Upstream's own `rnnoise_demo.c`
   confirms this - it reads `short` and assigns straight to `float`.

### Wired into the app (`src/audio-engine/NoiseSuppressor.{h,cpp}`)

Runs on the mic buffer in `MasterEngine`, **before** the VST chain - the
plugins are there to shape the voice, and shaping a signal that still
has the room in it means the FX process the room too. Toggled from the
Voice FX window, off by default, persisted as `noiseSuppressionEnabled`.

Three mismatches it absorbs, none of them optional:

- **48kHz only.** No other rate exists for RNNoise. WASAPI is usually
  already there, but 44.1k is common enough that silently doing nothing
  would be a bad answer, so it resamples in and out.
- **Fixed 480-sample frames** against whatever block size the driver
  chose.
- **Mono.** Channel 0 is analysed and the result written to both, rather
  than running two independent suppressors that could gate differently
  and smear the image. Channel 0 rather than an average, because
  averaging a genuine stereo pair can partially cancel if the capsules
  are out of phase.

**Not `juce::AbstractFifo`, and this is the subtle one.**
`juce::LagrangeInterpolator::process()` decides for itself how many
INPUT samples it needs to produce a requested number of outputs, and
reports that back. A FIFO can't un-read the surplus, so anything
read-but-unused has to be discarded - a few samples per block, every
block, which is a slow drift and a click each time it accumulates past a
sample. Plain compacting buffers consume exactly what the interpolator
reports using. The memmove is over a few hundred floats and allocates
nothing.

Covered by `INKWYRD_NOISETEST=1`, which is really testing the PLUMBING
rather than RNNoise (the library itself was measured in
`src/mic-spike`): 48k/480, 48k/512, 44.1k/441 and 44.1k/1024 all
attenuate a noise-only signal by 72-75dB with zero underruns, and
disabled is asserted to be a true no-op rather than a quiet passthrough.

Also: v0.2's tarball is missing `os_support.h`, which its own scalar
`vec.h` path includes. That path is evidently never compiled upstream
(everything real hits SSE/NEON), so `third_party/rnnoise/shim/` supplies
the one macro it needs. Worth knowing that the scalar path is the
least-travelled code in the library - though it was cross-checked here
against an AVX2 build and produced bit-comparable results.

### How the wrong model was actually found

Not by reading the code. Reading it found nothing - the arithmetic is
correct, and a scalar build and an AVX2 build agreed to the decimal,
which ruled out MSVC miscompilation. What found it was refusing to
accept a suspicious measurement: a uniform -3.2 dB applied to noise and
voice alike is the signature of a network outputting zero, so the
question became "why is the net output zero" rather than "is RNNoise
weak". Printing a VAD histogram instead of a mean was the step that
turned "mean 0.5" (which could mean 'never commits') into "bimodal 0 or
1, and uncorrelated with speech" (which can only mean the input to the
net is wrong). From there, comparing `init_rnnoise`'s declared layer
sizes against what `rnn.c` actually passes made the mismatch obvious in
about a minute.

The first version of the spike synthesised a "voice" from stacked
harmonics rather than using a recording, and it reported the same flat
-3.2 dB - which at the time looked like an explainable result ("it's a
trained model, a synthetic voice is out of distribution"). It wasn't;
it was the bug, wearing a plausible excuse. Using real speech (Windows'
own SAPI can write a 48kHz mono WAV, which is how the fixture here was
made) removed that excuse and made the number impossible to rationalise.

## Getting ready for a public beta (pre-release hardening)

Prompted by "what should I consider before releasing this publicly?" -
an audit of the repo rather than of the code's behaviour. Four things
were found and fixed; the licence question is deliberately still open.

### The Visual C++ runtime was missing from both downloads

**The most serious of the four, because it makes the app not start at
all.** The vcpkg triplet links the CRT dynamically
(`VCPKG_CRT_LINKAGE dynamic`), so `Inkwyrd Audio.exe` and vcpkg's
`tag.dll` import `MSVCP140.dll`, `VCRUNTIME140.dll` and
`VCRUNTIME140_1.dll`. Those are not part of Windows - they arrive with
the "Microsoft Visual C++ 2015-2022 Redistributable". A development
machine always has it. A clean install may not, and neither the ZIP nor
the installer shipped it or chained the redistributable.

What a tester would have seen: a bare "The code execution cannot proceed
because MSVCP140.dll was not found", from the loader, with no mention of
Inkwyrd anywhere in it. Reports of that are indistinguishable from any
other "it doesn't work".

Found by walking the real import tables with `dumpbin /dependents`
recursively over every shipped binary and classifying each dependency as
shipped / System32 / absent - not by reading CMake and assuming. The
`api-ms-win-crt-*.dll` entries in that output are a red herring: they
are API-set stubs resolved by the OS's own `ucrtbase.dll`, present on
every Windows 10 and 11, and must NOT be shipped.

Fixed in CMake via `InstallRequiredSystemLibraries` plus a POST_BUILD
copy (`inkwyrd_copy_msvc_runtime`), rather than a hardcoded path or an
edit to each packager:

- It resolves the redistributable matching whichever toolset is
  building, so a Visual Studio update can't leave a stale runtime being
  shipped.
- Both packagers already glob `*.dll` next to the exe, so the ZIP and
  the installer picked this up with no change to either.
- `CMAKE_INSTALL_UCRT_LIBRARIES FALSE` - see the API-set note above.
- Configure FAILS if the list comes back empty. Shipping downloads that
  don't start, silently, is the exact failure being fixed.
- `make-portable-zip.ps1` throws if the three required DLLs aren't in
  the staged folder, because a ZIP missing them works perfectly on this
  machine and fails on everyone else's.

It ships the full eight-file redistributable set, not the three actually
imported. Deliberate: they are Microsoft-signed, add about 1.4 MB, and
`msvcp140_atomic_wait.dll` in particular is what C++20's
`std::atomic::wait` pulls in - this codebase is full of `std::atomic`,
so the import list is one ordinary code change away from growing.

**Verifying it without a clean VM.** This is Windows 11 Home: no Windows
Sandbox, no Hyper-V, no VM tooling installed. Two things were done
instead, and the first attempt at each was wrong in an instructive way:

1. **A symbol-level check** that the redist copies actually export every
   CRT symbol the binaries import (331 of them). This matters more here
   than it looks - see the `__std_find_first_not_of_trivial_pos_1` note
   under "Toolchain gotchas": this project has already been bitten once
   by a CRT that didn't export what the toolset emitted. The shipped
   runtime is 14.44.35211 while this machine's System32 has 14.50.35719,
   so shipping genuinely downgrades what the app loads.
   *The first attempt reported "all symbols present" having checked ZERO
   symbols* - `Get-ChildItem -Include` with no wildcard in the path
   returns nothing, so the loop never ran. A pass with a zero count is
   not a pass; the script now prints the count and says INCONCLUSIVE
   when it is zero.
2. **A real A/B on the real binaries**, with the loader restricted to the
   package folder (`LoadLibraryExW` with
   `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`, which excludes System32 - exactly
   the clean-machine condition). Without the shipped runtime: error 126,
   ERROR_MOD_NOT_FOUND. With it: loads, resolving from the package
   folder.
   *The first attempt did this from PowerShell and was meaningless*: the
   loader resolves an import by module NAME against what is already
   loaded in the process before it ever consults the search path, and
   the host process may well already have the CRT in it. The probe is
   now a tiny `/MT` (static CRT) native exe that aborts if
   `msvcp140.dll` is already present in its own process.

Finally, the real app was launched from a copied package and its loaded
modules enumerated: all three CRT DLLs resolved from the package folder,
not System32. That is the mechanism confirmed end to end.

**Still worth doing on a genuinely clean machine** when one is
available. The above proves the dependency and proves the fix; it cannot
prove the absence of some *other* clean-install-only dependency.

### A crash left nothing behind

There was no crash handler anywhere - no `setApplicationCrashHandler`,
no dump, nothing. A tester's "it just vanished" was unanswerable.

Note for future sessions: there WAS already a log. `logLine()` in
`src/discord-voice/Log.h` has been writing a log file all along;
grepping for `FileLogger` or `juce::Logger` misses it entirely and
produces the wrong conclusion.

Three changes:

- **A crash handler** that writes a dated block plus
  `SystemStats::getStackBacktrace()`. Verified by actually crashing:
  `INKWYRD_CRASHTEST=1` on the test harness installs the same handler
  and dereferences null. A crash handler that silently fails to fire is
  worse than none - it buys false confidence - so this is proven rather
  than assumed. The backtrace resolves system frames only (no app
  symbols in a Release build without PDBs), so it establishes *that* a
  crash happened and when, with the preceding log lines for context; it
  does not point at a line. A minidump would, and is the obvious next
  step if crash reports start arriving that the log can't explain.
- **`logCrashLine()` deliberately does not take `logLine`'s mutex.** It
  runs from an unhandled-exception filter, and the thread that crashed
  may have been holding that lock when it died - blocking there turns a
  crash that writes a usable log into a hang that writes nothing. A torn
  line is the better outcome.
- **Logs rotate instead of truncating.** They moved into a `logs`
  subfolder, and the previous run is kept as `log-previous.txt`. The old
  behaviour deleted the log at startup, which meant the first thing
  anyone does after a crash - open the program again - destroyed the
  only evidence before they could report it. A pre-existing `log.txt` is
  migrated to `log-before-upgrade.txt` on first run. Settings gained an
  **Open log folder** button (and the window's fixed height had to grow
  by that row's 36px, or Save falls off the bottom - it has no scroll
  view).

### The log is now something people are asked to send

Which changes what may go in it. Checked first, and the existing code is
careful on purpose: neither gateway logs its own payload, `sendJson` is
silent, and `VOICE_SERVER_UPDATE` logs the voice token's LENGTH rather
than the token. **No credential currently reaches the log.**

`LogRedaction.h` is the net under that care, so one careless
`logLine(payload)` in a future session can't quietly undo it. Two
layers:

- **Exact values**, registered from AppSettings at startup and whenever
  one changes. Precise, and it covers the client secret and refresh
  token - plain alphanumeric runs that no pattern could safely tell from
  a checksum or an ID.
- **A shape check** for Discord bot tokens, for a secret that reaches
  the log before registration.

The trap worth remembering: **secrets shorter than 8 characters are
ignored**. An unset setting is an empty string, and a naive replace of
the empty string matches at every position - which would fill the log
with redaction markers and destroy exactly the diagnostics it exists to
protect. There is a check for that case specifically.

### A web page could drive the control server

`ControlServer` is loopback-only with no auth, on the reasoning that
nothing outside the machine can reach it. True of the network, false of
the browser: a WebSocket handshake is not subject to same-origin rules,
so any page the user had open could connect to `ws://127.0.0.1:39231`
and fire the Soundboard Killswitch mid-session.

Fixed by refusing any handshake carrying an `Origin` header. It works
because of an asymmetry: a browser always sends one and page script
cannot suppress it (a sandboxed iframe sends the literal `null`), while
the Stream Deck plugin's Node `ws` client sends none unless asked. See
`ControlOrigin.h`. Localhost origins are refused too - a page on a dev
server is still a page.

This does not stop a hostile local program, which can simply omit the
header. Nothing short of real authentication would, and a process
running as the user has far worse options available than skipping a
track.

Refused connections are remembered by id and their messages dropped, not
just closed: `close()` asks the peer to go away but doesn't guarantee
nothing was already in flight behind the handshake.

### Issue templates, and what is still open

`.github/ISSUE_TEMPLATE/` gained a bug form (version, which download,
steps, reproducibility, logs) and a feature form that asks **what the
person is trying to do at the table** before what button they want. The
bug form says in its header not to paste tokens or the settings file.

**Still open, deliberately:**

- ~~No LICENSE file~~ - **resolved**, see "The licence decision" below:
  source-available and proprietary. That section also records the two
  obligations it brings with it.
- **No CI.** Every release is still built by hand from a working copy.
- **No code signing.** The Defender false-positive story is unchanged.
- **The version was NOT bumped** by this work. These changes need a
  release to reach anyone, and that release is waiting on the licence
  decision.

## The licence decision (source-available, proprietary)

Taken deliberately after laying out the options, with one instruction
from Troy: **"I'd rather not allow forking at this point."** That single
constraint decided it.

`LICENSE` at the repo root: free to use for anything, personal or
commercial, on any number of your own machines; source public to read and
build for yourself; no redistribution, no derivative works, no charging
for it, without written permission.

### Why not the obvious alternatives

- **AGPLv3** was the cheapest option and was rejected on that
  instruction. It is worth remembering *why* it was cheap, because it
  stays true: JUCE 8 is dual-licensed AGPLv3 / commercial, so the AGPL
  route carries no revenue cap, no tier tracking and no Steinberg
  question. Everything below is the price of not taking it.
- **PolyForm Strict 1.0.0** matches "no forking" exactly and is
  lawyer-drafted, which a hand-written licence is not - but its permitted
  purposes are **noncommercial only**. That would bar a paid GM or a
  monetised stream from *using* Inkwyrd, which was never asked for. Worth
  revisiting if a standard form licence is ever preferred over the
  hand-written one; the gap is the commercial-use grant.
- **MIT** gives away the most while *still* leaving the project under the
  JUCE commercial tier, and would mislead forkers, who would each need
  their own JUCE licence that an MIT grant cannot give them.

### What being proprietary costs, concretely

Two live obligations, neither of them optional:

1. **The JUCE Starter cap: $20,000/yr, donations included.** See the
   JUCE section of `docs/THIRD_PARTY_LICENSES.md` for the EULA's own
   wording. This is the only recurring condition in the project.
2. ~~The VST3 SDK bundled in JUCE 8.0.6 needs a signed Steinberg
   agreement~~ - **resolved in 0.1.1-beta** by bumping JUCE to 8.0.15,
   whose bundled VST3 SDK is MIT. See the VST3 section of
   `docs/THIRD_PARTY_LICENSES.md`, and do not downgrade JUCE below
   8.0.15 without reading it.

A third thing is worth writing down because it is counter-intuitive:
**a licence cannot stop forking on a public GitHub repo.** GitHub's Terms
of Service D.5 - "By setting your repositories to be viewed publicly, you
agree to allow others to view and 'fork' your repositories" - grant that
independently of `LICENSE`. The licence stops redistribution *outside*
GitHub, modified builds, and anyone shipping their own version; it does
not stop the fork button. Only a private repository does, and that would
cost the public issue tracker the beta depends on. Left public as a
deliberate trade, not an oversight.

### Contributions

`LICENSE` carries an inbound grant: a contributor keeps their copyright
and gives a perpetual licence to ship the contribution as part of
Inkwyrd under any licence. Without that, an all-rights-reserved project
that accepts a single PR can never relicense again without tracking down
whoever wrote it. Troy holds copyright in everything else, so the project
can still be opened up, dual-licensed or sold later.

### Where it is stated

`LICENSE`, a Licence section in `README.md`, `LICENSE.txt` in both the
installer and the portable ZIP, and - since the app is proprietary now -
an Inno `LicenseFile` page that asks the user to agree during setup.

## The JUCE 8.0.6 -> 8.0.15 bump (0.1.1-beta)

Done to get the MIT-licensed VST3 SDK (see
`docs/THIRD_PARTY_LICENSES.md`), which removed the only legal loose end
left before a public beta. Two things broke, both small:

- **`project()` needs `LANGUAGES C CXX`.** 8.0.15 refuses to configure
  otherwise: "A C compiler is required to build targets that depend on
  JUCE". Nothing here is written in C; rnnoise is, and it worked before
  because it enables its own.
- **`AudioFormat::createWriterFor` changed shape.** The
  `AudioFormatWriterOptions` overload is now the pure virtual, and the
  old six-argument one is a non-virtual deprecated helper. `Mp3AudioFormat`
  and `MediaFoundationAudioFormat` overrode only the old signature, so
  after the bump they overrode nothing and stayed abstract. Both are
  decode-only and return nullptr either way; they now override the new
  one.

Nothing else moved. All 501 checks passed unchanged, the app launched
clean, and the off-screen UI render (`INKWYRD_SKINRENDER`) was compared
by eye - title bar, look-and-feel, sliders, lists and panels all drawing
as before. That render is the useful check here: a UI framework bump can
break drawing without failing a single headless test.

**A trap for next time:** deleting `build/.../InkwyrdAudioApp_rc_lib.dir`
to force the version resource to regenerate also took out
`juce_binarydata_*`, which broke `InkwyrdSkinData` with a BinaryData
custom-build failure. Re-running the CMake configure regenerates it. The
version resource does need a nudge when only `project(VERSION)` changes,
but delete the rc_lib directory ALONE.

### Version numbering came along with it

`MyAppBaseVersion` in the `.iss` used to be a second hardcoded literal
and had sat at `0.1.0` for thirty-odd releases while the real version
moved on. It is now derived from `MyAppVersion`, so there is still one
number to bump.

`project(VERSION)` in CMakeLists.txt is what JUCE stamps into the exe's
version resource, and it has to be a literal because `project()` runs
before the `.iss` can be read. A configure-time check now fails the build
if it drifts from the `.iss` - verified by setting it to 0.9.9 and
confirming the configure refuses. Before this, Windows' "Installed apps"
list and the exe's Properties tab both reported 0.1.0 regardless of what
had shipped.

## The doubled-credentials bug (0.1.2-beta)

Reported as "the bot shows up on the server as offline, and it doesn't
connect to the voice channel I've given it the Channel ID for". The
channel ID had nothing to do with it.

The log said it outright, which is what the 0.1.1-beta logging work was
for:

```
[Gateway] closed: Authentication failed.
[DiscordConnector] Timed out waiting for Discord gateway - check the bot token.
```

Discord closed the gateway with 4004. The bot showed offline because it
never authenticated, and never reached the point of joining voice.

### What was actually stored

Diagnosed from the settings file WITHOUT ever displaying the token, by
reporting only its shape: 144 characters, five dot-separated parts of
lengths 26, 6, 64, 6, 38. A bot token has three parts. 64 is 38 + 26 -
the tail of one token butted against the head of the next, with no dot
between them - so this was one token written twice, and 144 is exactly
2 x 72. Confirmed by comparing the two halves for equality, again
without printing either.

The server ID and channel ID were doubled too: 36 digits each instead of
18.

**The technique is worth keeping.** A credential can be diagnosed from
length, segment count, character class and self-comparison. None of that
requires seeing it, and none of it can leak into a transcript.

### Why it happened, which is not user error

1. Settings loads the saved values into its fields when it opens.
2. JUCE's TextEditor puts the caret where you click. It does not select
   what is already there.
3. So pasting into a field that already held the value INSERTED a second
   copy beside the first rather than replacing it.
4. The token field is password-masked, so there was nothing to see. The
   IDs were visible but 36 digits of snowflake reads much like 18.

Anyone going through setup a second time would hit this, and it would be
invisible every time.

### The three fixes

- **`setSelectAllWhenFocused(true)`** on the bot token, server ID,
  channel ID and client secret fields. A paste now replaces. This alone
  closes the hole.
- **`DiscordCredentials.h`** - pure checks that refuse to save a value
  that cannot be right, run when Save & Apply is pressed. The doubled
  case gets its own wording ("looks like it was pasted twice"), because
  that is something somebody can act on where "invalid token" is not.
  Pasting the Application ID instead of the token is named for what it
  is, since they sit on adjacent pages of the Developer Portal. Empty is
  always allowed: Discord is optional.
- **`GatewayCloseCodes.h`** - Discord's own close code, surfaced. The app
  said "Timed out waiting for Discord gateway", which reads like a
  network fault and sends people to check their connection and their
  channel ID. It now says the token was rejected, because that is what
  4004 means. `waitForReady` also stops as soon as the connection closes
  rather than waiting out the full ten seconds, since a rejected token is
  answered almost immediately.

26 new checks, each confirmed to fail with the fix disabled (11 of them
on a sabotage run; the rest are the accept-good-input cases, which
correctly still pass when validation is a no-op).

### Worth remembering

A masked field hides corruption as well as it hides the secret. Any
field that is both pasted into and masked wants either validation or
select-on-focus, and ideally both. The same reasoning applies to the
client secret, which is why it got the same treatment despite not being
implicated in the report.

## Settings window: three fixes after 0.1.2-beta

All three reported together, from a screen recording. Two were caused by
the 0.1.2-beta fix for the doubled-credentials bug, which is worth being
plain about: the first attempt at that fix did not work and introduced a
cosmetic bug of its own.

### setSelectAllWhenFocused was not enough

0.1.2-beta's answer to pasting a credential twice was
`setSelectAllWhenFocused(true)`, so a paste would replace rather than
insert. **It did not stop the doubling** - reported straight back, and
confirmed from the log that the build in use really was 0.1.2-beta and
the stored token was still 144 characters.

Reading JUCE's own `TextEditor` source rather than guessing: the click
path is actually handled correctly. `focusGained` selects all, then sets
`wasFocused = false` when the cause was a mouse click (line 1969), and
`mouseDown`'s `if (wasFocused || ! selectAllTextWhenFocused)` guard then
skips the caret move that would collapse the selection. So a plain click
into an unfocused field does leave everything selected.

Which means the doubling arrives by some other route - pasting into a
field that already had focus, a second paste into the same field, or the
right-click menu. **The exact sequence was never reproduced**, and it
could not be: reproducing it needs synthetic mouse input into a window
while the user is on the machine, which this project does not do.

So the fix stopped trying to control the input path.

### Repair instead of refuse

`collapseDoubledValue` returns one copy of a value that is exactly itself
repeated, and the value untouched otherwise. Applied in two places:

- **On Save**, to all four Discord fields, with a dialog naming what was
  repaired.
- **At startup**, once, before anything reads the credentials. An install
  that already stored a doubled value cannot connect to Discord at all,
  and would otherwise stay broken until the user happened to open
  Settings and press Save.

This is safe in a way that is worth spelling out, because silently
halving a credential sounds alarming:

- Halving a doubled value **reconstructs exactly what was pasted**. There
  is no guessing.
- It cannot fire on a good value. Two halves of a real token being
  byte-identical does not happen, and a doubled Discord ID lands at 34 to
  40 digits, outside the 17 to 20 a real one has.

Refusing to save, which is what 0.1.2-beta did, is worse here than it
sounds: the token box is password-masked, so "clear it and paste it
again" is a blind operation the user has already got wrong once.

The validation from 0.1.2-beta stays, and runs after the repair, so
everything else it catches is still caught.

### The leftover selection highlight

`setSelectAllWhenFocused` had a visible cost: JUCE keeps PAINTING the
selection after an editor loses focus, so clicking from one box to
another left the first one showing a highlighted block. Two boxes looked
active at once.

Fixed with `textEditorFocusLost`, which collapses the highlight to an
empty range at the current caret position. SetupComponent was already a
`TextEditor::Listener` for all four fields, so this was one override.

Worth knowing in general: a field that is both masked and pasted into
hides its own corruption. Validation, repair, or both.

### Settings floating over every other program

`setAlwaysOnTop(true)` is an operating-system topmost flag. The intent
was "above Inkwyrd's other five windows, so it isn't lost behind them",
which is reasonable; the effect was that Settings sat over the user's
browser, game and Discord client until they closed it.

`MainWindow::setFloatAboveApp` now polls `Process::isForegroundProcess()`
at 4 Hz while Settings is open and clears the topmost flag whenever
Inkwyrd is not in front.

Polled rather than driven by `activeWindowStatusChanged`, deliberately:
that fires on whichever top-level window was active, so if the Player
window had focus at the moment the user alt-tabbed away, Settings is
never told and stays pinned over the desktop. The JUCE source confirms
the limitation - `WM_ACTIVATEAPP` only calls
`TopLevelWindowManager::checkCurrentlyFocusedTopLevelWindow()`, and does
not clear the focused component, so a `FocusChangeListener` would not
fire either.

A `juce::TimedCallback` member rather than inheriting `juce::Timer`:
`DetachableWindow` already inherits it privately for its debounced bounds
saving, so a second Timer base is both ambiguous and a hijack of that
one. The compiler says so (C2385), which is how this was found.

The toggle only calls `setAlwaysOnTop` when the state actually changes -
re-applying a native topmost flag four times a second is how you get a
window that flickers.

### What is NOT verified by machine

Both window-level behaviours need a real window and a real second
application. The repair is covered by checks; the select-all behaviour,
the highlight clearing and the topmost toggling are not, and were handed
over for a hands-on look.

## Why a voice join fails silently (0.1.4-beta)

Reported after 0.1.3-beta fixed the doubled token: the bot now
authenticated, appeared in the server, sent its join request - and
nothing happened.

The log told the story as far as it went:

```
[Gateway] READY, bot user id 1555882099683237928
[Gateway] READY lists guild: 699335159798825102 unavailable=true
[Gateway] dispatch: GUILD_CREATE
[Gateway] sending: {"op": 4, "d": {"guild_id": "...", "channel_id": "...", ...}}
[DiscordConnector] Timed out waiting for voice server info - check the server/channel IDs.
```

**Discord does not report a voice join it will not honour.** No error, no
close code: VOICE_STATE_UPDATE and VOICE_SERVER_UPDATE simply never come
back. The causes are several and unrelated - the ID is a text channel,
the ID is a category, the ID belongs to another server, the bot's role
cannot Connect to that specific channel, the channel is full - and the
app said "check the server/channel IDs", which names two things and
distinguishes none of them.

### It never had to be a guess

**GUILD_CREATE carries every channel in the guild**, each with its `id`,
`name` and `type`, and it arrives well before any join is attempted. The
app was logging the dispatch by name and throwing the payload away.

`GatewayClient` now keeps that list, and `DiscordConnector` consults it
when a join times out: the channel is either missing (wrong server, or
the server's own ID copied by mistake), the wrong type (text, category,
forum, Stage - each with its own wording, naming the channel so it is
obvious which one got copied), or genuinely a voice channel, in which
case what is left is permissions or capacity and it says so.

`GuildChannels.h` holds the pure part, so every branch is covered by
checks rather than by waiting for someone to misconfigure a server in
exactly that way.

### The actual cause, once the IDs were ruled out

**A private voice channel.** The ID was right, the type was right, and
the bot still could not get in: a private channel admits only the roles
and people named in its own permissions, and a bot invited five minutes
ago is not among them. The `Connect` permission on the invite URL is
server-wide and does not override a channel's own settings.

Nothing in Discord's UI makes this visible from the bot's side, and
Discord reports nothing, so from the user's chair the app connects, the
bot appears in the member list, and it simply never joins.

`describeSilentVoiceJoinFailure` now leads with it rather than listing
"permissions" generically, the README's Discord setup carries a note at
the step where the channel ID is copied, and Troubleshooting has an
entry. This is the one worth keeping in mind for anyone else setting the
app up: a server that has existed for years is far likelier to have a
private voice channel than a freshly made one.

### Worth remembering

When a remote service answers a bad request with silence, look for data
it already volunteered. Discord had described the channel in full,
seconds earlier, and the app had thrown it away and then complained it
could not tell what was wrong.

The limit of that, also worth remembering: the channel list explained
every cause EXCEPT the one it turned out to be. Permission overwrites are
in the GUILD_CREATE payload too, so a future version could resolve them
and answer outright instead of ranking possibilities.

## The voice connection was never supervised (0.1.5-beta)

Reported as "the bot is in the channel, I can't hear any sound, and
Monitor proves audio is playing". The log had the whole story:

```
[VoiceGateway] sending dave_mls_key_package (393 bytes)
[DiscordConnector] DAVE not ready yet - staying in the channel and waiting.
[VoiceGateway] closed: code=4022 reason=Disconnected: Call terminated. remote=true
[Gateway] VOICE_SERVER_UPDATE endpoint=c-ams22-...
[Gateway] VOICE_SERVER_UPDATE endpoint=c-ams08-...
[Gateway] VOICE_SERVER_UPDATE endpoint=c-ams15-...
```

No second `Hello received` after that close. **Discord ended the call,
offered four fresh voice servers in a row, and nothing was listening for
any of them.** The app stayed parked in its wait-for-DAVE loop on a dead
socket with the music playing to nobody, and Monitor kept working because
that is the local output path and never touches Discord.

### Why the call ended

Inkwyrd joined an EMPTY channel. DAVE is an MLS group key exchange, so
Discord does not complete it until somebody else is there - the app
already knew that and deliberately waits rather than hanging up, which is
right. What it did not know is that **Discord terminates a call whose
channel stays empty** (close 4022), and that
`disableAutomaticReconnection()` means nothing brings it back.

Joining the voice channel before starting Inkwyrd was the only way
through, and that is exactly how the diagnosis was confirmed before any
code was written.

### What changed

The voice side is now SUPERVISED rather than set up once.
`runConnectSequence` keeps its connect thread alive in a loop:
`openVoiceSession` (rejoin, voice gateway, UDP discovery, session
description, DAVE) then sit watching `voiceGateway->isClosed()` for the
life of the connection, and rebuild when it goes.

Everything in a voice session is rebuilt, not reused, because every piece
of it is tied to the voice server Discord gave for that attempt: the
SSRC, the UDP destination and the secret key are all meaningless against
a different one.

Three details that are easy to get wrong:

- **`forgetVoiceServerInfo()` before a reconnect.** `waitForVoiceServerInfo`
  returns whatever is stored as soon as both flags are set, so without
  clearing them it returns INSTANTLY with the details of the connection
  that just died, and the rebuild is made on a stale token.
- **Leave, then rejoin, on a reconnect.** Resending the same voice state
  for a bot Discord still believes is in the channel is not reliably
  answered with fresh server details. Leaving first makes the rejoin a
  real change. This mirrors the "reset any stale voice state" step the
  initial connect has always done.
- **The FIRST attempt reuses the details the probe already fetched.** The
  channel diagnostics (0.1.4-beta) do a join and consume a
  VOICE_SERVER_UPDATE before the loop starts. Having the loop immediately
  ask again would be a second join for a bot already where it was told to
  go - no change, so possibly no answer, so a timeout on a connection
  that was fine.

The wait-for-DAVE loop now watches the socket as well as the handshake,
since waiting on DAVE forever is precisely when Discord terminates an
empty call underneath it.

Retries back off (2s per failure, capped at 30s) and never give up: the
usual reason to be here is that nobody has joined yet, which fixes itself
the moment somebody does. `onComplete` fires on the first success only,
so a reconnect does not re-trigger the app's connected-for-the-first-time
path.

### Not verified by machine

**None of this is covered by the self-test.** It is reconnection logic
against a live Discord voice call, and there is nothing pure in it to
check. It compiles, the reasoning is above, and the behaviour was
confirmed by Troy on a real call. Treat a future change here the same
way: this is one of the few parts of the app where the only real test is
a session.

## Four crashes in one stream: a use-after-free on the audio thread (0.1.6-beta)

Reported after a three and a half hour live stream on 0.1.5-beta that
crashed four times. **This was a regression introduced by 0.1.5's voice
reconnection**, and it is the most serious bug the project has had.

### The logs were useless, which was a design failure

Rotation kept exactly ONE previous run. Four crashes meant five runs, so
each restart overwrote the evidence of the crash before it. By the time
anyone looked, the only surviving log was a clean shutdown.

**The act of carrying on destroyed the evidence**, and carrying on is
what everybody does. Retention is now twenty runs, archived as
`log-<date>_<time>.txt`.

### Windows had kept everything

- **Application event log**: all four, at 19:31, 21:50, 22:40 and 23:58,
  every one identical. Faulting module `ntdll.dll`, exception
  `0xC0000374`, fault offset `0x118095`, app version 0.1.5.0.
- **`%LOCALAPPDATA%\CrashDumps`**: all four minidumps, 37-44 MB, PIDs
  matching the event log.

`0xC0000374` is STATUS_HEAP_CORRUPTION. The ntdll address is not the bug;
it is the heap manager noticing damage done earlier by someone else.

**Check these two places first for any future crash report.** They
survive restarts, they survive log rotation, and they cost nothing to
read.

### The bug

`DiscordAudioSender` holds a `VoiceGatewayClient&` captured at
construction, and calls `encryptOpusFrame` through it from the audio
thread every 20 ms.

0.1.5's `openVoiceSession` destroys and recreates that object on every
reconnect:

```cpp
voiceGateway->disconnect();
voiceGateway.reset();          // the sender's reference now dangles
```

Nothing detached the audio path. `setDiscordSender(nullptr)` appeared
only in `shutdown()`, and `DiscordConnector` had no idea the sender
existed, so it could not have told it to stop. The audio thread kept
calling into freed memory until the heap noticed.

Before 0.1.5 this could not happen: the voice gateway was built once and
lived for the session. Reconnection is what made mid-session destruction
possible.

A second bug sat behind it: `onComplete` fires on first success only, so
the sender was never rebuilt. Even without the crash, audio went nowhere
after any reconnect.

### Why the crash handler caught nothing

Heap corruption fails through `__fastfail`, which **bypasses
`SetUnhandledExceptionFilter` entirely**. The handler added in
0.1.1-beta is structurally incapable of logging this class of failure.
Do not expect it to; WER is what records these.

### The fix, and the part that is easy to get wrong

Clearing the pointer is NOT enough. `std::atomic<DiscordAudioSender*>`
means the audio thread may already have loaded it and be inside
`pushSamples` when the main thread frees the object.

`MasterEngine::detachDiscordSender()` clears the pointer and then waits
for the audio thread to leave, using a busy flag the audio thread raises
**before** it reads the pointer:

```cpp
// audio thread
discordSenderInUse.store(true);          // raised FIRST
if (auto* s = discordSender.load())
    s->pushSamples(...);
discordSenderInUse.store(false);
```

The ordering is the whole thing. Raise the flag after the load and the
detaching thread can see "not busy" in the gap between the load and the
call, free the sender, and the race is back. No lock on the audio
thread; two atomic stores per block.

`DiscordConnector` now owns the relationship through
`onVoiceSessionReady` / `onVoiceSessionEnding`. **Both are synchronous on
the connect thread** - teardown begins the moment `onVoiceSessionEnding`
returns, so it has to have finished detaching by then. The app's handlers
take a mutex that `shutdown()` also takes, because the connector thread
can be rebuilding the sender while the message thread is quitting.

### Checks

Nine new ones, all on the log pruning, because that code DELETES the only
record of what went wrong and a slightly too-greedy pattern would destroy
exactly what it exists to preserve. Confirmed by sabotage: widening the
glob to `log*.txt` fails four of them.

**The lifetime fix itself is not covered**, and cannot easily be: it is a
race between a realtime thread and a connector thread against a live
Discord call. It is reasoned through above and compiles; proving it takes
a real session. Watch for it in the next long stream.

## Four small things from real use (0.1.7-beta)

### Delete in the Playlist window never worked

The model's `deleteKeyPressed` has been there all along. It had never
once fired.

`ListBox::keyPressed` only dispatches it when
`isRowSelected (lastRowSelected)`, and `lastRowSelected` is ListBox's own
bookkeeping, maintained by its own `selectRow`/`selectRangeOfRows`. This
list does its selection itself - the drag-select, Ctrl and Shift clicks
and `reselectFiles` added in beta.29 and beta.30 - so that member is
stale or -1 most of the time, the condition fails, and the key falls
through as unhandled.

Handled in the component's `keyPressed` instead, on
`getNumSelectedRows() > 0`, which is the question actually worth asking.

**The lesson worth keeping:** implementing a JUCE model callback is not
the same as it being called. The README's shortcuts table had promised
this since beta.29, and the code looked right the whole time.

The Library list's Delete does work, because that list uses ListBox's own
selection and keeps `lastRowSelected` honest.

### Track lengths in the Folders view

The Table view and the Playlist window both showed them; the folder tree
did not. Drawn right-aligned, and only once the tag scan has reached that
track, so the title is laid out around whatever width is left rather than
assuming the column is always there.

### Rename dialogs ignored the keyboard until clicked

Every single-field AlertWindow in the app selected its text and then sat
there, because **JUCE does not focus the editor for you**. Renaming
anything meant clicking into a box that already looked ready.

`inkwyrd::focusSingleTextField` now does the three things such a dialog
always wants: focus, select-all, and Enter as OK. Applied to all three
(playlist rename, soundboard button rename, skin export) rather than
only the one reported.

The focus grab is deferred through `callAsync` because the window needs
its peer before it can take focus, and guarded by a `SafePointer`
because a modal dialog can be dismissed before the deferred call runs.

### One taskbar button instead of six

Clicking the taskbar icon opened the thumbnail flyout and waited for a
choice, rather than restoring the app. Windows does that when an app has
several taskbar buttons grouped, and JUCE puts **every** top-level window
on the taskbar - so all six were there.

The satellites were already Win32 OWNED windows of the Player, so they
travel with it in z-order and minimise and restore with it; the taskbar
button was the only thing making them look independent.

Cost: a satellite cannot be alt-tabbed to individually any more. For a
satellite of a single app that is not much of a loss.

#### Do NOT do it through JUCE's style flags (0.1.7 regression, fixed 0.1.9)

The first version overrode
`DetachableWindow::getDesktopWindowStyleFlags()` to strip
`windowAppearsOnTaskbar` from everything except the Player. It works: one
line in `juce_Windowing_windows.cpp` turns that flag into
`WS_EX_APPWINDOW` or `WS_EX_TOOLWINDOW`, and the buttons go away.

It also **broke window dragging**, and shipped that way in 0.1.7.
Satellites stopped following the Player, and windows stopped snapping
flush, landing a few pixels out instead. Both symptoms, one change:
confirmed by a real A/B, two builds identical except for that override,
where the reverted one dragged and snapped correctly.

The mechanism inside JUCE/Windows was never pinned down. Two theories
were tested and both are **ruled out**, so nobody re-runs them:

- **Not a geometry divergence.** The leading theory was that the two
  extended styles have different frame insets, so flush-looking windows
  fail the dock test (which compares JUCE bounds). A probe created real
  windows with JUCE's exact style, both extended styles, and JUCE's own
  `DwmExtendFrameIntoClientArea` margins: window rect, DWM visible
  bounds and client origin came back byte-identical for both
  (`window->visible L+7 T+0 R-7 B-7`, `window->client L+8 T+31`).
  `AdjustWindowRectEx` agrees, and `SM_CYSMCAPTION == SM_CYCAPTION` on
  Windows 11, so there is no small-caption difference either.
- **Not peer-recreation timing.** `Component::addToDesktop()` does
  destroy and recreate the HWND whenever the style flags differ from the
  peer's, which would leave the drag hook subclassed onto a dead window.
  But each window calls `setVisible(true)` from its own subclass
  constructor, so `isMasterWindow()` is already live when the peer is
  first created and the flags never mismatch.

The fix does not depend on knowing why: it leaves JUCE's style flags
alone entirely and uses what Winamp's own multi-window layout relied on.
**An owned window gets no taskbar button unless `WS_EX_APPWINDOW` asks
for one.** `suppressTaskbarButton()` in `DetachableWindow.cpp` clears
that one bit from `applyOwnershipIfNeeded()`, which is also where
ownership is established and re-checked. No `WS_EX_TOOLWINDOW` anywhere.

Two steps, because neither is enough alone: clearing `WS_EX_APPWINDOW`
settles the window's own state so it stays off the taskbar across a
later hide/show or peer recreation, and `ITaskbarList::DeleteTab`
removes the button that already exists, because Windows only
reconsiders a window's taskbar presence when it is hidden and shown
again and by then the window is visible.

**A dead drag hook is silent, and that is why this cost three sessions.**
It presents as two unrelated bugs - no snapping, no group carry - because
every message the feature needs arrives through that one subclass and
nothing complains when it is attached to an HWND that no longer exists.
`installNativeHookIfNeeded()` now logs a line when it re-attaches to a
changed handle, and a louder one if `SetWindowSubclass` fails outright.
`applyThemeMetricsToAll()` re-checks it too, since `sendLookAndFeelChange()`
reaches `ResizableWindow::lookAndFeelChanged()`, which re-applies the
desktop style flags and is therefore a genuine peer-recreation path.

Verified on the real app: one taskbar button, one click restores
everything, the Player carries its docked satellites again, and windows
snap flush.

**None of these four are covered by checks.** Three are drawing or
windowing behaviour, and the fourth is a keyboard path through a modal
dialog. They need a person at the machine.

## Columns, and a regression I could not reproduce (0.1.8-beta)

### Column chooser and the new columns

A Track number column in both track tables, Album and Genre added to the
Playlist window, and right-click-the-header to hide or show columns.

Almost all of it was already there. `TrackMetadataStore` has carried
`trackNumber` since the tag work, and JUCE's
`TableHeaderComponent::setPopupMenuActive(true)` IS the column chooser.
The Playlist window's header had no menu for one reason: its
`kColumnFlags` omitted `appearsOnColumnMenu`, so no column ever offered
itself. The Library table uses JUCE's default flags and had the menu
all along, just nothing worth hiding.

Two things worth keeping in mind here:

- **Column IDs are appended to the enums, never inserted.** They are
  stored by number in the saved layout, so renumbering silently
  reinterprets somebody's saved columns.
- **Layout is passed in and reported back through callbacks**, not read
  from AppSettings inside the panels. That convention already existed,
  documented on PlaylistPanel's folder-view flag, so the headless tests
  that build these panels never touch the real settings file. Worth
  following rather than breaking.

The restore happens BEFORE the listener is attached, or replaying a
saved layout immediately saves it straight back.

### The satellites stopped following the main window

Reported right after 0.1.7, which makes
`getDesktopWindowStyleFlags` the obvious suspect: taking
`windowAppearsOnTaskbar` off the satellites makes JUCE give them
`WS_EX_TOOLWINDOW` instead of `WS_EX_APPWINDOW`, which is a real change
and not just a taskbar one.

**I could not find the cause by reading, and could not reproduce it.**
What was ruled out, against the live running app rather than by
inference:

- Ownership is correct. All six satellites report the Player as their
  Win32 owner.
- Flags are correct. The Player alone has `WS_EX_APPWINDOW`; the
  satellites have `WS_EX_TOOLWINDOW`.
- The windows really are docked: edges touching at 0px against a
  tolerance of 4, with near-total vertical overlap.
- No frame difference. `GetWindowRect` equals the DWM extended frame
  bounds on every window, so a tool window's thinner border is not
  shifting JUCE's bounds out of adjacency.
- `otherLiveWindows()` filters on visible and not-minimised, which the
  satellites pass.

So the geometry, the ownership and the window list are all fine, which
leaves the native drag hook: either `WM_ENTERSIZEMOVE` is not reaching
`beginNativeDragFromHook`, or it is and the group comes back empty.
Those need completely different fixes.

**One log line per drag start** now says which it is, giving the docked
count and the number of open windows. Added rather than guessed at,
because a guess here is a change to window handling that could break
docking for everyone.

**FIXED in 0.1.9-beta, and it was the taskbar change.** Settled by
shipping an A/B build identical except for that one override; the
reverted one dragged and snapped correctly, and its log showed the hook
firing with `carrying 1-2 docked window(s) of 2 open` on every drag.
The trade above turned out not to be necessary: the taskbar button is
suppressed a different way instead, with no `WS_EX_TOOLWINDOW` involved.
See "Do NOT do it through JUCE's style flags" under "One taskbar button
instead of six" for the fix, the two theories that were measured and
ruled out, and why a dead drag hook is silent enough to cost three
sessions.

Worth noting what the ruled-out list above got wrong, since the method
was sound and the conclusion still misled: "no frame difference" was
measured on the running app and was correct, and so was everything else
on the list. The list was complete and the bug was still none of those
things. What it was missing was a measurement of the only remaining
candidate, whether the hook was alive at all, which is exactly what the
new log line was added to answer and what the A/B ended up answering
first.

## Looping crossfaded into itself (0.1.9-beta)

Reported from real use: a looping track had the crossfade applied to the
loop point as well.

It was deliberate, and the comment said so: "hand over exactly as a
normal transition would, but to the same file - so with crossfade on the
track dissolves into itself." It sounds reasonable written down and is
wrong in the room. The loop point goes mushy, and on a track SHORTER
than the fade the two copies overlap for the whole of the second pass
and the level sags.

`advanceLooping`'s no-gap path now calls `restartCurrentTrack()` instead
of `beginCrossfadeTo(currentTrackFile)`. Cheaper too: a seek to zero on
the same deck rather than loading the file into the other deck and
swapping.

The 50 ms lead is kept and matters. The timer ticks every 30 ms, so
waiting for the transport to stop itself would open an audible gap at
exactly the loop point - the same reason `transitionLookAheadSeconds()`
does not return zero when crossfading is off.

**Not conditional on `crossfadeEnabled`.** A loop should sound the same
however that setting is left, and making it conditional would mean two
loop behaviours to reason about.

### Why it was never caught

The existing loop suite sets `setCrossfadeEnabled(false)` on the way in,
with the comment "straight cut, so the gap is the only silence". Sound
reasoning for testing the gap, and it meant the one combination the user
actually hit - loop ON, crossfade ON, gap 0 - had no coverage at all.

Four checks now cover it, and they were written BEFORE the fix and seen
to fail: the crossfade assertion failed, and so did "still playing after
the loop point", which is the level sag above showing up as silence.
The fourth is the other half of the ask, that skipping to a different
track still crossfades with looping on, so the fix cannot be "turn the
fade off during loops" in a way that breaks transitions.

**Worth remembering:** a test that disables a feature to isolate another
one leaves the combination untested. This suite had nine checks on
looping and none of them had the fade on.

## Now playing, published to Windows (0.1.10-beta)

Reported: a Streamlabs "Now Playing" overlay (the separate
`Troyificus/Twtich-Player-Overlay` repo) showed nothing while Inkwyrd
played. Nothing was wrong with either program. That overlay reads
Windows' **System Media Transport Controls**, the same data behind the
volume popup's media panel, and Inkwyrd published nothing to it at all.
An app only appears there if it explicitly owns an SMTC session; that is
why VLC needs a plugin for this and Spotify does not.

`src/app/gui/SystemMediaControls.{h,cpp}` now owns one. `PlayerComponent`
pushes into it from the 500ms poll it already runs, because
`PlaylistEngine` has no track-change callback to hook. Title and artist
come from the shared `inkwyrd::trackNameFor()` (lifted out of
`NowPlayingDisplay.cpp` into `gui/TrackName.h` so the media panel and the
app's own readout cannot disagree about what a track is called), album
and track number from `TrackMetadataStore`, artwork from the embedded tag.

**Why SMTC rather than feeding that one overlay.** Broadcasting
now-playing JSON over `ControlServer`'s existing websocket was the
alternative, and it would have needed matching work in the overlay and
only ever fed that one consumer. SMTC is what every now-playing tool on
Windows already reads, so neither side has to know the other exists, and
media-key support arrives with it.

### What was measured, so none of it gets re-guessed

A standalone Win32 spike came first, then `INKWYRD_MEDIATEST`, which
publishes with the shipping class and reads it back through
`GlobalSystemMediaTransportControlsSessionManager`: the same API the
overlay uses. That read-back is the whole point. Every interesting
failure here is one where we set something, Windows accepts it without
complaint, and a consumer still sees nothing.

* **A plain Win32 app can own a session.** It is not UWP-only:
  `ISystemMediaTransportControlsInterop::GetForWindow(hwnd)`. Consumers
  then see the exe's own name as `SourceAppUserModelId`.
* **Album art must be a stream reference.** Setting the thumbnail from a
  `file:///` Uri succeeds, logs nothing, and leaves every consumer with a
  null thumbnail: indistinguishable from "this app publishes no art".
  `CreateFromStream` (an `InMemoryRandomAccessStream`) and
  `CreateFromFile` (a `StorageFile`) both work. The first is used, so
  there is no temp file to go stale or be rewritten mid-read.
* **Building that stream needs async WinRT calls**, which cannot be waited
  on from the message thread, so artwork is prepared on a worker thread
  and attached when ready. Text needs no async and goes out immediately,
  so a title appears at once and its art a moment later. Other players do
  the same; the overlay even retries its art read for that reason.
* **The consumer's status enum is not the publisher's.**
  `MediaPlaybackStatus` (what we set) is Closed 0, Changing 1, Stopped 2,
  Paused 3, Playing 4. `GlobalSystemMediaTransportControlsSessionPlayback`
  `Status` (what a consumer reads) is Closed 0, Opened 1, Changing 2,
  Stopped 3, **Playing 4, Paused 5**. Worth knowing because the overlay
  picks the first session reporting exactly Playing, so that one value
  decides whether it shows us at all.

### The ghost session, and why this owns its own window

The obvious implementation binds the session to the Player window. That
was built first, and it leaves a **ghost session** behind. JUCE destroys
and recreates a window's HWND whenever its desktop style flags change,
which a skin change does via `applyThemeMetricsToAll()`, and the session
belonging to the dead handle does **not** go with it. Measured: two
sessions for this app at once, the stale one still reporting the track
that was playing at the moment of the skin change, still saying Playing.
Since a consumer picks the first session reporting Playing, it can pick
the ghost and then sit frozen on a track that stopped long ago.

Closing the old session on the way past does not work, because by the
time anything notices the handle changed, the window it belonged to is
already gone. So `SystemMediaControls` creates its **own** top-level
window, never shown, and keeps it as long as the session lives. That
handle cannot change underneath it, which removes the whole class of
problem instead of catching it. A never-shown window owns a fully working
session: title, artist, album, track number and artwork all verified
through the consumer API.

The accepted cost: the media panel's entry is not tied to a window the
user can see, so clicking it will not bring the Player forward.

This is the same trap, in a new place, that silently killed the window
drag hook in 0.1.7. Same shape as well: no error, no log, just a thing
that quietly stops working because a handle it was holding went away.

### Two more real bugs the read-back caught

* **Play after Stop published nothing.** A stop tears the session down
  but leaves the record of what was playing, so pressing Play again on
  the same track looked like "nothing changed" and returned early. Found
  by a check that stops and plays three times over; the fix is the
  `controls != nullptr` term in `setTrack`'s early-out.
* **Stopping used to leave an empty session.** A consumer that finds
  nothing playing falls back to any session it can find, so an empty
  entry of ours would win that fallback and show a viewer a blank panel.
  `Status::closed` now takes the session away entirely, and there is a
  check that an idle app publishes nothing at all.

### What is NOT verified by machine

* **A real media-key press.** The `ButtonPressed` handler is wired (play,
  pause, stop, next, all routed through the on-screen buttons'
  `triggerClick()` so their labels cannot drift out of step), but driving
  real keyboard input while the user is at the machine is off limits, and
  synthetic input would not prove much anyway. One keypress by hand will.
* **The app itself, running.** Verified at the level of the class, not a
  live launch: a second instance shares the one settings file (which
  holds the bot token), and Play cannot be pressed without synthetic
  input. Playing anything in the real app and looking at the overlay
  covers it in one action.
* **No Previous button.** `PlaylistEngine` has no previous-track
  operation, so `IsPreviousEnabled` is false. A button that does nothing
  is worse than one that is not offered.

### A limitation on the overlay's side, not ours

The overlay gets title, artist, album and status from Inkwyrd correctly,
confirmed by running its own `media.ps1` against the shipping code. Album
art stays empty, and that is **its** bug, not Inkwyrd's: the thumbnail is
genuinely there (a C++ consumer reads 3646 bytes of valid PNG from the
same session at the same moment), but on this machine's PowerShell
5.1.26100.9711, `OpenReadAsync()` hands back an untyped
`System.__ComObject` rather than a projected
`IRandomAccessStreamWithContentType`. Every way of reading bytes from it
then fails: `AsStreamForRead`, `media.ps1`'s own `DataReader` fallback,
`DataReader` straight onto the stream, asking for the plain
`IRandomAccessStream`, and an explicit cast. All five were tried. It
affects any source, not just Inkwyrd, so the overlay has presumably never
shown art on this machine. Fixing it means reading the thumbnail outside
PowerShell (the overlay is Electron, so Node can do it).

### INKWYRD_MEDIATEST

`INKWYRD_MEDIATEST=1` on the harness, run from the repo root, publishes
and reads back 25 checks: fields, artwork bytes and image magic, a track
change replacing the previous art, a track with no art not inheriting the
last one's cover, pause, stop, three stop/play cycles leaving exactly one
session, and an app window's HWND being recreated as a non-event. It uses
copies of `test-media/formats/song_mp3.mp3` tagged by the app's own
`TagEditor`, in `%TEMP%`, and never touches real music.

`INKWYRD_MEDIATEST=hold` publishes one track and waits 45 seconds, for
pointing something else at it: the overlay's reader, the volume popup, a
media key.

## Beta release process

Established during real beta testing, follow this for every future
release:

- **Version numbering, as of `0.1.1-beta`** - plain MAJOR.MINOR.PATCH,
  set by Troy, replacing the old `0.1.0-beta.NN` counter that left the
  real version stuck at `0.1.0` for thirty-odd releases:

  | Digit | Bumps when | Example |
  |---|---|---|
  | MAJOR | the full, finished release lands | `0.2.1-beta` -> `1.0.0` |
  | MINOR | a beta iteration - features, anything worth a new beta | `0.1.1-beta` -> `0.2.0-beta` |
  | PATCH | a hotfix on the beta that is out | `0.2.0-beta` -> `0.2.1-beta` |

  The `-beta` qualifier stays until `1.0.0`. `UpdateCheck.h`'s comparison
  copes with the changeover - `0.1.1-beta` really does read as newer than
  `0.1.0-beta.33` - and there are checks for exactly that, because
  getting it wrong means nobody on an old build is told about an update
  ever again.

  THE OLD SCHEME, for reading git history before `0.1.1-beta`: hotfixes
  bumped the last dot only - `beta.2` ->
  `beta.2.1` -> `beta.2.2`. Only a new whole number
  (`beta.2.x` -> `beta.3`) when an actual feature landed. This was a
  user preference, not a technical constraint - don't infer feature-vs-
  hotfix from the diff size, ask if it's ambiguous.
- **`installer/InkwyrdAudio.iss`'s `#define MyAppVersion`** carries the
  full version string (e.g. `"0.1.1-beta"`) and must be
  bumped to match every release tag - it feeds `AppVersion`, so Windows'
  "Installed apps" list shows which beta is actually installed rather
  than a static "0.1.0" for every one (a real gap: this used to be
  disconnected from the release tag entirely). Bump it *before*
  building the installer for a release, not after.
- **The app SHOWS that version too** (bottom right of the Settings
  screen, from beta.20.1). `src/app/CMakeLists.txt` reads `MyAppVersion`
  out of the `.iss` at configure time and passes it as
  `INKWYRD_VERSION_STRING`, so the `.iss` is where the full version string
  lives;
  the `.iss` is in `CMAKE_CONFIGURE_DEPENDS`, without which editing it
  alone would leave a stale version compiled in. JUCE's own version can't
  carry it - Windows' numeric fields hold four numbers, not "beta.20.1" -
  and "0.1.0" is identical for every beta, so it answers nothing when
  someone reports a bug.
- **TWO files carry the version, not one.** `installer/InkwyrdAudio.iss`'s
  `MyAppVersion` has the full string (`0.1.10-beta`), and
  `project(InkwyrdAudio VERSION ...)` in the root `CMakeLists.txt` has the
  numeric part (`0.1.10`). `project()` runs before the `.iss` can be read,
  so it has to be a literal. Bumping only the `.iss` is a **configure
  error**, not a silent mismatch: the check right after it compares the two
  and fails the build. That is working as intended, and it is the thing to
  remember when a release build suddenly will not configure. Hit during the
  0.1.10-beta release, which is why this bullet exists.
- **Each release is its own GitHub Release** (a new tag per version,
  e.g. `v0.2.1-beta`), not one release with its asset silently swapped
  out - keeps a stable download link per version and a real changelog
  per hotfix.
- **ONLY THE CURRENT RELEASE STAYS ON THE RELEASES PAGE.** Standing rule
  from Troy as of `0.1.4-beta`: pruning is part of publishing, not a
  question to ask each time. The sequence for every release is

  1. write the notes,
  2. **add them to `CHANGELOG.md` and push that FIRST**,
  3. publish the new release,
  4. verify it (download the published file, check its checksum, check
     the update banner fires for the version before it),
  5. **delete every older release**, leaving one on the page.

  Step 2 before step 5 is the whole safety of it: deleting a release
  destroys its notes along with its downloads, so the notes have to be
  committed and pushed before anything is removed. Check they really are
  there (`git show origin/main:CHANGELOG.md`) rather than assuming - this
  is irreversible and public.

  Download links and checksums are stripped from changelog entries, since
  those assets stop existing.

  **Git TAGS are kept.** They map a version to the commit it was built
  from, they are the only remaining record of that, and they live on
  their own tab so they do not clutter the releases page.
  The git TAGS were deliberately kept - they map a version to the commit
  it was built from, cost nothing on the releases page (tags live on
  their own tab), and are the only remaining record of that mapping.
  This also retires the old "Superseded by vX" pointer convention: with
  one release on the page there is nothing to supersede.
- **Always verify the installer for real before publishing**: silent
  install to a scratch directory (`/VERYSILENT /SUPPRESSMSGBOXES
  /DIR=...`), confirm the file layout and the exe's file size actually
  changed vs. the previous build (catches "forgot to rebuild before
  compiling the installer"), launch it and confirm the main window
  actually appears (poll for the window, don't just fire-and-wait a
  fixed sleep - VST scanning alone can take 15-25s), then uninstall via
  the bundled `unins000.exe`. See the git history around the beta.2 and
  beta.2.1 releases for the exact commands used.
- The `OutputBaseFilename`'s `-v2-` workaround (see the `.iss` comment
  near it) is unrelated to the beta version number - don't confuse the
  two. It's purely about a still-unresolved locked-file conflict with
  two old zombie processes.
- **The uninstall registry key is NOT visible from a Claude Code session
  on this machine, and reading it will lie to you.** Confirmed directly
  during the beta.5 release: `HKCU:\...\Uninstall\{CA652386-...}_is1`
  reads as absent, while
  `%LOCALAPPDATA%\Programs\Inkwyrd Audio\` contains a complete
  install including `unins000.exe`. The app is installed; the registry
  view isn't the real one. Since the AppId is fixed, running the
  documented silent-install-then-uninstall verification would therefore
  **deregister the user's actual installed copy**, leaving orphaned
  files and no entry in "Installed apps".

  So: **don't run that cycle from a Claude Code session here.** The
  failure mode it exists to catch - "forgot to rebuild before compiling
  the installer" - can be covered safely instead by checking that the
  freshly built `Inkwyrd Audio.exe`'s SIZE actually differs from the
  currently installed one, and that the installer's mtime is later than
  the build's. Both are a couple of `Get-Item` calls. Do that, record
  the installer's SHA-256, and say plainly in the handover that the full
  install/uninstall cycle was skipped and why.
- **Publish as a normal release, NOT a pre-release.** Every release
  before 0.1.1-beta was marked pre-release, which has a visible cost now
  that old releases are pruned: GitHub's repo sidebar shows a release
  card only for a non-prerelease release, so with nothing but
  pre-releases it fell back to a bare "47 tags / Create a new release"
  and never showed the download at all. `/releases/latest` returned 404
  for the same reason. The `-beta` in the version name is what says it is
  a beta; the flag was only hiding it. Fixed with
  `gh release edit <tag> --prerelease=false --latest`.
- **Every release ships ONE asset as of 0.1.1-beta**:
  `InkwyrdAudio-Portable-<version>.zip`, built by
  `installer/make-portable-zip.ps1` (it reads the version from the
  `.iss`, so that is still the one place to bump). Its SHA-256 goes in
  the release notes - the README tells users it is there. Build it AFTER
  any README edit: the README is packaged inside as `README.txt`.

  **The installer is no longer published.** Troy's call at 0.1.1-beta,
  with no code signing planned while the app is free. `iscc` still works
  and `installer/InkwyrdAudio.iss` is deliberately KEPT in the repo - the
  capability is paused, not deleted, and bringing it back is one `iscc`
  run plus an upload. Reasons it went: an unsigned program that unpacks
  other programs is the shape ML malware models dislike most, and it
  consistently scored worse than the program inside it (4/71 then 3/71,
  against 0-1/70 for the exe); and one download is one less thing to
  explain to a new user.

  If it ever comes back, note that anyone who installed via the old
  installer still has an entry in Windows' "Installed apps" - the README
  tells them to uninstall before switching to the ZIP, because otherwise
  two copies share one `%APPDATA%` folder. The ZIP CAN be launch-tested safely from here (unzip to
  scratch, run with `INKWYRD_NO_DISCORD=1` +
  `INKWYRD_ALLOW_MULTIPLE_INSTANCES=1`, back up and restore the settings
  file), unlike the install cycle above.

### Why the ZIP exists: antivirus flagged the installer, not the program

**Read the "Update after release" note at the end of this section before
repeating any of this to a user.** The short version, and what the README
now says out loud as of 0.1.1-beta: Microsoft REJECTED the false-positive
submission ("meets our criteria for malware, detection remains"), so the
detection is unresolved rather than cleared. Do not describe it anywhere
as a confirmed false positive - it is not, and telling a user that could
talk them into overriding a block on the author's say-so. The README
states the rejection explicitly, gives the VirusTotal numbers, and tells
people NOT to override Defender.

beta.17's installer was blocked on a user's machine by Defender
(`Trojan:Win32/Sabsik.EN.D!ml`), and Microsoft's analyst response to a
false-positive submission was "meets our criteria for malware, detection
remains". Worked through as a possible real infection, not dismissed -
the build PC has a history of cracked-software detections:

- VirusTotal on the installer: **4/71**, all generic ML/heuristic labels
  (Microsoft `Wacatac.B!ml`, DeepInstinct, SecureAge,
  Skyhigh `BehavesLike.Win32.Dropper`), no named family, every major
  signature engine clean. Tags `peexe` + `overlay` - the overlay is
  Inno Setup's appended compressed payload.
- VirusTotal on the bare `Inkwyrd Audio.exe`: **0/70**, Microsoft
  included.
- Defender Offline scan of the build PC: clean. `libdave.dll` is
  byte-identical to Discord's hash-pinned release; the exe's sections
  and imports are what the source explains.

Conclusion: the unsigned installer's shape (unknown publisher, packed
overlay, unpacks executables) is what trips ML "dropper" models. Mitigations
shipped in beta.18: the portable ZIP; real publisher fields on both
binaries (CMake `COMPANY_*`, `.iss` `VersionInfo*` - the exe previously
said "yourcompany", JUCE's placeholder); an icon on both, rendered from
`drawLogo()` by `INKWYRD_ICONRENDER` and packed by
`installer/make-icon.ps1`. The actual fix is code signing, not yet done.
Still not done either: a clean-machine build (GitHub Actions), which
would remove the build-PC question for good.

**Update after release - the ZIP is NOT a way round Defender.** The
beta.18 exe as shipped (SHA-256 `588E8B61...`) came back **1/64,
Microsoft only, `Wacatac.B!ml`**, where the earlier build of the same
code (`F44AD0EC...`, before the publisher fields and icon) was 0/70.
So Microsoft's ML verdict flips between builds of identical source,
and on a machine running Defender both downloads are likely blocked
until Microsoft clears the hashes. The installer was 3/71 (SecureAge
dropped off after the publisher fields went in). Both files were
submitted together as one ZIP encrypted with the password `infected`,
per the submission portal's own instruction. Do NOT respond by
rebuilding until the model scores a build clean - that's evading a
detector, and the next release starts over. The routes are Microsoft
clearing it and code signing. README and the beta.18 release notes
were corrected to stop saying the program scanned clean.

## Dev environment

- **VCPKG_ROOT** is set as a user env var, pointing at `C:\vcpkg`
  (bootstrapped globally, not per-project - reusable for MixCoach too).
- Configure/build:
  ```
  cmake --preset windows-vs2022
  cmake --build --preset windows-vs2022
  ```
  First configure is slow (vcpkg builds opus/libsodium from source,
  JUCE and libdave are fetched). Subsequent ones are fast.
- Running the spike needs `DISCORD_BOT_TOKEN` / `DISCORD_GUILD_ID` /
  `DISCORD_CHANNEL_ID` env vars (`setx`, then a **new** terminal).
  Never paste a bot token into chat with Claude - set it locally.

## Toolchain gotchas hit on this machine (real, not hypothetical)

- **A genuine MSVC toolset skew**, not a code bug: this machine's
  installed compiler emits calls to a vectorized STL helper
  (`__std_find_first_not_of_trivial_pos_1`) that its own runtime libs
  don't export, breaking the link for any code touching
  `std::string::find_first_not_of` (hit via ixwebsocket's URL parsing).
  Confirmed by grepping every CRT lib on the machine for the symbol -
  genuinely absent everywhere. Worked around via
  `_USE_STD_VECTOR_ALGORITHMS=0`, applied globally (top-level
  `CMakeLists.txt` for our own code, `vcpkg-overlay-triplets/x64-windows.cmake`
  for vcpkg-built dependencies) since any TU could hit the same missing
  symbol. If a VS/toolset update ever fixes this upstream, the
  workaround is harmless to leave in place - don't spend time removing
  it speculatively.
- **A CRT-linkage red herring already tried and reverted**: switching
  vcpkg to the `x64-windows-static` triplet was tried first (wrong
  guess at the cause above) and produced a much worse cascade of
  `LNK2038 RuntimeLibrary mismatch` errors, because JUCE's console app
  actually defaults to the **dynamic** CRT, not static as commonly
  assumed. Confirmed directly from the linker's own `MDd_DynamicDebug`
  vs `MTd_StaticDebug` error text. Stay on the plain `x64-windows`
  triplet.
- **mbedtls needs `bcrypt.lib` explicitly** on Windows (its entropy
  source calls `BCryptGenRandom`) - vcpkg's exported config doesn't
  always propagate this transitively, so it's linked explicitly in
  `src/discord-spike/CMakeLists.txt`.
- **`juce::Logger::writeToLog` is invisible in a plain console window**
  on Windows (falls back to `OutputDebugString` with no logger
  installed). Any new console-app target needs its own `logLine()`
  (see `Log.h`) writing to `std::cout` instead.
- **Log from a lock.** Websocket/network callbacks land on library
  threads; unsynchronized console writes from multiple threads
  interleave mid-line in practice, not just in theory - `Log.h`'s
  `logLine()` already guards this with a mutex.
- **`juce::Timer` callbacks never fire without an active message loop
  being pumped**, and a bare console app doesn't run one. `startTimer()`
  itself succeeds and `isTimerRunning()` reports true regardless - the
  registration isn't the problem, dispatch is. `PlaylistEngine`'s
  crossfade timing depends on this; hit in `audio-engine-test` as
  "tracks just never advance," confirmed by finding `timerCallback()`
  itself was never once invoked across 36 seconds even though the timer
  was "running." The fix in `Main.cpp` there
  (`juce::ScopedJuceInitialiser_GUI` + running `runDispatchLoop()` on
  the main thread, stdin reading moved to a background thread,
  playlist/soundboard calls marshalled back via `callAsync`) is the
  pattern to reuse for any future console-app testing of Timer-driven
  engine code. The eventual real GUI app won't need this workaround -
  it'll have a genuine message loop already.

## Discord voice + DAVE

Full details, including the two real bugs that cost the most debugging
time (silently connecting to the wrong port, and a DAVE transition-ID
edge case that deadlocks the handshake), are in
`docs/dave-protocol-notes.md`. Read it before touching
`GatewayClient`/`VoiceGatewayClient`/`DaveSession`/`VoiceUdpSocket` -
several of these are non-obvious from Discord's own docs and easy to
silently reintroduce.

The one-line summary: Discord requires DAVE (end-to-end voice
encryption) for every voice connection as of March 2026 - not optional,
applies to bots. It's implemented via Discord's own `discord/libdave`
(MIT), fetched as a prebuilt Windows binary since upstream's build is
Make-based with no CMake/MSVC path.

### Reading the app's real log/settings from a Claude Code session (MSIX redirection)

**Claude Code's Bash/PowerShell tools run inside the Claude desktop
app's MSIX package (`Claude_pzs8sxrjxfjjc`), so their `%APPDATA%` access
is redirected into
`%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Roaming\...`.**
An app the *user* launched normally (parent process `explorer.exe`)
writes to the **real** `%APPDATA%`, so the two diverge and a session can
sit there reading a stale sandbox copy of `log.txt`/`Inkwyrd Audio.settings`
while insisting the user's run "wrote nothing".

This cost real time once already: a beta report was nearly misdiagnosed
as "logging is broken" when the real log was 1406 bytes of perfectly
good diagnostics and the sandbox copy was a stale 63-byte leftover from
an earlier in-session smoke test. The attachment the user pasted was
*also* resolved through the sandbox, so it showed the stale copy too -
matching contents are NOT confirmation you're looking at the right file.

To read the real files, spawn a process without package identity via
WMI (the WMI service host is unpackaged, so the child isn't redirected)
and copy them somewhere unredirected, e.g. the repo drive:

```powershell
Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
  CommandLine = 'cmd.exe /c copy /Y "C:\Users\<user>\AppData\Roaming\Inkwyrd Audio\log.txt" "G:\Inkwyrd-Audio\_real_log.txt"' }
```

Check `Get-CimInstance Win32_Process` → `ParentProcessId` to tell which
context a running instance is in. And **delete any copied
`Inkwyrd Audio.settings` immediately** - it stores the Discord bot token
in plaintext by design, so a copy inside the repo is a live credential
sitting in the working tree.

**THE REDIRECTION DOES NOT PROTECT THE USER'S FILES. Do not treat it as a
sandbox.** Learned the hard way in the sprite-skin session (2026-09-23):
a probe file CREATED in `%APPDATA%` from a session did land in the
package copy, which made launch-testing look safe - but
`%APPDATA%\Inkwyrd Audio\` already existed for real, and **every write
into it went to the REAL folder**: the session's own edit of
`Inkwyrd Audio.settings`, the test app's saves, its `log.txt`, a new
skins folder. The package copy of `Inkwyrd Audio` never existed at all.
The user's real `skinName` was overwritten (its old value is unknown - no
backup had been taken) and their previous `log.txt` was lost. The
hash-before/after check in the launch script is what caught it.

So the standing rule above is the ONLY protection: **back up the real
`%APPDATA%\Inkwyrd Audio\` folder (via WMI, to see the real one) before
any launch or any edit of its files, and restore it afterwards.** A test
launch also reads the user's real settings: use `INKWYRD_NO_DISCORD=1`,
and expect it to play audio if their Monitor setting is on.

## Testing discipline

The Discord voice spike was debugged entirely through real, live runs
against actual Discord servers - there was no way to unit-test the
protocol handshake, and several failures (the port-stripping bug
specifically) looked completely healthy at every layer except the
final result. When something in this project claims to work, it should
mean "verified against the real thing" (a real Discord connection, a
real audio device, a real Stream Deck once that's built) - not "the
code compiles and the logic looks right." Byte-level protocol claims
especially: this session repeatedly found that carefully-reasoned
protocol code that looked correct on paper was still wrong in a way
only a live test surfaced (see `docs/dave-protocol-notes.md`'s "port"
section for the clearest example).

When official documentation is ambiguous or the model's own training
data might be stale (protocol changed after knowledge cutoff, library
API evolved), check a real, actively-maintained reference
implementation rather than guessing from memory - `@discordjs/voice`'s
actual source is what broke the 4006 deadlock in this project's
history, after extensive guessing from spec text alone hadn't.
