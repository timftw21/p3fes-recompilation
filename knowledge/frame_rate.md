# Higher frame rates

This is an optional enhancement for SLUS-21621. The Original switch and a missing setting both keep
the game's 30000/1001 Hz cadence. In F1, turn off Original and set the target under Enhancements.
Match monitor reads the current SDL display mode, including its fractional refresh rate. Moving the
window or changing the display mode updates the target. An unknown rate falls back to the original
when matching the monitor. Fixed choices are 40, 50, 60, 72, 75, 90, 100, 120, 144, 165, 180, 200,
240 and 360 fps. Vertical sync caps these at the display rate. F3 counts successful game
presentations to the swap chain. The monitor and a screen recorder can each have a different rate.

## Audit a scene

After a change to the translator, rebuild the tool, run `recompile --stage all`, then rebuild. Run these
commands in PowerShell at the project root. The input scripts and scratch card seed are local.

```powershell
$tool = 'D:\fes-recompilation\build\release\p3fes-tool.exe'
$scene = @('--input','data/local/input/tartarus_walk.txt','--card-seed','data/local/cards/user-20261209')
$report = & $tool run --headless --no-render --seconds 120 @scene --ticks 4330 --fps 120 --fps-from 4300 --frame-audit 4301 --check-timing | ConvertFrom-Json
$report.timing
$report.timing_differences
$report.motion_gaps
$report.services.graphics.frame_rate
$report.frame_audit | Sort-Object priority | Format-Table name,function,calls,extra_calls,draws,extra_draws
$report.frame_audit | Where-Object name -eq 'draw character model' | Select-Object -ExpandProperty recurring_updates
```

- For a fast inventory, omit `--check-timing`. The tool runs the game once. `--no-render` still builds
  all the draw lists. It saves the GPU work. `--fps-from` starts the extra work after the specified
  original tick. Leave it out to check the entire path from boot.
- `--ticks` and input scripts use the original game timeline. `--frames`, screenshot numbers and
  performance capture numbers count output frames including the additional ones. Use `--ticks` when
  comparing the same scene across rates. The audit window begins at the specified tick, inclusive.
- `--check-timing` also runs the original cadence with the same inputs and compares clock cycles, mixed
  audio, full-tick draws and each task's calls and writes. A difference sets exit code 1 and names the
  affected tasks or totals. The JSON is also in `data/local/reports/run.json`.
- Start with `motion_gaps`. The tool groups draws by the task that issued them and hashes the
  vertices and transforms in draw order, following references to cached meshes. It checks tasks
  that drew on both sides of the interval. A missing layer has no draws between those ticks.
  A held layer changed at the game rate but only showed one endpoint on the extra frames.
  The report ranks missing layers first. A held layer can be intentional, e.g. a portrait changing
  expression, and materials changing without a change of vertices need a separate pixel check.
- Check `timing` for changes to bone matrices, mesh transforms and sprite vertices on displayed frames.
  In a continuous shot `min_game_step_ms` and `max_game_step_ms` should both be close to 1000 divided
  by the target rate. These measure elapsed game time between images. F3 measures host time.
  A stationary screen can legitimately be identical. For pixel checks, run with the renderer enabled.
  Check for deferred ticks that identify a task reaching an operation outside the drawing pass.
- Add `--motion-trace` for short windows. Each drawing task's `motion` array has one entry per
  displayed frame in which it drew a mesh. The time in ticks is `tick - 1 + phase`. A rotating
  camera should change `camera_yaw_rad` smoothly. Wrap consecutive angle differences into the
  range from −π to π. The first mesh's view-space position and orientation help with character
  turns, but the first visible mesh can change as the camera moves. The view angle comes from the
  RenderWare camera itself. Use that angle for panning checks. The `rotate pc` task reports
  the player's world position and facing after steering. Measure changes in
  `atan2(right_z, right_x)` to isolate turns from camera and animation movement. For skinned
  draws, `bone_hash` identifies the first set of bone matrices. Compare `shadow map camera`
  and `draw character model` on the same frame when both draw the player first. The latter
  also has an `attachment_hash` of the player's enabled child transforms. Check it separately
  because the body can animate while the children stay still.
- Each layer reports `displayed_frames` and `changed_frames`. Compare the latter with
  `moving_ticks` to find animations that still change only once per tick. The first draw has
  no previous frame to compare against. A layer at rest, such as a full health bar, should
  have zero changes.
- A task's `recurring_updates` identifies candidate counters and floating-point changes by store address
  in the executable. The same instruction must update the same location on successive ticks and find
  its previous value there. Inspect it with `inspect --address <site> --count 20`. Look for the
  increment used by the integration or the timer comparison. Many stores are results, such as matrix
  components, and scaling them would distort the picture. Recheck the same window after each change.

