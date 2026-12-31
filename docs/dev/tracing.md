# Tracing foo_out_chromecast

Audits use **fb2k-trace** (a repository beside this one): its skill,
`.claude/skills/fb2k-trace/SKILL.md`, is the method - states and budgets, the cascade, recording a
trace, FbTrace, the rules. This page answers its contract (section 0b) for this component.

1. **Sandbox:** `%LOCALAPPDATA%\foo_out_chromecast-dev\fb2k-helper` (portable foobar2000, its own
   profile). `fb2k-umdh` beside it has heap stack collection on - never time the picture there.
2. **Name, for "ours":** `foo_out_chromecast` - the DLL `foo_out_chromecast.dll`; threads named
   `foo_out_chromecast: ...`; the visualizers' private copies load as `foc-vis-copy-*.dll`.
   `tools/soak/foc_perf.py` calls `by_component.scrutinize("foo_out_chromecast", [(r"^foc-vis-copy-.*\.dll$",
   ...)])`; the census: `uv run fb2k-census --pid N --ours foo_out_chromecast`; FbTrace's folder:
   the build folder of the exact DLL that ran (`build\x64\src\component\Release`, its PDB beside it).
3. **Runner:** `uv run python -I tools/soak/foc_perf.py` - `audit`, `gate`, `threads`, `cast`,
   `soak`, `starts`, `seeks`, `trace-start [none]` (asks for a start-up trace, waits for the
   recorder's marker, starts the sandbox on a hidden desktop; `none` parks our DLL: foobar2000
   alone) and more (`--help`). The picture's own test: Playback > "Chromecast picture test".
4. **Budgets:** `docs/measurements/perf-baseline.tsv`, checked by `foc_perf.py gate`.
5. **Events:** our ETW provider `8dc9c1ef-3e87-4413-abb3-718295454a3a` (in fb2k-trace's recording
   profile); its Resources event, once a second, is what `FbTrace --resources` reads (it lists our
   other events too); StreamConfig every 10 s while playing carries the settings in use. Startup
   (ms from the process's creation to each of foobar2000's stages, the library's included) and
   Restart (the Console's line after a restart in the middle of a cast) are written again
   whenever a session turns the provider on, so a trace begun any time later still has them.
6. **Pitfalls already paid for:**
   - **The observer:** our Resources sampler is a thread-pool timer started by the provider's enable
     callback: it runs only while a trace listens, ~1 wake a second (a pool thread waiting in
     `resource_sampler::take`) - the trace's cost, not idle's. Idle with no trace: zero wakes of ours.
   - **Warm-up:** a 2160p visualizer fills for 60-70 s; report the climb and the settled part apart.
   - **Release builds ship no PDB** and none are archived yet: a trace of a released build cannot name
     our frames - keep each release's PDBs privately (planned in BuildRelease).

## A finding, worked (2026-12-07)

A visualizer stalled the cast at 2160p HEVC. `gpu` trace -> `FbTrace --gpu`: the encoder's context
on the video engine was busy 78 % in ~130 ms packets. A bench with a fixed shader load reproduced
it: Intel's HEVC *Better/Balanced* run on the shader cores and collapse under visualizer load
(6.5 pictures/s at 40 % load); *Faster* is fixed-function and immune. Cause attributed, measured,
then fixed - in that order.
