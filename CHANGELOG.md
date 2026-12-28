# Changelog

All notable changes to this project are recorded here, grouped as
Added, Changed, Fixed, Removed and Security. The project uses
[Semantic Versioning](https://semver.org/). Before 1.0.0, any release
may change the API, the ABI and every file format.

## [0.12.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.11.0...v0.12.0) (2026-12-28)

0.12.0 changes what `maudCreateStream` does with a device that does not take the stream now, because another program holds it or the audio service does not answer: it makes the stream, and the library waits for the device. A program that acts on `maud_errorPlatform` there has to change, one that plays shared when exclusive use fails above all: it would now wait in silence. The library's own tries at a device also no longer hold up the thread that drains the notifications, on most platforms.

No real Windows device held by another program has been tried: Wine, where the tests run, gives no exclusive use. How long a device takes to refuse a stream is not measured on Windows, macOS or Android. The device checklist has not been run for this release; the steps still open are on [#161](https://github.com/Rawframe-Project/maul-audio/issues/161).

Rebuild against it: a def made with 0.11.0's headers carries 0.11.0's version, which the library refuses.

### Changed

- **Breaking:** `maudCreateStream` no longer returns `maud_errorPlatform` when the platform does not open the stream on its device now. It makes the stream, suspended with `maud_suspendPlatform`, and posts `maud_notifyStreamSuspended`. Once started, the stream is tried again, after 250 ms at first and up to 4 s later on, and `maud_notifyStreamResumed` says when the device has taken it. A stream made with no device present, and one that moved to a device that refused it, already waited so. What a device can never run still fails with `maud_errorUnsupported` ([#477](https://github.com/Rawframe-Project/maul-audio/pull/477)).
  - Who has to act: a program that took the error as its sign to use another device, to play shared instead of exclusively, or to tell its user that there is no microphone. It now reads `maudStream_GetStatus` right after creating the stream and, if `suspension` is `maud_suspendPlatform` and it does not want to wait, destroys the stream and makes the other one. [The guide](https://github.com/Rawframe-Project/maul-audio/blob/v0.12.0/docs/user/devices-and-streams.md#a-device-another-program-holds) shows it.
  - On Windows, and on Android without the Java handles, a microphone the user has not allowed gives the same `maud_suspendPlatform`, so a program cannot tell it from a device in use ([#479](https://github.com/Rawframe-Project/maul-audio/issues/479)).
  - The offline backend does the same for a device it is told to refuse.
- **Breaking, a stream's timing:** a stream that has to be opened again starts to play from a later drain than the one that began it. That is a stream that moved to another device, one that was lost, and on PulseAudio one started after its connection was lost. Who hears it: a program that drains once a frame may hear such a stream start up to a frame later. One that does not go on calling `maudContext_NextNotification` leaves the stream silent ([#477](https://github.com/Rawframe-Project/maul-audio/pull/477)).
- A private backend whose `attachStream` returns `maud_errorPlatform` now has to try the stream again itself, as [its page](https://github.com/Rawframe-Project/maul-audio/blob/v0.12.0/docs/user/private-backends.md) says ([#477](https://github.com/Rawframe-Project/maul-audio/pull/477)).

### Fixed

- `maudContext_NextNotification` waited while the library tried a device again: with a PulseAudio server that did not answer, 2 s at each try. The tries now run on a thread of the library's on PulseAudio, ALSA, WASAPI, Core Audio and AAudio, and PipeWire never waited. The call can still wait on iOS, and on Windows and macOS for object streams and on macOS for duplex streams with voice processing ([#477](https://github.com/Rawframe-Project/maul-audio/pull/477)).

## [0.11.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.10.0...v0.11.0) (2026-12-27)

0.11.0 is the first release to credit the code that follows other projects and to carry their licenses, in `LICENSES/`: SpeexDSP, WebRTC, Steam Audio, Google's Spherical Harmonics and Resonance Audio, libebur128, librosa, Cephes and fdlibm. If you ship the library, any release of it, ship those texts too. It also removes an internal function that followed *Numerical Recipes*, whose code may not be redistributed, and which every earlier release contains: move to 0.11.0 ([#474](https://github.com/Rawframe-Project/maul-audio/issues/474)).

0.11.0 also changes how a volumetric source with transmission sounds where it is partly hidden: it now fades as it goes behind an edge, where it stayed at full level and then jumped. On Linux, a context on PipeWire, or on PipeWire's PulseAudio server, now catches up with a change of the default device that it missed. PipeWire can fail to tell a client of the change when another program connects at that moment, and before PipeWire 1.6.9 it could stop telling it for good.

The Linux changes are not tried on real Linux hardware. The tests drive the catching up with a missed default on a private sound server without a sound card. Nothing has driven a Bluetooth headset changing between its music and call profiles, and the case of libpipewire running out of memory was only tried by forcing the failure. The steps still open are on [#161](https://github.com/Rawframe-Project/maul-audio/issues/161).

Rebuild against it: a def made with 0.10.0's headers carries 0.10.0's version, which the library refuses.

### Fixed

- **Breaking, a change of sound:** a volumetric source with transmission jumped as it went behind an edge. What a wall lets through was found on the straight line to the source's center alone, so the hidden share of the source passed in full until the wall crossed that line. It is now found on the lines to the points hidden from the listener, up to 8 of them, and the source passes their mean. Behind a wall that lets 0.1 through, a source hidden by half drops by 5.2 dB, where it did not drop at all ([#472](https://github.com/Rawframe-Project/maul-audio/pull/472)).
  - Who hears it: a host that uses `maud_occlusionVolumetric` with `enableTransmission`. A partly hidden source is quieter where the line to its center is clear, and passes the mean of the walls where several hide it. A level tuned by ear against the old jump may need another look. The golden render `occlusion-walk` changes; the other renders and the bakes keep their bytes.
  - What it costs: up to 32 closest-hit rays a source by the default limits, where it was 4. A source of 32 points took about 33 us a step, where it took 20, in a level of about 17,000 triangles with nearly every source behind three walls or more (one thread of a Ryzen 9 9950X, taken roughly on a shared machine). One of 8 points pays more by share: 17 us, where it took 6.4. The spatializer also holds up to 256 bytes a source for the walks, where it held 8. A host for which that is too much takes occlusion by one ray, which costs what it did, fewer `occlusionSamples`, or a smaller `maxSurfaces`.
  - `surfaceCount` is the most surfaces that one of a volumetric source's walks crossed.
- On PipeWire, a context could keep following an old default device. While any client is binding the daemon's `default` metadata, about 0.3 ms each time, the daemon drops the metadata's changes for every client bound before. `pactl`, `pw-dump`, `pw-metadata` and desktop tools all bind it. Before PipeWire 1.6.9, a client that went before its binding was answered stopped the changes for good. The context now reads the defaults again once a sink, a source or a card comes or goes, or a card's route changes form: a second after the devices stop changing, or 5 s after the first change while they keep changing. A stream that follows the default moves then. A default changed with no device change around it, if missed, stays missed until the next device change. Who hears it: a host on PipeWire whose stream follows the default, which now moves to the device the system names ([#453](https://github.com/Rawframe-Project/maul-audio/pull/453)).
- A PulseAudio context on PipeWire's server had the same fault, and now asks for the defaults again in the same way, once a sink or a source comes or goes. Nothing changes on a real PulseAudio server ([#455](https://github.com/Rawframe-Project/maul-audio/pull/455)).
- So that a context never stops the changes for other clients itself, destroying one on PipeWire, or a creation that fails, waits until the daemon has answered its latest request for the defaults or the graph's settings, two seconds at most. Destroying a PulseAudio context on PipeWire's server right after it asked can wait as long. With the session manager paused or hung, a creation on PipeWire fails after about four seconds rather than two ([#453](https://github.com/Rawframe-Project/maul-audio/pull/453), [#455](https://github.com/Rawframe-Project/maul-audio/pull/455)).
- On PipeWire, a context whose request could not be sent because libpipewire ran out of memory waited for an answer that never came, and could follow an old default from then on. It now connects again, and its streams stop and resume as they do when the sound server restarts. On PipeWire 1.0.5 the process may not survive that failure, since that version keeps using memory it has freed ([#457](https://github.com/Rawframe-Project/maul-audio/pull/457)).
- Source files that follow another project's code now name it, with its copyright line, its license, and what is theirs and what is ours. The README and `docs/internals/overview.md` list them. `cmake --install` puts `LICENSE` and the nine other texts in `share/licenses/maul-audio/`. No output changes by it. Who has to act: whoever passes the library on, as source or inside a program ([#475](https://github.com/Rawframe-Project/maul-audio/pull/475)).

### Removed

- The internal exponential integral that followed *Numerical Recipes*. The noise suppressor and the echo canceller used it up to 0.7.0; since 0.8.0 only a test called it. No public function goes, and no output changes ([#475](https://github.com/Rawframe-Project/maul-audio/pull/475)).

## [0.10.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.9.0...v0.10.0) (2026-12-05)

0.10.0 lets the direct effect run at any rate from 8 kHz up, where it needed 32 kHz at least, so air absorption, occlusion and directivity work at a mixer's rate, a browser's included. From 32 kHz up it filters exactly as before. It also fixes a data race on a stream's rate when the stream follows the default to a device at another rate. Rebuild against it: a def made with 0.9.0's headers carries 0.9.0's version, which the library refuses.

### Added

- The direct effect takes rates from 8,000 Hz, where it took 32,000 Hz at least; 384,000 Hz stays the top. Each band ends at 0.45 of the rate. Below 25,142 Hz the band above 8 kHz does not fit under that limit: the middle band reaches up to it, and the high band's air absorption, transmission and directivity are ignored: they neither shape the sound nor set the overall gain. Each band the rate holds reaches its level within 0.05 dB from 8 to 32 kHz. Who hears it: a host whose mixer runs below 32 kHz, which now gets a direct effect where creating one failed ([#449](https://github.com/Rawframe-Project/maul-audio/pull/449)).

### Fixed

- On PulseAudio, PipeWire, ALSA and WASAPI, a stream following the default to a device at another rate read its rate on its own thread while the host's thread changed it, a data race that ThreadSanitizer reports. The stream's clock and xrun count now read the rate the render loaded. The samples were never affected, and the clock and the xrun count read the same rate as before ([#447](https://github.com/Rawframe-Project/maul-audio/pull/447)).

## [0.9.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.8.0...v0.9.0) (2026-12-04)

0.9.0 lets the reverb run at any rate from 8 kHz up, where it needed 44.1 kHz at least, so it can share a mixer's rate, a browser's included. From 44.1 kHz up it designs the same filters as before. Rebuild against it: a def made with 0.8.0's headers carries 0.8.0's version, which the library refuses.

### Added

- The reverb takes rates from 8,000 Hz, where it took 44,100 Hz at least; 384,000 Hz stays the top. Its lines scale with the rate, and its decay follows the octaves that fit: each octave whose centre (31.25 Hz to 16 kHz) lies below 0.4 of the rate decays at its requested time, within 8 % from 8 to 32 kHz, and frequencies above the highest of them decay about as it does. Below 25,142 Hz the band above 8 kHz does not fit under 0.45 of the rate: the middle band reaches up to that point, and the high band's `level` and `tailLevel` are ignored. Who hears it: a host whose mixer runs below 44.1 kHz, which now gets a reverb where creating one failed ([#443](https://github.com/Rawframe-Project/maul-audio/pull/443)).

## [0.8.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.7.0...v0.8.0) (2026-12-04)

0.8.0 adds a spectrum analyzer, an offline analysis of loudness, onsets, tempo and beats, and a pitch shifter that keeps duration, all in the base part. On Core Audio a device's native layout now comes from its speaker labels, and on Windows an object stream refused for spatial sound being off answers that it is unsupported. Through PipeWire's PulseAudio server, the PulseAudio backend's output clock now gives the time a frame is heard, about 30 ms later than it did. The binaural effect, the ambisonic encode, the speaker panner and the reverb run faster with the same output bits. The voice processors run faster too, and their output moves in its last bits, which nobody hears. Rebuild against it: the API and the ABI change.

### Added

- A spectrum analyzer (`maul-audio/spectrum.h`): the power of a signal in up to 64 bands the host chooses, linear and in dB, smoothed by an attack and a release, and each frequency's power unsmoothed. A sine of amplitude `a` reads `a^2 / 2` in its band. It takes frames in any count, and its readings do not depend on how the frames are cut. `maudGetSpectrumBandEdges` spaces bands linearly or logarithmically. It is real-time safe after creation ([#435](https://github.com/Rawframe-Project/maul-audio/pull/435)).
- An offline signal analysis (`maul-audio/analysis.h`). A signal analyzer takes a whole signal in any cuts and saves a `.maudanalysis` file:
  - BS.1770-4 integrated loudness and EBU Tech 3342 loudness range;
  - momentary and short-term loudness curves on 100 ms steps;
  - sample and true peaks;
  - onsets, tempo and beats.

  The same frames give the same bytes on every platform, compiler and cut. `maudLoadSignalAnalysis` checks a file whole before it allocates, and the getters read it. The format is version 1 in `docs/internals/file-formats.md` ([#436](https://github.com/Rawframe-Project/maul-audio/pull/436)).
- A pitch shifter (`maul-audio/pitch.h`), in the base part: it moves a signal's pitch by up to 24 semitones each way and keeps its duration and its stereo image, by frequency-domain peak shifting with every channel on one plan. It takes interleaved frames in any count, in place allowed, and returns them a window later (`maudPitchShifter_GetLatency`, 2,048 frames by default, from 256 to 8,192). A new shift moves from the previous call's across the call. Its processing is real-time safe. About 30 us per 10 ms of 48 kHz stereo on one desktop core; `sample_pitch` shifts a WAV file for listening ([#437](https://github.com/Rawframe-Project/maul-audio/pull/437)).
- `maudOfflineDevice_SetRefusal` scripts an offline device that refuses streams, as a held device or a refused format does. While a refusal is set, a stream created on the device fails with it, and a stream on the device is suspended with `maud_suspendPlatform` until the refusal clears or the stream moves. Hosts can now test their handling of a busy device without one ([#405](https://github.com/Rawframe-Project/maul-audio/pull/405)).

### Changed

- **Breaking:** on Core Audio, `maudDeviceInfo.nativeLayout` is the largest layout whose every speaker the device's preferred channel layout names, where it was the layout of the channel count. Who sees it: a Mac host that reads it. BlackHole 16ch reports 7.1 where it reported none; an 8-channel device with no back speakers (BlackHole 8ch) reports 5.1 where it reported 7.1; a 6.0 device reports quad where it reported 5.1. Devices whose labels name their count's layout, or no layout at all, report what they did. A change of the preferred layout is reported as `maud_notifyDeviceFormatChanged` ([#401](https://github.com/Rawframe-Project/maul-audio/pull/401)).
- **Breaking:** on Windows, `maudCreateStream` refuses an object stream on an output whose spatial sound is off (`spatialObjectCount` 0) with `maud_errorUnsupported`, where it returned `maud_errorPlatform`. A host that checked for `maud_errorPlatform` there checks for `maud_errorUnsupported` ([#404](https://github.com/Rawframe-Project/maul-audio/pull/404)).
- The voice processors' and the reflections' output moves in its last bits. Nobody hears it, but a program that stores, hashes or compares these outputs across versions sees different samples:
  - The noise suppressor's gains are worked out in float, within 0.0002 dB of the double ones. Its high-pass adds in another order, and its reported `noiseDbfs` and `speechProbability` move in their last bits too ([#419](https://github.com/Rawframe-Project/maul-audio/pull/419), [#424](https://github.com/Rawframe-Project/maul-audio/pull/424)).
  - The echo canceller's suppressor gains come from float approximations within 2 ulp, about 130 dB under the output ([#429](https://github.com/Rawframe-Project/maul-audio/pull/429)).
  - The real FFT behind the noise suppressor, the echo canceller and the rendering of reflections multiplies by exactly 1 and -i where it multiplied by rounded cosines ([#421](https://github.com/Rawframe-Project/maul-audio/pull/421)). Its tables now come from the library's own portable math in place of the C library, as do the spectrum analyzer's logarithmic band edges, so both are the same bits on every platform ([#436](https://github.com/Rawframe-Project/maul-audio/pull/436)).

  The golden renders still pass, and bakes do not change. The noise suppressor's output is promised the same bits on one platform and build, not across platforms, since its window, high-pass and floor still come from the C library.
- Faster, measured per 10 ms of 48 kHz audio on one core of a desktop CPU:
  - With the same output bits on every CPU, on CPUs with AVX2:
    - the binaural effect and the binaural decoder are 1.4 to 1.7 times as fast ([#427](https://github.com/Rawframe-Project/maul-audio/pull/427));
    - a source into the ambisonic bed is 4 times as fast and the speaker panner 2.2 times ([#426](https://github.com/Rawframe-Project/maul-audio/pull/426));
    - the reverb is 1.9 times as fast ([#428](https://github.com/Rawframe-Project/maul-audio/pull/428));
    - on CPUs that also run AVX-512F, the binaural effect is another 1.3 to 1.5 times as fast, and the binaural decoder, which runs the same filter, gains too ([#439](https://github.com/Rawframe-Project/maul-audio/pull/439)).
  - On every CPU, a binaural source whose gain holds from one call to the next scales by it in place of a ramp, with the same bits ([#439](https://github.com/Rawframe-Project/maul-audio/pull/439)).
  - The noise suppressor is about 3.5 times as fast at 48 kHz mono, and the echo canceller about 1.3 times ([#419](https://github.com/Rawframe-Project/maul-audio/pull/419), [#421](https://github.com/Rawframe-Project/maul-audio/pull/421), [#424](https://github.com/Rawframe-Project/maul-audio/pull/424), [#429](https://github.com/Rawframe-Project/maul-audio/pull/429)).

### Fixed

- `sample_devices` times its run and its reports by the host clock, and each capture line gives the frames, the interval and the rate over it. On Windows a "second" lasted about 1.24 s, so its capture line read 24% fast. A stream whose latency is negative (a WASAPI loopback) no longer prints its latency every 50 ms ([#407](https://github.com/Rawframe-Project/maul-audio/pull/407)).
- Through PipeWire's PulseAudio server (in a Flatpak sandbox, say), the PulseAudio backend's output clock placed each frame about the stream's target length before it was heard: about 30 ms at a 10 ms period, and more at longer periods. That server reads frames that far ahead of its graph and leaves them out of the latency it reports. The backend now adds the target length on that server alone, and a loopback stream takes the server's latency as it is, negative included. Who sees it: a host that lines a PulseAudio output's clock up with a capture, for an echo canceller's delay or for picture sync. A real PulseAudio server is unchanged. Through PipeWire's server, each direction's clock may still be up to one graph quantum off (5.3 ms at a 10 ms period), since the protocol does not state it ([#440](https://github.com/Rawframe-Project/maul-audio/pull/440)).

## [0.7.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.6.0...v0.7.0) (2026-11-28)

0.7.0 renames the counters and widens the enumerations to the Maul family's rules, refuses buffers that overlap where the result was wrong audio, and changes the echo canceller's output. A stream's channels on Core Audio now follow the device's speaker labels. Rebuild against it: the API and the ABI change.

### Changed

- **Breaking:** Every enumeration typedef is now `int32_t` (`maudVoiceProcessing` is `uint32_t`), which changes the layout of every struct that holds one. Counter fields are renamed: `underruns`, `overruns` and `slippedFrames` become `underrunCount`, `overrunCount` and `slippedFrameCount`; `droppedCount` becomes `notificationDropped`; the voice states' `frames` becomes `frameCount`. `maudContext_GetDevices`, `maudDevice_GetName` and `maudDevice_GetKey` no longer clear the room past what they report on success.
- **Breaking:** `maudInterleave` and `maudDeinterleave` refuse an interleaved array that shares a byte with any channel's array. `maudSpeakerPanner_Pan` and `maudEncodeAmbisonic` refuse samples that share a byte with any of their channels, and `maudSpeakerDecoder_Decode` refuses speaker frames that share a byte with any of the bed's channels. Each returns `maud_errorInvalid`, where it returned `maud_success` with wrong audio: the interleaving calls, the panner and the encoder write nothing, and the speaker decoder silences its speakers, as on any failure. Interleave, pan or decode into a separate buffer.
- **Breaking:** `maudSpeakerPanner_Pan`, `maudEncodeAmbisonic`, `maudBinaural_Process` and `maudDirectEffect_Process` keep every frame of a gain ramp between its start and end gains. A frame that rounding carried just past the end now plays the end gain. A ramp between finite gains whose difference overflows a float now gives finite samples, where it gave infinity or NaN. Other output is unchanged.
- **Breaking:** `maudReverb_Process` refuses a send delay longer than the def's `maxDelay` with `maud_errorInvalid`. It used to take delays up to about two frames past it.
- **Breaking:** `maudCreateSceneInstance` and `maudSceneInstance_Move` refuse a placement that puts the mesh's padded world box past the float range with `maud_errorInvalid`, as they already refused a transform out of range. They now take an orientation of any finite, nonzero length: one whose components were all below about 1e-23, or had one above about 1.8e19, was refused, and every orientation taken before is placed exactly as before. An instance's box is padded a little wider, so a ray its box wrongly culled now reaches the mesh; a hit that was found before is unchanged.
- **Breaking:** the echo canceller's output changes (who hears it: every call through `maudEchoCanceller`):
  - It learns an echo louder than the far-end signal within seconds, and keeps cancelling at very loud input, where it used to stop for good.
  - It passes a muted capture through unchanged and keeps its echo path through the mute, so a call that unmutes, or whose echo path turns quieter and moves, is cancelled from the start.
  - It reports `adapted` only after its estimate has taken the capture 3 dB down for 0.1 s running: a muted or headset capture leaves it false.
  - Every output moves in its last bits, since each filter step is rounded in double.
- **Breaking:** at a rate that is not a multiple of 100 Hz, the gain control moves at most `maxChangeDbPerSecond` (it was up to 1.24% faster), and the voice detector's hangover lasts the time asked for (it ended up to 1.2% early).

### Fixed

- **Core Audio:**
  - A stream's channels now reach the device channel that the device's preferred layout names for each speaker. A 7.1 stream on a device that lists sides before backs played its backs on the side speakers and its sides on the backs. Who hears it: on devices that number their labels from Left (BlackHole 16ch and likely other loopback devices), mono now lands on channel 3 (Center), and 7.1's sides on channels 10 and 11.
  - Device names are read as UTF-16, cut at a whole character and repaired.
- **WASAPI:** a stream whose callback runs late now counts the underrun it causes. `underrunCount` stayed 0 on Windows.
- **Devices on every backend:**
  - Names are reported as whole UTF-8 on ALSA, AAudio and iOS.
  - A device whose key is past the text limit, or that a backend's buffer would cut, is left out rather than listed under a cut key.
  - PipeWire and PulseAudio server names are sized by the text limit.
  - On ALSA and the web, a context whose device limit is smaller than the machine's devices keeps the devices that fit, as the other backends do, where its creation failed with `maud_errorCapacity`.
- **Destroying from an allocator hook:** a stream and a probe set are made stale before their memory goes back to the allocator, so a call on them from inside the host's `free` hook gets `maud_errorStale` rather than an answer about a dying object. Re-baking a probe set builds the new bake apart, so a hook never reads a bake being filled or freed.
- **Scene queries** at the edges of the float range:
  - Far or long rays, denormal and non-finite directions, and turned or scaled meshes near the float range now hit what they should, and both ray queries agree.
  - Triangles with no area are left out of the hierarchies.
  - Hit normals are unit length.
- **Spatializer:**
  - A source at any offset, a hit normal of any length and a listener orientation of any length are normalised.
  - Building a probe set no longer takes time quadratic in its probes when they spread along y or z; the links and bakes are unchanged.
- **Voice:** the noise suppressor's documented lag is now its real 20 ms. A host that lined its output up by the stated 10 ms was 10 ms off.
- **NULL objects:** the calls that answer a value rather than a status (`maudContext_GetMisuse`, `maudContext_GetBackend`, the scene and spatializer `GetMisuse`, `maudFindAnyHit` and `maudFindClosestHit`) take a NULL object as documented instead of reading through it.
- **Building:** `MAUD_NODISCARD` stays the attribute under GCC 14's C23.

## [0.6.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.5.0...v0.6.0) (2026-10-30)

0.6.0 makes four more calls leave zeros or silence behind when they fail, never data from an earlier call, as the Maul family's rule for outputs asks. A call refused as busy because the object's own callback made it is the exception: it writes none of its outputs, since the call it interrupted may still be filling them. No backend changes what it does, so the device checklist on real hardware, which runs before a release that changes a backend, is not run for it. The golden renders and the office bake are unchanged.

### Changed

- **Breaking:** `maudStream_Render` writes silence over `frameCount` frames of the stream's channels on any failure but a call back in, where it used to leave the frames as they were. A program that missed one status, on a stopped stream or a call of the wrong kind, played the previous block again; it now hears silence. A call back in is a `maud_errorBusy` refusal of a render made from the stream's own callback or from the context's allocator. A render refused because another thread holds the stream is silenced, even when it comes from inside another stream's callback. A NULL context or a stale stream leaves the frames as they were, since no stream gives their size. `maudStream_RenderObjects` silences the bed the same way. On any failure but a call back in, NULL and stale included, it clears each object record and the frames its `samples` points to, keeping the pointer ([#216](https://github.com/Rawframe-Project/maul-audio/pull/216)).
- **Breaking:** `maudContext_NextNotification` leaves its record as it was when it is refused as busy from one of the context's own callbacks (a stream's callback or the allocator), where it used to zero it. The interrupted code may still be reading that record. Every other failure still zeroes it ([#215](https://github.com/Rawframe-Project/maul-audio/pull/215)).
- **Breaking:** `maudContext_GetDevices` writes the null id over all of `idsOut`'s capacity before it answers, so the ids past the devices listed, and every id after a failure, are null instead of an earlier call's. `maudDevice_GetName` and `maudDevice_GetKey` write zeros over all of `bytesOut`'s capacity first. A stale device leaves zeros instead of an earlier device's name or key, and a text longer than the room (`maud_errorCapacity`) leaves zeros, with the length it needs in `lengthOut` ([#207](https://github.com/Rawframe-Project/maul-audio/pull/207)).
- **Breaking:** `maudProbeSet_GetInfo` writes `count` zero points over `pointsOut` on any failure, where it used to leave them as they were. A caller that reads a set's points into a buffer it reuses, and misses one refused call, no longer takes the previous read's points for this set's ([#204](https://github.com/Rawframe-Project/maul-audio/pull/204)).

## [0.5.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.4.0...v0.5.0) (2026-10-30)

0.5.0 ends the review of the API before 1.0.0 ([#150](https://github.com/Rawframe-Project/maul-audio/issues/150)): the last calls and defs that did not follow the Maul family's rules are renamed or corrected. No backend changes what it does (the offline backend's setters are only renamed), so the device checklist on real hardware, which runs before a release that changes a backend, is not run for it. Successful calls, the golden renders and the office bake are unchanged.

### Changed

- **Breaking:** the two calls that choose the spatializer's probe sets are named after the spatializer: `maudProbeSet_UseForPathing` is `maudSpatializer_SetPathingProbeSet` and `maudProbeSet_UseBakedReverb` is `maudSpatializer_SetReverbProbeSet`. Their parameters, results and errors are the same, and the null id still takes a set out of use ([#183](https://github.com/Rawframe-Project/maul-audio/pull/183)).
- **Breaking:** the four calls that script an offline device are named after it: `maudDevice_SetOfflineDefault`, `maudDevice_SetOfflineForm`, `maudDevice_SetOfflineFormat` and `maudDevice_SetOfflineSpatializer` are `maudOfflineDevice_SetDefault`, `maudOfflineDevice_SetForm`, `maudOfflineDevice_SetFormat` and `maudOfflineDevice_SetSpatializer`, with the same parameters and results ([#191](https://github.com/Rawframe-Project/maul-audio/pull/191)).
- **Breaking:** `maudBinauralDef` and `maudBinauralDecoderDef` have no `version` field, and their creations no longer return `maud_errorVersion`. Both take an HRTF set, and `maudLoadHrtf` already refuses headers of another release. A program that builds them with `maudDefaultBinauralDef` and `maudDefaultBinauralDecoderDef` changes nothing; one that set `version` itself removes that line. The two defaults are library functions now, and `MAUD_BINAURAL_DEF_COOKIE` and `MAUD_BINAURAL_DECODER_DEF_COOKIE` are gone ([#190](https://github.com/Rawframe-Project/maul-audio/pull/190)).

### Fixed

- **Breaking:** `maudSource_GetDirectResult` and `maudSpatializer_GetReverbResult` return `maud_errorState` instead of `maud_errorInvalid` before the spatializer has latched its first step. An audio thread that starts before the first step was told on its first blocks that it had passed a bad argument; it now reads that the results are not there yet. The results still read zero. A host that recognized those early blocks by `maud_errorInvalid` checks for `maud_errorState` ([#189](https://github.com/Rawframe-Project/maul-audio/pull/189)).

## [0.4.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.3.0...v0.4.0) (2026-10-29)

0.4.0 makes a refused call leave silence or zeros behind, never data from an earlier call. It changes no backend. Successful calls, the golden renders and the office bake are unchanged. The device checklist on real hardware is waived by the owner for releases through 2026-10-29, so 0.4.0 ships on its other gates, and the checklist runs in [#161](https://github.com/Rawframe-Project/maul-audio/issues/161).

### Changed

- **Breaking:** the binaural effect, the direct effect and the binaural and speaker decoders write silence over their output on any failure, where they used to leave it as it was (`maudBinaural_Process`, `maudDirectEffect_Process`, `maudBinauralDecoder_Decode`, `maudSpeakerDecoder_Decode`). A host that played the buffer after an error it did not check heard the previous block again; it now hears silence. A refused call writes no more than a successful one could: at most the def's `maxFrames` per ear for the binaural effect and decoder (`MAUD_MAX_BINAURAL_FRAMES` when the effect or decoder is NULL), nothing through a NULL buffer or channel pointer, and nothing from a NULL speaker decoder, which gives no channel count. A direct effect run in place silences the block it was given. A buffer a call adds into (the reverb's, encoder's and reflections' bed, a panner's channels) keeps what it held. A host that checks every status hears no difference ([#170](https://github.com/Rawframe-Project/maul-audio/pull/170)).
- **Breaking:** `maudProbeSet_Save` writes `capacity` zero bytes over the caller's buffer on any failure, where it used to leave the buffer as it was. A buffer that held an earlier save kept it after a refusal, so a host that stored the buffer without checking the status wrote a stale bake that loads without complaint. When the capacity is short, `sizeOut` still gives the size the file needs ([#174](https://github.com/Rawframe-Project/maul-audio/pull/174)).

## [0.3.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.2.0...v0.3.0) (2026-10-29)

0.3.0 settles the names of the API before 1.0.0. It changes how web programs link ([#163](https://github.com/Rawframe-Project/maul-audio/pull/163)), and the Core Audio and WASAPI object renderers read the new position type ([#152](https://github.com/Rawframe-Project/maul-audio/pull/152)); the other backends change only by name. The device checklist on real hardware is waived by the owner for releases through 2026-10-29, so 0.3.0 ships on its other gates, and the checklist runs against it in [#161](https://github.com/Rawframe-Project/maul-audio/issues/161). The golden renders and the office bake are unchanged.

### Changed

- **Breaking:** the API follows the Maul family's naming rule. A call on one object is named `maudObject_Verb`, after the kind of its first id or the root it takes (`maudStream_Start`, `maudContext_GetDevices`, `maudDevice_GetInfo`). Creation, destruction, defaults and calls on no object keep `maudVerbNoun` (`maudCreateStream`, `maudDefaultStreamDef`). Callback and hook types end in `Function`, the acoustic scene is `maudScene` throughout, a field that counts things ends in `Count`, times are in seconds with no unit in the name, and a def field that switches a part on is `enableThing` ([#165](https://github.com/Rawframe-Project/maul-audio/pull/165)). A program renames each call, type and field by the tables below, and also:
  - moves the arguments of the three calls marked **reordered**. `maudProbeSet_GetInfo` and `maudRotateAmbisonic` each move two `uint32_t` arguments, so a call left in the old order still compiles: check each one;
  - declares a variable or field that holds a stream callback as `maudStreamFunction*`. `maudStreamCallback` was a pointer type; `maudStreamFunction` is a function type;
  - gives `maudVoiceDetectorDef.hangover` in seconds as a `float` (0.2 for the old 200 milliseconds), and `maudEchoCancellerDef.tailTime` in seconds as before.
- **Breaking:** `maudStreamObject.position` is a `maudVector3` instead of `float[3]`, like every other position in the API. Write `position.x`, `.y` and `.z` instead of `position[0]`, `[1]` and `[2]`. Its frame, its default and its layout are unchanged ([#152](https://github.com/Rawframe-Project/maul-audio/pull/152)).
- **Breaking:** `maudDirectEffectDef.sampleRate`, `maudReverbDef.sampleRate` and `maudSpatializerDef.reflectionRate` are `uint32_t` instead of `float`, like every other sample rate, defaulting to 48000. Their ranges are unchanged ([#151](https://github.com/Rawframe-Project/maul-audio/pull/151)).
- **Breaking:** `MAUD_DIRECT_BANDS` is `MAUD_BANDS`. It sizes every per-band array of the Spatial part, not only the direct path's. The count stays 3 ([#154](https://github.com/Rawframe-Project/maul-audio/pull/154)).
- **Breaking:** `maudLimits.streams`, `devices`, `notifications` and `deviceTextBytes` are `uint32_t` instead of `uint16_t`. The new constants `MAUD_MAX_STREAMS`, `MAUD_MAX_DEVICES`, `MAUD_MAX_NOTIFICATIONS` and `MAUD_MAX_DEVICE_TEXT_BYTES` cap them at 65,535, the most the old fields held, and `maudCreateContext` refuses a limit past its constant with `maud_errorLimit`. Every value accepted before is accepted as before ([#153](https://github.com/Rawframe-Project/maul-audio/pull/153)).
- The voice detector still counts its hangover in 10 ms steps, and a hangover in the upper half of a step now rounds up to the next one instead of down: 207 ms used to give 200 ms and now gives 210 ms. The default, 0.2 seconds, is unchanged. A voice application that set its own hangover may hear speech held one step longer ([#165](https://github.com/Rawframe-Project/maul-audio/pull/165)).

#### Renamed functions

| Old | New | |
|---|---|---|
| `maudResumeContext` | `maudContext_Unlock` |  |
| `maudSetContextSuspended` | `maudContext_SetSuspended` |  |
| `maudGetContextBackend` | `maudContext_GetBackend` |  |
| `maudGetContextMisuse` | `maudContext_GetMisuse` |  |
| `maudGetDevices` | `maudContext_GetDevices` |  |
| `maudGetDefaultDevice` | `maudContext_GetDefaultDevice` |  |
| `maudGetDeviceInfo` | `maudDevice_GetInfo` |  |
| `maudGetDeviceName` | `maudDevice_GetName` |  |
| `maudGetDeviceKey` | `maudDevice_GetKey` |  |
| `maudRequestFocus` | `maudContext_RequestFocus` |  |
| `maudGetContextFocus` | `maudContext_GetFocus` |  |
| `maudNextNotification` | `maudContext_NextNotification` |  |
| `maudRenderObjects` | `maudStream_RenderObjects` |  |
| `maudSetOfflineDefaultDevice` | `maudDevice_SetOfflineDefault` | **reordered**: `(context, role, device)` to `(context, device, role)` |
| `maudSetOfflineDeviceForm` | `maudDevice_SetOfflineForm` |  |
| `maudSetOfflineDeviceFormat` | `maudDevice_SetOfflineFormat` |  |
| `maudSetOfflineDeviceSpatializer` | `maudDevice_SetOfflineSpatializer` |  |
| `maudStartStream` | `maudStream_Start` |  |
| `maudStopStream` | `maudStream_Stop` |  |
| `maudGetStreamFormat` | `maudStream_GetFormat` |  |
| `maudGetStreamStatus` | `maudStream_GetStatus` |  |
| `maudGetStreamPosition` | `maudStream_GetPosition` |  |
| `maudGetStreamClock` | `maudStream_GetClock` |  |
| `maudRenderStream` | `maudStream_Render` |  |
| `maudFeedStream` | `maudStream_Feed` |  |
| `maudDecodeBinaural` | `maudBinauralDecoder_Decode` |  |
| `maudResetBinauralDecoder` | `maudBinauralDecoder_Reset` |  |
| `maudGetSpeakerDecoderMatrix` | `maudSpeakerDecoder_GetMatrix` |  |
| `maudDecodeToSpeakers` | `maudSpeakerDecoder_Decode` |  |
| `maudProcessBinaural` | `maudBinaural_Process` |  |
| `maudResetBinaural` | `maudBinaural_Reset` |  |
| `maudProcessDirect` | `maudDirectEffect_Process` |  |
| `maudResetDirectEffect` | `maudDirectEffect_Reset` |  |
| `maudGetHrtfInfo` | `maudHrtf_GetInfo` |  |
| `maudProcessReverb` | `maudReverb_Process` |  |
| `maudResetReverb` | `maudReverb_Reset` |  |
| `maudGetAcousticSceneMisuse` | `maudAcousticScene_GetMisuse` |  |
| `maudCommitAcousticScene` | `maudAcousticScene_Commit` |  |
| `maudMoveSceneInstance` | `maudSceneInstance_Move` |  |
| `maudGetSpeakerGains` | `maudSpeakerPanner_GetGains` |  |
| `maudPanToSpeakers` | `maudSpeakerPanner_Pan` |  |
| `maudGetSpatializerMisuse` | `maudSpatializer_GetMisuse` |  |
| `maudSetSourcePose` | `maudSource_SetPose` |  |
| `maudGetDirectResult` | `maudSource_GetDirectResult` |  |
| `maudSimulateDirect` | `maudSpatializer_SimulateDirect` |  |
| `maudSimulateReverb` | `maudSpatializer_SimulateReverb` |  |
| `maudSetMaterials` | `maudSpatializer_SetMaterials` |  |
| `maudLatchResults` | `maudSpatializer_LatchResults` |  |
| `maudRenderReflections` | `maudSpatializer_RenderReflections` |  |
| `maudGetReverbResult` | `maudSpatializer_GetReverbResult` |  |
| `maudGetProbeSet` | `maudProbeSet_GetInfo` | **reordered**: `(spatializer, set, infoOut, first, count, points)` to `(spatializer, set, first, infoOut, pointsOut, count)` |
| `maudSetPathing` | `maudProbeSet_UseForPathing` |  |
| `maudUseBakedReverb` | `maudProbeSet_UseBakedReverb` |  |
| `maudBakeProbeSet` | `maudProbeSet_Bake` |  |
| `maudSaveProbeSet` | `maudProbeSet_Save` |  |
| `maudDetectVoice` | `maudVoiceDetector_Detect` |  |
| `maudApplyGainControl` | `maudGainControl_Apply` |  |
| `maudSuppressNoise` | `maudNoiseSuppressor_Suppress` |  |
| `maudCancelEcho` | `maudEchoCanceller_Cancel` |  |
| `maudAddOfflineDevice` | `maudCreateOfflineDevice` |  |
| `maudRemoveOfflineDevice` | `maudDestroyOfflineDevice` |  |
| `maudSceneAnyHit` | `maudFindAnyHit` |  |
| `maudSceneClosestHit` | `maudFindClosestHit` |  |
| `maudResultName` | `maudGetResultName` |  |
| `maudRotateAmbisonic` | `maudRotateAmbisonic` | **reordered**: `(order, from, to, bed, frames)` to `(bed, frames, order, from, to)` |

#### Renamed types

| Old | New |
|---|---|
| `maudStreamCallback` | `maudStreamFunction` |
| `maudAnyHitFn` | `maudAnyHitFunction` |
| `maudClosestHitFn` | `maudClosestHitFunction` |
| `maudTaskFn` | `maudTaskFunction` |
| `maudEnqueueTaskFn` | `maudEnqueueTaskFunction` |
| `maudFinishTaskFn` | `maudFinishTaskFunction` |

#### Renamed scene names

| Old | New |
|---|---|
| `maudAcousticScene` | `maudScene` |
| `maudAcousticSceneDef` | `maudSceneDef` |
| `MAUD_ACOUSTIC_SCENE_DEF_COOKIE` | `MAUD_SCENE_DEF_COOKIE` |
| `maudDefaultAcousticSceneDef` | `maudDefaultSceneDef` |
| `maudCreateAcousticScene` | `maudCreateScene` |
| `maudDestroyAcousticScene` | `maudDestroyScene` |
| `maudAcousticScene_Commit` | `maudScene_Commit` |
| `maudAcousticScene_GetMisuse` | `maudScene_GetMisuse` |
| `maudInstanceTransform` | `maudSceneInstanceTransform` |

#### Renamed fields

| Old | New |
|---|---|
| `maudVoiceDetectorDef.hangoverMilliseconds` (`uint32_t`, milliseconds) | `hangover` (`float`, seconds) |
| `maudEchoCancellerDef.tailSeconds` | `tailTime` |
| `maudHrtfInfo.taps` | `tapCount` |
| `maudProbeSetInfo.probes` | `probeCount` |
| `maudProbeSetInfo.links` | `linkCount` |
| `maudReverbResult.estimates` | `estimateCount` |
| `maudDirectResult.surfaces` | `surfaceCount` |
| `maudDeviceInfo.spatialObjects` | `spatialObjectCount` |
| `maudStreamBlock.objectsAvailable` | `availableObjectCount` |
| `maudBinauralDef.nearField` | `enableNearField` |
| `maudReverbDef.tail` | `enableTail` |
| `maudSourceDef.transmission` | `enableTransmission` |
| `maudSourceDef.pathing` | `enablePathing` |

### Fixed

- Web: a context or effect too large for the page's memory returns `maud_errorCapacity` instead of aborting the whole module with `Aborted(OOM)`. A program that links the library through CMake, from the build tree or the installed package, now links with `-sABORTING_MALLOC=0`; any other build links with it or with `-sALLOW_MEMORY_GROWTH=1`, as the web section of the platforms guide says. A program that relied on the abort now gets NULL from its own failed allocations ([#163](https://github.com/Rawframe-Project/maul-audio/pull/163)).

## [0.2.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.1.0...v0.2.0) (2026-10-28)

### Changed

- **Breaking:** malformed `.maudhrtf` and `.maudbake` bytes are refused with the new `maud_errorFormat` (-8) instead of `maud_errorInvalid`, by `maudLoadHrtf` and `maudLoadProbeSet`. A count past a published `MAUD_MAX_*` constant, or below a `MAUD_MIN_*` one, is refused with the new `maud_errorLimit` (-9) instead of `maud_errorInvalid`. This covers the context's `limits.periodFrames` and `limits.notifications`, a stream's `objectCount`, an ambisonic `order`, the spatializer's, acoustic scene's and binaural renderer's capacities, and a probe box's columns, which was `maud_errorCapacity`. Most of these bounds were private and are now public constants beside their API, such as `MAUD_MAX_SOURCES`, `MAUD_MAX_TRIANGLES` and `MAUD_MAX_PROBE_COLUMNS` (16,777,216 columns; the documentation used to say 4,194,304). `maudProcessBinaural` and `maudDecodeBinaural` refuse more frames than the def's `maxFrames` with `maud_errorCapacity` instead of `maud_errorInvalid`. A program that tests for `maud_errorInvalid` after these calls tests for the new results ([#121](https://github.com/Rawframe-Project/maul-audio/pull/121)).
- **Breaking:** a call refused because the object is running host code (a stream's callback, an allocator, a spatializer's ray or task hook), or because another thread is rendering the stream, returns the new `maud_errorBusy` (-10) instead of `maud_errorState`. The same call succeeds once that work ends. `maud_errorState` now means only a state another call changes, such as a stopped stream ([#124](https://github.com/Rawframe-Project/maul-audio/pull/124)).
- **Breaking:** `maudSimulateReverb`, `maudRenderReflections`, `maudCreateProbeSet` (generating probes) and `maudBakeProbeSet` return `maud_errorUnsupported` (-4) instead of `maud_errorState` when the spatializer was created without the estimates, reflections, closest-hit query or rays the call needs. No later call can add those, so retrying is pointless ([#126](https://github.com/Rawframe-Project/maul-audio/pull/126)).
- **Breaking:** `maudCreateContext` refuses a `limits.periodFrames` past `MAUD_MAX_PERIOD_FRAMES` (1,048,576 frames, over 20 seconds at 48 kHz) with `maud_errorLimit`. A duplex stream created under a larger limit used to hang ([#112](https://github.com/Rawframe-Project/maul-audio/pull/112)).

### Fixed

- `maudCreateContext` refuses, with `maud_errorCapacity`, limits whose memory block the address space cannot hold. Where `size_t` has 32 bits, as on the web, the largest limits used to create a context over too small a block, and destroying it then crashed ([#108](https://github.com/Rawframe-Project/maul-audio/pull/108)).
- A device rate the platform reports outside 8,000 to 384,000 frames per second, or not a number, reads as unknown (0) instead of reaching the device list. A native stream on such a device keeps its own rate. This covers WASAPI's device format, Core Audio's nominal rate and rate ranges, and PipeWire's `clock.rate` and `clock.force-rate`. Core Audio's rate used to be converted without a range check ([#120](https://github.com/Rawframe-Project/maul-audio/pull/120)).
- Core Audio: a device's channel count reads only within the configuration the system returned, and counts none for a list claiming more buffers than its bytes hold ([#114](https://github.com/Rawframe-Project/maul-audio/pull/114)).
- Web: a capture stream's block times no longer read early. In Chrome the output latency the capture clock subtracts jitters by about 2 ms, and the clock kept every low of that jitter, so captured frames were placed up to a few milliseconds early, more the longer the stream ran. A capture's frame times now follow the median of its last five deliveries, and a lasting change reaches them by the third. This changes the times of web capture blocks: a program that lines up captured sound with what it plays, such as an echo canceller or a latency measure, sees them a few milliseconds later and steadier. Output streams are unchanged ([#134](https://github.com/Rawframe-Project/maul-audio/pull/134)).

## [0.1.0](https://github.com/Rawframe-Project/maul-audio/compare/v0.0.4...v0.1.0) (2026-10-27)

### Changed

- **Breaking:** HRTF sets (`.maudhrtf`) are version 3, made of tagged fields that a later version can extend. `maudLoadHrtf` reads only version 3 and refuses an earlier file, a later version or an unknown field with `maud_errorVersion` (it was `maud_errorUnsupported`). Convert a SOFA source again with `tools/sofa_to_maudhrtf.py`. The shipped SADIE II set holds the same values, so every render is unchanged ([#87](https://github.com/Rawframe-Project/maul-audio/pull/87)).
- **Breaking:** bakes (`.maudbake`) are version 3 tagged fields too. `maudLoadProbeSet` reads only version 3 and refuses an earlier file, a later version or an unknown field with `maud_errorVersion` (it was `maud_errorUnsupported`); bake the scene again. A bake's layers now follow from the fields it carries, and `maudSaveProbeSet` answers `maud_errorCapacity` for a set too large for the format rather than write a file no reader takes. Baking's results are unchanged ([#88](https://github.com/Rawframe-Project/maul-audio/pull/88)).

### Fixed

- After an input or loopback stream moves or reconnects, its first block on the new device no longer starts with up to one period of the old device's sound, on every backend that reconnects (PipeWire, PulseAudio, Core Audio, WASAPI, AAudio, iOS and the web). That block's `position` skips the frames dropped ([#75](https://github.com/Rawframe-Project/maul-audio/pull/75), [#92](https://github.com/Rawframe-Project/maul-audio/pull/92)).
- PipeWire: when the session manager restarts and replaces its default metadata, the context binds the new one, so streams on the default keep following it and `maudGetDefaultDevice` stays current ([#83](https://github.com/Rawframe-Project/maul-audio/pull/83)).
- PipeWire: an input or loopback stream reads each captured buffer's offset and size within the buffer, as PipeWire's own clients do ([#97](https://github.com/Rawframe-Project/maul-audio/pull/97)).
- HRTF sets lay out their resampled responses through the checked layout, like every other part ([#99](https://github.com/Rawframe-Project/maul-audio/pull/99)).

## [0.0.4](https://github.com/Rawframe-Project/maul-audio/releases/tag/v0.0.4) (2026-10-25)

### Changed

- On 32-bit x86 the library is built with SSE2 math
  (`-msse2 -mfpmath=sse`), so it needs a processor with SSE2, and every
  build now leaves trapping math at the compiler's default, from the
  family's compiler flags. On 64-bit builds the bake still matches byte
  for byte and every test passes unchanged
  ([#57](https://github.com/Rawframe-Project/maul-audio/pull/57)).

### Fixed

- An ALSA output through ALSA's PulseAudio plugin, the default PCM
  wherever ALSA programs are routed to a PulseAudio server (a PipeWire
  system without `pipewire-alsa` included), counts the gaps it plays.
  The plugin plays silence for a starved stream without `-EPIPE`, so
  such gaps used to leave `underruns` unchanged. A running output now
  counts one underrun when it finds its PCM's queue empty before a
  write, once the PCM has had the stream's frames, and when a write
  comes more than a period after every frame written so far could have
  played out, once the write before it found frames queued; the second
  catches a stall that `pipewire-pulse` reports with frames still
  queued. Each gap counts once. The first fill after a start or a
  recovery, silence written while the stream does not run, and an empty
  queue reported before the frames could have played count nothing, and
  neither does a sink that starts late. A sink that stops taking frames
  mid-stream and resumes later also counts an underrun, since the server
  reports it as it reports a starved stream. Hardware PCMs are
  unchanged: their gaps still come as `-EPIPE`
  ([#35](https://github.com/Rawframe-Project/maul-audio/pull/35),
  [#62](https://github.com/Rawframe-Project/maul-audio/pull/62)).
- On 32-bit x86 the library's floating-point setting also holds the x87
  control word, so a host that leaves x87 at single or double precision
  no longer changes what the library computes there, and `sqrt` compiles
  to one rounded instruction rather than a C library call that may set
  `errno`. The bake and the golden renders are unchanged
  ([#23](https://github.com/Rawframe-Project/maul-audio/pull/23)).

## [0.0.3](https://github.com/Rawframe-Project/maul-audio/releases/tag/v0.0.3) (2026-10-24)

### Changed

- The host's allocator and its task hooks' enqueue and finish
  functions now run in the host's own floating-point setting, as the
  rest of the family does; before, they ran in the library's. Bakes,
  paths and estimates are unchanged, and the ray queries still compute
  in the library's setting, whether a task body or the calling thread
  runs them.
  ([#17](https://github.com/Rawframe-Project/maul-audio/pull/17))

### Fixed

- A web stream on a busy page no longer reports overruns or underruns
  that did not happen, and its clock no longer resets for them. A
  delivery placed late once is not a loss; a real loss is counted once,
  up to five seconds later, and until then the stream's clock runs
  behind by the lost frames.
  ([#18](https://github.com/Rawframe-Project/maul-audio/pull/18))

## [0.0.2](https://github.com/Rawframe-Project/maul-audio/releases/tag/v0.0.2) (2026-10-24)

### Fixed

- Bakes, probe sets, paths, reverberation estimates and scene ray
  queries now give the same bits whatever floating-point mode the
  host's threads run in. The simulation calls and the task bodies they
  hand to the host switch to round to nearest with subnormals kept and
  every exception masked, and restore the thread's mode on return.
  Before, a host running flush-to-zero, denormals-are-zero or another
  rounding mode got different bakes, and threads in different modes
  gave different bits for different task splits. The rendering side
  never touches the mode. Results in the default mode do not change.
  ([#14](https://github.com/Rawframe-Project/maul-audio/pull/14))

## [0.0.1](https://github.com/Rawframe-Project/maul-audio/releases/tag/v0.0.1) (2026-10-24)

The first release on the organization's standard. Version numbers
restarted at 0.0.1, and the earlier tags and releases were removed.

### Added

- Playback, capture, duplex and loopback streams of 32-bit float
  frames, in fixed periods, on PipeWire, PulseAudio and ALSA (each
  opened at run time), WASAPI, Core Audio on macOS, iOS, AAudio on
  Android 11 and later, and the web through an AudioWorklet, with a
  private backend slot for platforms whose APIs cannot be public.
- Device lists with stable keys, hotplug, the default device per role,
  and streams that follow the default or stay on a named device; every
  change, move and suspension reported as a typed notification, and
  streams kept across a restart of the sound server.
- Rates that never change silently: the device's own, one the device
  must run at, or one the platform converts. Exclusive streams where
  the platform has them, object streams for Windows' and Apple's
  spatial renderers, and a stream clock that maps frames to the host
  clock with the latency, for synchronization.
- The platform's voice processing on capture streams, reported as the
  platform applies it, and the library's own voice activity detector,
  automatic gain control, noise suppressor and echo canceller, which
  run on any frames without a device.
- An offline backend that renders and captures at the caller's clock
  and scripts device changes, for tests and rendering to memory.
- Binaural rendering through HRTF sets loaded from bytes, with the
  head's near field, and a default set made from the SADIE II KU100
  measurements.
- A first- to third-order ambisonic bed with encoding, rotation and
  binaural and speaker decoders, and vector base amplitude panning to
  speaker layouts.
- The direct effect (air absorption, directivity, occlusion and
  transmission in three bands) and a parametric reverb with a second
  slope for coupled spaces.
- The spatializer: occlusion and transmission traced through the
  host's geometry or the library's own scenes, reverberation estimates,
  geometric reflections, paths around corners over probe sets, and
  probe sets baked to the same bytes on every platform and saved to
  files.
- Build options to leave out either part, a shared library option, a
  CMake package and a pkg-config module.

### Removed

- Reading version-1 `.maudbake` files, made before reverb tails:
  `maudLoadProbeSet` returns `maud_errorUnsupported`. Bake the scene
  again with this release and save it.