The audit uses the running game's task names. The task creator at 0x00194c50 stores the name at +0,
priority at +0x20, callback at +0x34, data pointer at +0x3c and next task at +0x40. The runner
0x00193ec0 publishes the current task at gp - 0x4c68, masks the pad when requested, invokes the
callback at 0x0019405c and increments the task age at 0x001940e0. The report covers the tasks that
execute in the chosen window. Recurrence is a heuristic for small scalar writes in game code. It
does not prove every timer was observed. Include windows for transitions and other playable modes.

## Where time advances

The gate in K-INTC-CHAIN remains active. The main loop at 0x001983a0 polls the pad and services, runs
the scheduler at 0x001949e0 and advances both frame counters at 0x00198490. The scheduler decrements
sleep and destruction timers at 0x00194a08 and 0x00194a80. All of these run once per original tick.
This also preserves the original clock for voice playback, scripted waits, input edges, menu repeat,
random draws, event triggers and card operations. Sofdec movies play at their source rate.

For additional frames the translator inserts a hook at the start of the active list at 0x00194100.
Each step uses elapsed time from the start of this tick. The game runs movement, camera and drawing
callbacks again and submits a fresh draw list. It has no future frame to blend with. A journal saves
the first write to each touched block of guest memory. After issuing the draws it restores those
blocks, so only the full tick can advance a timer or commit a collision, sound or other game event.
The scratchpad copies made by RenderWare use the same journal. The saved 4:3 camera settings
also roll back with the guest camera on each display step, including steps that stop early.
A call that needs an external side
effect defers to the full tick. The show-raster callback 0x00199140 and its queue run on the
original schedule. Extra frames show the back buffer directly.

There are two scheduler cases to check on menu transitions. A callback can remove its own
task. When the runner returns zero, 0x00194148 walks back from the saved predecessor
through tasks marked 3, then uses the next live link or the head. Stopping at the
removed task's cleared link lost the remaining layers and the presentation.

On camp entry the game can run the scheduler again before flipping the display. In the
Tartarus route at tick 4306 there were already 101 sprite draws and 21 uploads on the list.
Keep the sprites, their states, clears and mesh draws for each draw of this tick. A clear
queued before the first task must repeat even when there are no earlier draws. Social
Link and System also queue cached meshes. Creates and uploads go through once. Each
display step still runs the active callbacks and renders a new image.
The audit preserves those earlier contributions to each task across display samples. This
lets it check the complete committed frame, even when the frame spans two scheduler passes.

Display samples follow one continuous clock across tick boundaries. In integer units a tick lasts
`1001 × target_millihz` and a display period lasts 30,000,000. At 144 Hz the first tick covers
4.8048 display periods. It shows samples 1 through 4, and the next tick starts 0.1952 periods
before sample 5. This keeps motion steps at 6.9444 ms. Dividing each tick evenly into four or five
frames used to make some steps 25% longer than others. A full update between display samples
still runs, draws offscreen and participates in the timing check. Effects can read that finished
picture during the next tick. The display uses that update if the extra pass cannot run.

On this build the driver flips the previous picture while drawing the next. For example, the
Tartarus capture at tick 4550 clears and draws target 1 while the guest flip selects target 2.
The display samples use target 1. At a shared deadline the game runs a display step with the
full time increment, including the current shadow pose. The separate committed update keeps
the original draw order, flip and interrupts.

With VSync at the monitor rate, the DXGI frame latency object paces the presenter. It waits up to
one refresh outside the UI lock for the next slot. At other rates a timer spaces the submissions.
In play the simulation can skip a sample whose successor is already due. Headless checks run the
whole sequence.

- **Field movement** uses the displacement from 0x001adec0. The collision controller 0x001ad2f0
  divides the three components by three at 0x001ad494, 0x001ad4a0 and 0x001ad4ac, then resolves each
  move with 0x001ac750. Each solver iteration uses the elapsed fraction. The stick thresholds and
  run/walk choice at 0x001e0e6c and 0x001e0ef0 stay intact. The field camera 0x001d5220 reads the
  resulting position through 0x001ad940.
- **Camera movement** also needs the pad task 0x001e05b0. The right stick and shoulder buttons
  reach 0x001d5e30 from 0x001e09c0 or 0x001e0ad8. The angle at 0x001d5ec4 is a per-tick
  increment passed to RwFrameRotate. Apply the elapsed fraction before the rotation. The pad
  reads that rotated camera at 0x001e0c0c. Include the remaining camera input in its steering
  reference, or the turn task will scale the camera part of the angle twice. The camera return
  task 0x001d5f90 evaluates its sine curve using elapsed age at 0x001d60dc.
- **Character turns** are set up by 0x001e1590. It divides the signed angle by the number of ticks
  at 0x001e17d4. The turn task 0x001e13f0 uses that increment at 0x001e144c, with a fractional
  step on additional draws. Only a completed tick can finish the turn at 0x001e1460 and apply
  the final orientation at 0x001e1474. For angles up to 45° the comparison at 0x001e1794
  normally bypasses this task and 0x001e0e30 sets the final heading immediately. During a
  partial step, give the turn task the signed angle already stored at +0x54 as a one-tick
  command. This happens after the branch at 0x001e0e20 so the player can keep moving.
- **Model animation** advances during drawing. 0x00317730 calls 0x00313490, which multiplies the
  time step by clip speed at 0x003134f4. 0x0031372c passes it to RenderWare 0x004b7240, or
  0x00313788 advances the local time. The transition clocks use the reciprocals at 0x0031362c and
  0x003136b0. The call to RenderWare at 0x003135dc evaluates the pose before that increment.
  Use the elapsed fraction divided by the duration at +0x18 to advance the phase argument for
  that call. The stored clock still advances once. Otherwise the pose can hold through every
  extra frame of a run-to-idle transition. The second layer at 0x00314d30 reads the step at 0x00314d74,
  0x00314d98 and 0x00314e44. The translator scales these increments before evaluating the pose.
- **Character shadows** draw before the visible character. The shadow camera temporarily sets
  model flag 4 at 0x0019c9a8 and 0x0019cfa4. The test at 0x00317a50 then skips the update at
  0x00317730 and draws the previous pose. On a display step, evaluate the pose on the first
  shadow draw and reuse it for subsequent draws of that model. The list of models expires at
  the end of the step, including when a step is cancelled.
- **Held objects** use the parent model's five child slots at +0x3b4, 12 bytes apart.
  The shadow pass clears the visibility bit at 0x0019c924 and 0x0019cf7c. This used to skip
  both the transform update and the draw. When evaluating the shared parent pose, let the
  update at 0x003178d0 continue through the child and bone checks. The game's 0x00318d10
  supplies the matrix at 0x00317974 and 0x003179e0 updates the child. The draw check at
  0x00318094 still hides it in the shadow pass.
- **Footsteps** come from 0x001ad5a4 after the move. Its call to 0x001da020 selects a sound,
  reaching 0x0010a4e0 and the kit's sequence calls. Only the full tick makes this call.
- **Field effects** need their queue filled on every draw. The EPL task at 0x001a8db0 calls
  0x0034fd30 and 0x0034fd70. The 2D pass 0x00321e20 consumes the queue through 0x00321360.
  The phase at +4 advances by the effect's increment at +8 after drawing (0x003495b8).
  The sine and cosine at 0x003494f8 and 0x00349524 read the phase for the elapsed step.
- **Opening and title** use 0x00265dc0 to update and 0x00265e30 to draw. The particle age
  at 0x00268b94 and the layer clocks in 0x0026a2c0 (offsets 0x910, 0x914, 0x918, 0xae0,
  0xae4, 0xae8 and 0xaf0) advance before the drawing math converts them to floating point.
  Only that evaluation uses the fractional age. The counters still wrap on their original ticks.
- **Calendar** uses a 0 to 40 counter at gp - 0x4cfc. The increment at 0x00183a2c precedes
  the fold at 20 and the conversion to alpha at 0x00183a94. The partial draw evaluates the
  same triangle at the elapsed time, including the zero at rollover. On menu entry and exit,
  the two tasks at priority 7381 need the date position (0x001832c0) before the draw
  (0x00183410). Run the position task once, with the slide age at 0x00183398.
- **Minimap** uses 0x00429ef0 and 0x00429fe0 to project the player's position onto the
  map. The alternative path starts at 0x0042a0d0. At 0x00429504 and 0x00429508 the game
  passes the result to the tile draw task. Projection of each symbol repeats the same
  multiply-subtract followed by a float to integer to float round trip. Preserve the
  fractional pixel on both paths. Tile indices and clipping tests keep their integer math.
  The renderer places the whole tile on the output pixel grid and samples from the tile's
  own origin. See R-SAMPLING in [the renderer rules](render_rules.md).
- **Party HUD and menus** share panel code at 0x0018b700. It advances age at +0x18 up
  to the end at +0x20. Use 1024 units per tick for elapsed time since the delay (+0x1c)
  and for duration in the position and opacity ratios. This keeps the game's easing curves
  and final positions. The character and Persona cards (0x00121ff0, 0x00122940) also
  have their own timed slides and fades. Evaluate the distances before pixel rounding
  and scale the 255 × age numerator before division. Leave the task lifetime alone.
- **Menu backgrounds** repeat across the screen. Both tiles need the same time, including
  the scrolling strips in Skill, Item, Persona, Equip, Status, Social Link and System.
  The RenderWare Maestro step enters 0x004b5000 through 0x001119c0 and 0x00111a00.
  The game's independent cross-fade at 0x00111d50 uses the menu controller's age.
  The Maestro draws at priority 6333, before the controller at 6335. Run the active
  fade at 0x0011ea20 before its first draw in states 12, 14 and 38, phase 2. Keep the
  outgoing layer until the last fractional draw. A discrete change of artwork still
  follows its authored timeline.
- **Save selection and fades** use the visual tail of 0x0041e830 at 0x0041e9ec, after
  the card state machine. The window clock at +0x2e in 0x003df4a0 drives the opening
  and closing curves. The file selector uses the periodic clocks in 0x0041eca0.
  Behind it, 0x00271230 reads the two counters at +0x2c and +0x30. The full-screen
  fade at 0x00107794 needs the direction from before the tick because the final
  increment can change the state at gp - 0x4df4.

Menu sound cues at 0x0010a4e0 play only on the committed tick. FlushCache and the
disconnected debug terminal can return their constant results during a display step.
The 2D begin callback pumps a sprite file queue at 0x00198abc. Run that queue and the
menu loaders 0x00119aa0 and 0x0011b0b0 on the committed tick. In the Maestro task
0x00111610 only state 4 draws. States 0 to 3 prepare resources or wait for activation.
Text and sprites can write to an existing texture. The display step tracks its own
write lock and RasterUnlock copies the pixels into the draw list before rollback.
Readbacks, file operations, waits and resource creation still defer to a full tick.

## Coverage and limits

The scripted runs below are reproducible windows. Times depend on the host. A 30-tick Tartarus
audit with a warm-up from boot took about eight seconds for a single pass and sixteen for both.

To reach Thebel 2F with the scratch card above, use the first eight lines of
`tartarus_walk.txt` through the press at 2650. Follow this path around the base of the
staircase, then turn back towards its centre as the view rotates.

```text
4300 stick left 255 255
4330 stick left 62 243
4360 stick left 100 250
4416 stick left 198 3
4540 stick left 128 128
```

Append `press cross for 2 frames` every 36 ticks from 4545 up to, but excluding, 6480.
Push the left stick up at 6600, centre it at 6660, push down at 6670 and centre at 6715.
Hold the right stick fully right from 6630 to 6650. Use `--fps 144 --fps-from 6594
--frame-audit 6595 --ticks 6724 --motion-trace --check-timing`. Compare consecutive
attachment hashes within each tick. Before the fix, all 494 such comparisons were identical.
Afterward, all 494 changed. The tile layer went from 52 to 491 changes across the 624
display samples, including the stops. The map symbols and tiles had no held ticks.

**Minimap regression check, 2026-12-11.** Use the same 144 fps route with the renderer enabled.
Check the straight corridor at output frames 6775, 6810 and 7030. The long wall should stay in one
column through the joins. Before the fix, frame 6775 split the wall between columns 103 and 104.
Afterward it occupied column 104 for 54 rows. Across 17 sampled 640 × 448 images, all 1,865 changed
pixels fell inside the minimap. The 624 displayed samples had 597 changes to the tile draw task's
inputs, 147 to the direction symbol's and no timing differences from the original ticks.

For the camp menu, start again with the same eight lines. Press Triangle at 4300.
For each row starting with Skill at zero, press Down once per row starting at 4365,
14 ticks apart. Press Cross at 4465, Down at 4525, Circle at 4590 and Circle at 4640.
Hold each button for two ticks. Compare `--fps 120 --fps-from 4439 --frame-audit 4440
--ticks 4659 --check-timing`. Check the individual tasks, since a scrolling background
can still move when the cards above it have stopped.

For a longer run, open the same menu at 4300 and press Down at 4370, Cross at 4390,
Down at 4460, Circle at 4485, Down at 4545, Cross at 4565, Down at 4665, then Circle
at 4685, 4725 and 4775. Use two ticks per press. This visits Item and Persona.
For Skill, use Down at 4370, Up at 4390, Cross at 4410, Down at 4495, Circle at 4530
and Circle at 4590. Check the interval between samples as well as the layer counts.

| Scene | Script and ticks | Target | Observation |
| --- | --- | --- | --- |
| Title | `journey_to_lobby.txt` 1101–1120 | 120 | All 60 additional frames changed the sprite vertices. |
| Thebel 2F, held items | Staircase route 6595–6724 | 144 | The player's attachments changed on all 494 additional frames, with no repeats across 624 samples. The shortest and longest steps both rounded to 6.9444 ms. |
| Camp, Skill | Skill route 4298–4653 | 120 | 1,425 frames, with 1,069 additional frames. All steps rounded to 8.3333 ms. |
| Camp, Item and Persona | Longer route 4298–4829 | 120 | 2,130 frames, with 1,598 additional frames. All steps rounded to 8.3333 ms. The date panel changed 83 times and the party panel 40 times. |
| Camp, Equip, Status, Social Link and System | Rows 3–6, separate runs 4440–4659 | 120 | Each run showed 880 frames. All four timing checks passed and steps rounded to 8.3333 ms. |
| Load Data | `tartarus_walk.txt` 1100–1559 | 120 | The title background changed 1,834 times. One transition tick needed the committed pass. The title task queries the current thread and changes its priority. The longest step was 35.03 ms. |
| Startup through the title | `journey_to_lobby.txt` 1–1540 | 59.94 | The timing check passed across loading, movies and menu selection. |
| Walking | `tartarus_walk.txt` with the card above, 4301–4330 | 120 | All 90 additional frames changed pose, transforms and sprites. The effect queue drew on the extra frames. |
| Walking from boot | Same card and script, 4230–4529 | 60 | The clock, mixed audio, task writes and full-tick draws matched the original. |
| Lounge, manual camera | 4/23 evening, ticks 4300–4404 | 144 | 504 frames. The right stick, R1 and L1 each moved the view by 0.83249° to 0.83251° per frame during steady rotation. |
| Lounge, running and turning | Same room, ticks 4300–4419 | 144 | 576 frames. The shortest and longest steps were both 6.9444 ms to four decimals. The timing check passed. |
| Lounge, circles | Same room, ticks 4300–4929 | 144 | All 3,027 shadow poses matched the character. The clocks met at tick 4924. |
| Tartarus, stop and turn | `tartarus_walk.txt` 4528–4561 | 120 | All 136 shadow poses matched the character. Repeated poses went from 21 to zero. |
| The Journey, dorm | `journey_to_lobby.txt` 24100–24219 | 144 | 456 additional frames with new poses and transforms. The calendar went from 116 held ticks to zero. Four held portrait changes remained. |
| The Answer, dorm | `answer_text.txt` 5601–5720 | 90 | All 240 additional poses changed. The message task kept its original text cadence. |
| Movies | `journey_to_lobby.txt` 7000–7029 and `answer_text.txt` 4601–4690 | 120 and 90 | Both kept their recorded rate with matching timing and audio. |

For the manual camera check, load the 4/23 evening lounge save into the scratch card.
Start the audit at 4300 with `--fps 144 --fps-from 4299 --motion-trace`. Push the right stick
fully right at 4300 and centre it at 4350, hold R1 from 4355 to 4375 and L1 from 4380 to 4400.
Inspect the `draw opac field` task. Before the correction it moved the camera by about 4° once
per game tick and left it still for the next three or four frames, even while other layers moved.

For steady steering, start at 4300 and rotate the left stick clockwise at full tilt, 12° per
tick starting at the top. Over ticks 4310–4409 the original high-rate implementation held
the heading and shadow pose for 380 of 480 frames each. The largest heading step was 12.32°.
After the change, the heading advanced by 2.44° to 2.57° per frame. All 480 shadow poses
matched the corresponding body pose and none repeated.

For camera-relative steering, push the left stick up at 4300 and hold the right stick
fully right from 4310 to 4410. At 144 Hz the player's heading changed by 0.8324° to 0.8326°
per frame over ticks 4315–4405. Applying the time fraction twice gave 0.17° to 1.49°.

Check a shared deadline by continuing the circles through tick 4926. At 144 Hz the clocks meet
625 ticks after the switch. At 120 fps with `--fps-from 4300`, output 5301 corresponds to
tick 4550 (1001 display periods in 250 game ticks). Check the shadow pose on the frames
either side and at phase 1. A displayed image can differ from the original by the updated
shadow. The full-tick comparison in `--check-timing` still covers the original draw.

The ground geometry in `renderTex for shadow` can hold while the shadow texture changes.
Use the shadow camera's bone matrices to check the pose. Some camera changes, portrait swaps
and menu transitions remain discrete. Script logic, controls, AI and events still run at the game rate. Checks cover the
paths exercised, and leave battle effects, other maps and later story events open for further audits.
