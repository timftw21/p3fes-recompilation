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
  audio, full-tick draws and each task's calls and writes. The draws include their vertices, normals,
  skin weights, transforms, lights and GS state. They leave out texture handles and uploads, which an
  extra frame can create earlier. The writes are those of game code below 0x00460000, outside the
  stack. For one wider than 32 bits only its address, size and place in the order are compared.
  A difference sets exit code 1 and names the affected tasks or totals. The JSON is also in
  `data/local/reports/run.json`.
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
An aligned EE store fits in one 256-byte journal block. For main RAM the generated store
checks the saved block index before calling the journal again. Aliases, unaligned copies and
native writes still use the range check. A committed tick's write audit sees every store.
The scratchpad copies made by RenderWare use the same journal. The saved 4:3 camera settings
also roll back with the guest camera on each display step, including steps that stop early.
A call that needs an external side effect defers to the full tick. The show-raster callback
0x00199140 and its queue run on the original schedule. Extra frames show the back buffer directly.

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
picture during the next tick. The display uses that update if an extra pass cannot run, including
after earlier samples of the same tick.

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
  0x00313788 advances the local time. A loop restart bypasses that multiply. It seeds the
  new time at 0x003131a4 and seeks to it through 0x003131b8. Scale that first step too,
  or all samples on the restart tick show a full step. The transition clocks use the reciprocals at 0x0031362c and
  0x003136b0. The call to RenderWare at 0x003135dc evaluates the pose before that increment.
  Use the elapsed fraction divided by the duration at +0x18 to advance the phase argument for
  that call. The stored clock still advances once. Otherwise the pose can hold through every
  extra frame of a run-to-idle transition. The second layer at 0x00314d30 reads the step at 0x00314d74,
  0x00314d98 and 0x00314e44. The translator scales these increments before evaluating the pose.
- **Head tracking** can outlast a speaking animation. A non-looping clip stops at 0x00313144.
  On the next tick the script can start an idle clip before drawing. Display steps skip that
  script, so 0x003134d8 rebuilt the stopped pose without the character's turn toward the player.
  When the tracking flags at clip +0x4c match the test at 0x0031385c, use the same pose
  calculation as 0x00313878. Scale the rotation blend at 0x00312338 by the elapsed fraction.
  The clip stays stopped until the script runs.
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
- **Dark Hour distortion** uses the indexed draw at 0x00348ee8 after the alpha mask
  (G-EFFECT-MASK). The source page only changes at the guest flip. On display steps the
  renderer copies the current scene once, resolving MSAA if needed. Every overlapping
  mask samples the same RGB. The copy expires with the draw list or another scratch use.
- **Interaction icons** use the tail of the field event at 0x001cd48c. It projects the
  player position plus 200 units of height through 0x001dd530. For an active prompt run
  that tail just before 0x001dcb60, after the view matrix has been synchronized. Running
  the projection at the field event's original priority combines a moving player with
  the previous camera. Keep proximity tests and interaction commands on the full tick.
- **Scene movement** uses the transform part of 0x003b9610 within SceneManager Task
  (0x003bccb0). Scale the travel distance at +0x58 for both the arrival test and the
  normalized XYZ step. Timed moves and turns use the ages at +0x5c and +0x84 before
  their linear or eased curves. A path uses the distance at +0x5c and step at +0x58
  before 0x003bc220 evaluates position and tangent. After 0x003ba054 skip forward
  to the active effect updates at 0x003ba69c. Animation commands, audio and the
  event script run on the full tick.
- **Dialogue** runs the window and advance indicator parts of 0x003a8440 on display
  steps. Skip the input and command calls at 0x003a8474 and 0x003a8480. The panel
  clocks drive slide distance, background opacity and fades. The cursor has a five-step
  bounce table. The glyph update at 0x003b14cc can trigger the next letter based on the
  current letter's opacity. Keep that test intact and apply the fraction to the change
  in opacity only when passing it to the glyph draw at 0x003b150c.
- **Portraits** draw at priority 5276, before their bank at 6320. The opacity setters
  at 0x003cfce4 and 0x003cfdbc still have the age at +0x10 before the bank clears it.
  Save that clock for the following draw of the corresponding slot. Sample all five
  steps of the fade and the 32-pixel entry slide, respecting the side and fixed-position
  flags. Asset loads, portrait changes and expressions stay on their authored ticks.
- **Opening and title** use 0x00265dc0 to update and 0x00265e30 to draw. The particle age
  at 0x00268b94 and the layer clocks in 0x0026a2c0 (offsets 0x910, 0x914, 0x918, 0xae0,
  0xae4, 0xae8 and 0xaf0) advance before the drawing math converts them to floating point.
  The campaign background and overlays use the clocks in 0x0026eed0. Each title option
  starts its ten-tick slide at a different offset from +0x91c. Sample both position
  and opacity through the last fraction. The counters wrap on their original ticks.
  The layer clocks drive periodic curves, so they are sampled across the wrap too
  (`frame_phase_cyclic`). Zero is the end of a step there, not a clock at rest.
  So are six clocks of the campaign menu and the save background, which 0x0026ddc0
  advances (0x0026f1f0, 0x0026fe88, 0x00270108, 0x00271280, 0x00271298 and 0x002714a4).
- **Title logo** positions come from 0x00267430 at whole ticks. Sample the four
  quads' retained positions alongside their colours. At the end of the first
  slide the game resets the hidden vertices to x = 188 at the smaller scale.
  Finish fading the last visible geometry before using those vertices.
  Otherwise a partial frame shows the small logo back at the starting point.
  The widescreen offset follows the same sampled first corner (G-WIDE).
- **Battle motion** starts in task 0x0027cc30 at priority 10. Its display path calls
  the unit loop at 0x00286540 and the camera at 0x002a46e0. The unit loop advances
  the path at 0x00280da0, updates the lighting and applies the root transform. Turn
  scripts, action transitions and commands stay on the full tick. Sample position
  at unit +4 and orientation at +0x1c before the game builds the matrix. The camera
  controller writes position at +0xbc, orientation at +0xc8 and field of view at
  +0xd8 in the battle state at gp − 0x4904. Sample after the camera callback and
  before 0x002a4790 converts the orientation to a view matrix. Keep the first frame
  of a new shot discrete. The starting values come from the display journal. Choose
  the short arc and normalize the sampled quaternion for both bodies and camera.
  The All-Out Attack also moves the party in battle_draw_3d (0x0027ccf0).
  Its call to 0x0027f650 can write the next position after the current model
  has been placed. It sets flag 0x04 at unit +0x98, cleared at 0x002872cc.
  When a visible unit (0x02) already has that flag at the start of the tick,
  sample from its model's translation at +0x30, removing the offset at unit
  +0x10 that 0x00286958 adds back. This keeps the camera and the characters
  on the same clock. The projected shadows in 0x003151d0 turn toward the
  light. Scale their rotation blend at 0x00315498 after the angle limit,
  before the quaternion interpolation.
  The circular reveal at 0x00118e94 uses 24 sectors.
  Its inner radius grows by 36 pixels per tick. Sample that radius before
  evaluating the four coordinates at 0x00118ff0 through 0x00119050.
- **Battle panels** update at 0x001fd890 before the draw at 0x001fdac0. The panel
  code retains each control's Im2D vertices. The title has the same arrangement for
  highlight fades. Use the journal to sample each retained vertex's colour and the
  battle panel's screen position before quantization. Changing UV, depth or reciprocal
  depth invalidates the sample. Title options already use their own curves. The
  widescreen targeting anchor follows the sampled reticle.
- **Battle results** use a separate controller (0x001ef7f0). The panel at
  gp − 0x49e0 uses flags 0x01 and 0x02 for an active transition. The update
  at 0x00235010 advances the age at +0x2668 over ten ticks. On display
  steps call only the layout at 0x00236390, before 0x001f0900 draws.
  Add the elapsed fraction when each interval's age becomes a float. The
  staggered slides, fades, text and diagonal wipe use the same time. Input,
  rewards and the change of state stay on committed ticks.
- **Level-up panels** outlive the results slide. The same controller runs three visual updates
  after that slide. Run 0x00263170, 0x00275bc0 and 0x002770f0 in that order on display steps.
  The first scrolls the background using +0x3960. The other two drive the independent fades at
  +0x610, +0x373c and +0x3744 and the repeating ten-tick highlight at +0x3740.
  Use each interval's fractional age, including the last step before the upper bound.
- **Shuffle Time** updates the foreground at 0x0025b690 and 0x0025a130 and the
  backdrop at 0x002392d0. Its two draw tasks consume those layouts. Sample the
  staggered reveals, scrolling tiles and particle ages there. The 60- and 180-tick
  clocks wrap to zero. The active keyframes advance by 0x10000 at 0x0024dbe8.
  Scale that step before evaluating their positions and rotations at 0x0024dc10.
  In 0x00253a40 advance just the orbit clock and the pose loop at 0x00254824.
  Card selection and the camera change stay on full ticks. The selected card
  also has a separate effect. The controller checks bit 0x800 at 0x001f6034
  and 0x001f9064. While it is set, run 0x001f9c60 before the layout to queue
  that effect for layer 7 at 0x001f9d48. The particles queued by the pose
  loop go to layer 5 and cannot supply the missing draw in 0x00321eb0.
- **Battle effects** use the native particle bridge's cluster data. The PS2 instancer
  0x004861b0 runs on committed ticks. Display steps can return its success value
  directly because the renderer never consumes its second copy of the vertices.
  The [mesh cache](graphics_bindings.md) retires individual entries as effects change.
- **Calendar** uses a 0 to 40 counter at gp - 0x4cfc. The increment at 0x00183a2c precedes
  the fold at 20 and the conversion to alpha at 0x00183a94. The partial draw evaluates the
  same triangle at the elapsed time, including the zero at rollover. On menu entry and exit,
  the two tasks at priority 7381 need the date position (0x001832c0) before the draw
  (0x00183410). Run the position task once, with the slide age at 0x00183398.
  The day label has its own opacity counter at +0x28. It can advance by one or
  twenty, retreat by six or hold at the limit. At 0x00184430 use the journal's
  starting age and the clamped end age in the numerator, before dividing by 60.
- **Date changes and prompts** have separate clocks. The page turn at 0x00184f00 counts
  down from 30, then swings six degrees per tick. Time of day at 0x00186190 uses nine
  degrees per tick on entry and eighteen on exit. The Dark Hour fade stops at 20. Condition
  help at 0x001871a0 fades for ten ticks at each end. The loading icon rotates ten degrees
  per tick. For the slow field prompt at 0x001dcb60, halve the original age at +0x220
  before placing the four corners. The integer shift otherwise loses every odd step.
- **Name entry** updates the retained X and Y in 0x0045b190. Sample the distance from
  the old position to the new one, including the final snap. The delayed controls in
  0x0045b4e0 use the age after subtracting the delay. Key presses stay on full ticks.
- **Social Link cards** share a control block at task data +0x94. The controller at
  0x003a0e90 also starts audio and scripts. Use its dispatch table at 0x007bb0c0 and
  delay test at 0x003983a0 to sample the active opacity, tint and turn before the draw
  at 0x003a0220. The secondary turn advances 90 degrees in 55 steps at 0x003a01ec.
  Truncate the signed change in opacity before adding it. Rounding the sum down
  made Im2D spend a whole opacity step on the first sample of every fade-out tick.
- **Field and battle effects** use the EPL update calls at 0x003ba6dc, 0x003ba728
  and 0x003ba760 between scene cues and script events. Sample the color and scalar
  curves in 0x0032a120 and 0x0032a540. Scale both displacement vectors at 0x0032b7f8
  and 0x0032b854. For orbiting particles use the retained position and the new
  position at 0x0032cc7c. Rotation, size and fade in 0x0033c1a0 change before the
  quad is built. The encounter and battle fades read their own ages at 0x002fede4 and
  0x0035155c. After the model update in 0x0031f5c0, only the full tick advances
  the two sound timers. The call at 0x0031f614 can stop an ADX stream.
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
  Party status also scrolls two background copies at 0x00161c8c or 0x001674d4
  and a separate vertical strip at 0x001630b4 once its panel finishes sliding.
  The RenderWare Maestro step enters 0x004b5000 through 0x001119c0 and 0x00111a00.
  The game's independent cross-fade at 0x00111d50 uses the menu controller's age.
  The Maestro draws at priority 6333, before the controller at 6335. Run the active
  fade at 0x0011ea20 before its first draw in states 12, 14 and 38, phase 2. Keep the
  outgoing layer until the last fractional draw. A discrete change of artwork still
  follows its authored timeline.
  MAIN enters using the remaining distance at 0x0011d16c. State 10 requests
  a normal exit. By the time the exit draws, the controller is in state 7.
  The calls at 0x0011b5d4 and 0x0011b610 have already subtracted one and four
  respectively from the countdown at +4. At entry to 0x0011d6d0, use the return
  address to recover the step. Add back its unelapsed fraction and clamp at zero
  on the last draw. Use this same countdown for the artwork opacity at 0x0011d704
  and subtract it from 22 for the MAIN slide at 0x0011d848.
- **Save selection and fades** use the visual tail of 0x0041e830 at 0x0041e9ec, after
  the card state machine. The window clock at +0x2e in 0x003df4a0 drives the opening
  and closing curves. Each opacity store at 0x003df838 and 0x003dfa4c still has
  the outgoing alpha. Sample through the last partial tick before the window
  resets or disappears. The file selector uses the periodic clocks in 0x0041eca0.
  Behind it, 0x00271230 reads the two counters at +0x2c and +0x30. The full-screen
  fade at 0x00107794 needs the direction from before the tick because the final
  increment can change the state at gp - 0x4df4.

Menu sound cues at 0x0010a4e0 play only on the committed tick. FlushCache and the
disconnected debug terminal can return their constant results during a display step.
GetThreadId and EndOfHeap only read state. The heap lock at 0x0053f8b8 can take its
nested path during display steps because the EE thread cannot yield there. The journal
restores the lock count. Raster destruction at 0x004dd2e0 clears the active texture
binding for that draw, leaving the native texture and palette alive until the committed free.
The 2D begin callback pumps a sprite file queue at 0x00198abc. Run that queue and the
menu loaders 0x00119aa0 and 0x0011b0b0 on the committed tick. In the Maestro task
0x00111610 only state 4 draws. States 0 to 3 prepare resources or wait for activation.
Text and sprites can write to an existing texture. The display step tracks its own
write lock and RasterUnlock copies the pixels into the draw list before rollback.
Readbacks, file operations, waits and resource creation still defer to a full tick.

## Coverage and limits

The scripted runs below are reproducible windows. Times depend on the host. A 30-tick Tartarus
audit with a warm-up from boot took about eight seconds for a single pass and sixteen for both.

**Walking, prompts and dialogue.** For the walking loop, keep the first eight lines of
`tartarus_walk.txt` and set `4300 stick left 192 192`. At 120 fps the first pose of tick 4342
used to jump ahead and hold for the next three samples. The 32-tick cycle repeated the
same fault at 4374, 4406 and 4438. All four restarts now advance through the step.
For the interaction prompt use the same prefix followed by

```text
4300 stick left 150 0
4311 stick left 128 128
4330 stick left 62 255
4400 stick left 128 128
```

With `--fps 144 --fps-from 4298`, the second prompt moved 0.10 to 0.12 pixels per
display sample across ticks 4369–4371. Updating the position before camera sync
instead produced a 7-pixel reversal at the tick boundary.

In `answer_text.txt`, use `--fps 144 --fps-from 5667`. The portrait entering on ticks
5754–5758 advanced 1.332 pixels per sample across 24 draws. The message panel on
ticks 5759–5763 moved 3 or 4 pixels per sample. For character travel, use
`--fps 120 --fps-from 6965`. Between 6976 and 7075 the moving actor advanced
1.4984 to 1.4986 world units on each of 395 successive steps. Check the model root
at +0x30 because the bone hash also changes while standing still.

For Mitsuru at the Tartarus entrance, follow the [4/23 replay](README.md#thebel-2f-in-widescreen)
through tick 5390 at 4:3. Set the left stick to 103,3 at 5520, centre it at 5536 and press
Cross for two ticks at 5544. Wait at the first prompt in `npc_mitsuru`. With
`--fps 144 --fps-from 5534`, her speaking clip (3) stopped at 5603 and her idle clip (0)
started at 5604. Across ticks 5604–5605 the largest change between displayed poses at
bone 48 of her face went from about 15° to 0.015°. The full-tick draws and mixed audio
matched the earlier build through tick 5750.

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

Check the player position and camera angle separately from the pose. A misplaced
battle results condition in `continuous` blocked the field updates while all 624
frames still rendered. On ticks 6631–6649 the camera held for 73 of 91 intervals
and jumped 4° on the others. With the condition confined to 0x001ef7f0, the camera
turns 0.83249° to 0.83251° per frame. The `rotate pc` task records a new player
position on every interval of the straight run at ticks 6603–6629.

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
and menu transitions remain discrete. Script logic, controls, AI and events still run at the game rate. Checks cover
the paths exercised. Other encounters, maps and later story events remain open for further audits.

### Shop backgrounds

The Aohige Pharmacy menu uses separate Maestro clips for its entrance and loop. At the end of the
entrance, 0x00111c50 returns the clip to state 3. On the next game tick the shop controller
(0x003e0830, priority 10) calls 0x003efc60, which runs the background timeline at 0x00400e90.
The timeline activates the next clip through 0x00410e70, 0x00401600 and 0x00111ee0. Only state 4
draws. Skipping the controller on display steps left both clips inactive for one tick at each handoff.

The first shop background task (0x00401210, priority 6323) has the same timeline at task + 0x3c.
On display steps it runs that timeline before Maestro draws at priority 6324. The call has its own
registers and uses the display step's memory journal. Input and purchases stay on the committed tick.
The two fade ratios use fractional age at 0x00410fb4 and 0x00411034. The branch at 0x00411074
keeps the outgoing layer until the last fraction of its fade has elapsed.

In a headless diagnostic on 2026-12-26, the game's facility entry 0x003e0700 opened shop 2 after
tick 4300. Cross at 4480 and 4590 reached the main and Buy menus. At 144 Hz starting after tick
4460, all five display samples at tick 4504 lost the 16 capsules and all five at 4612 lost the 12
in Buy. Each capsule has two meshes of 66 and 186 vertices. Both meshes now draw for every capsule
on all ten samples. The rendered frames also retained the artwork.

Repeated menu changes over ticks 4441–5750 showed no missing capsule frames at 60 or 144 Hz.
`--check-timing` matched the original game ticks at both rates, including draws, writes and audio.
Shops 0, 1 and 4 also passed at 60, 120 and 144 Hz respectively. The temporary shop entry and
mesh counters were removed after verification.

### Thebel battles and All-Out Attack

Use the 4/20 card and the staircase inputs above through tick 6453. For the left stick
use these X,Y values in order. Presses last two ticks, with both endpoints included in
the ranges below.

| Tick | Left stick |
| --- | --- |
| 6600 | 128,0 |
| 6635 | 0,128 |
| 6667 | 128,0 |
| 7000 | 128,128 |
| 8420 | 128,0 |
| 8667 | 255,128 |
| 8750 | 128,128 |
| 9040 | 255,128 |
| 9090 | 128,128 |

Press Cross at 6724, every 30 ticks from 6780 to 6930, at 6965 and every 30 ticks
from 7180 to 8380. Continue every 30 ticks from 8520 to 8640, at 8718, every 30 ticks
from 8860 to 9010, at 9073 and every 30 ticks from 9230 onward. Also press Down at
9994 to select Agi and Right at 10265 to target the other Shadow. Accept the All-Out
Attack. The clouds and impact text overlap from tick 10550.

Use `--ticks 10645 --fps 120 --fps-from 10520 --perf-capture 10521:500 --no-fingerprint`
for the attack. Keep the frame audit off for performance captures. With the renderer enabled,
compare the same output interval and draw counts. For a separate check use
`--no-render --ticks 10700 --fps 120 --fps-from 9070 --frame-audit 9071 --check-timing`.
The title script uses Start at 400 and 700, Cross at 1000, Down at 1180, Up at 1210,
Cross at 1260, Down at 1380 and Up at 1410. Use three ticks per press through tick 1000
and two ticks per press thereafter.

**Headless measurements, 2026-12-20.** On the first battle's opening path the actor
at unit +4 and the camera at battle state +0xbc both advanced between ticks. At 90 fps
the command panel moved from X = 631 to 586 over tick 7649. Its three samples were
630.66, 615.67 and 600.69. The title draw changed on 2,862 consecutive intervals at
120 fps. Comparing individual layers also showed the moving logo, option slides and
selection fades progressing within ticks.

For the inventory exit, press Triangle at 4300 and Circle at 4400, or follow the
Item route above through 4485 and press Circle at 4545. Start 144 fps four ticks
before the final press. Each 22-tick exit had 105 display samples. Both MAIN tiles
advanced 1.892 pixels per frame and the character layers faded from 127 to 1
without brightening. Previously MAIN moved backward 21 times and the artwork
brightened 22 times per exit. In the direct exit's 640 × 480 output, the largest
mean absolute change per color channel between consecutive frames in the portrait
region (430 ≤ x < 580, 35 ≤ y < 390) fell from 68.71 to 1.49 on a 0–255 scale.
The direct exit at 60 fps and the Item exit at 120 fps also had no reversals.

For the run and the results panel keep pressing Cross every 30 ticks as above
through tick 10837. Use 144 fps starting at tick 10542. Between ticks 10554
and 10569 all three characters advanced on every one of the 71 intervals.
Their root positions changed by 5.549 to 5.551 units per frame and the reveal
radius by 7.493 pixels. The results slide in at 10775 and out at 10820. In each
ten-tick slide the panel changed on all 47 intervals between the 48 display
samples, up from nine. In the rendered frames the largest mean absolute change
per color channel dropped from 31.66 to 8.31 on entry and 28.58 to 9.01 on exit.
The last part of each slide can be offscreen or fully transparent. The original
draw and audio hashes matched the earlier build. Two ticks used the full game
pass during battle cleanup (10669 and 10695), after the charge and before
the results slide.

The 120 fps audit from tick 9071 through 10700 produced 6,411 changes to the character
layer in 6,413 frames. The stage changed 2,600 times over 712 moving ticks and the battle
panel 1,354 times over 355 moving ticks. The audit reported no missing layers for those
three tasks. The full-tick comparison passed. Fifteen ticks fell back to the committed
pass, most recently at raster destruction in battle_draw_3d. The inventory exit at
144 fps in widescreen and The Answer menus at 60 fps also passed the timing check.

The following figures cover ticks 10550–10610 inclusive, 244 output frames in the
120 fps capture at 1×. The earlier build selected 990 functions for optimization.
The new reference includes the battle workload, the particle bridge avoids duplicate
instancing on display steps and the mesh cache no longer clears en masse.

| Wall time per output | Earlier | Updated |
| --- | ---: | ---: |
| Mean | 9.55 ms | 5.63 ms |
| 95th percentile | 16.66 ms | 9.47 ms |
| Maximum | 28.84 ms | 11.24 ms |

Mean draw counts were 544.6 and 544.9. Mean GPU times were 2.29 and 2.25 ms. Both
captures issued every scheduled sample during the attack. These are unpaced timings,
including the work of committed ticks. They do not guarantee a fixed live refresh rate.

## New Game through April 25 at 144 fps

The Journey on Normal, default settings apart from 144 fps. The offscreen run
started with an empty scratch card and stopped on Saturday 4/25 after school.
It covered name entry, dorm conversations, school, the rooftop battle, four
Thebel fights, Shuffle Time, fusion, the city map, shops, the arcade, the shrine,
the Magician Social Link and joining the track team. Movies kept their source cadence.

The local input scripts use original game ticks. The long script starts from boot.
The short one loads file 4 on the evening of 4/24 and stops at the same point
on 4/25. Neither uses the live memory card. The replay from New Game produced
the same 4/24 save as the original run, byte for byte.

```powershell
$tool = 'D:\fes-recompilation\build\release\p3fes-tool.exe'
& $tool run --headless --fps 144 --ticks 173278 --seconds 6500 --input data/local/input/journey144.md
$scene = @('--card-seed','data/local/cards/journey144-0424','--input','data/local/input/journey144-0425.md')
$r = & $tool run --headless --fps 144 --ticks 6717 --seconds 300 @scene --frame-audit 4470 --check-timing | ConvertFrom-Json
$r.timing
$r.timing_differences
$r.motion_gaps
```

**Motion checks.** The original run covered 173,278 game ticks and 751,180
output frames. For focused replays, `--fps-from` starts the extra frames just
before the interval being checked. With `--no-render` the audit still compares
the draws, task writes, callbacks, audio and clock against the original rate.
These comparisons passed for name entry, party status, the fight, the map,
the Magician link and the date change.

A held tick means the layer changed from one game tick to the next but every
intermediate sample showed the same endpoint. Counts below are for individual
layers. For example the school gate could still show a moving character while
the petals stayed still. A discrete change such as a new glyph can also count
as a hold.

| Layer | Before | After |
| --- | ---: | ---: |
| Name entry controls | 388 | 8 |
| Party status background | 76 | 0 |
| Party status panel | 64 | 0 |
| Thebel battle 3D effects | 216 | 5 |
| Battle crossfade | 40 | 0 |
| Shuffle Time backdrop | 446 | 0 |
| Shuffle Time cards | 392 | 0 |
| City map 3D effects | 145 | 6 |
| Magician card | 322 | 0 |
| Calendar page | 120 | 1 |
| Time of day | 40 | 1 |
| School gate foreground | 567 | 0 |

For both Shuffle Time sequences use the long script with `--ticks 112005
--fps-from 104439 --frame-audit 104440 --no-render --check-timing`. The selected
card effect was missing between ticks for all 20 ticks of motion. After the
fix it changed on all 109 intervals between 110 samples. There were no missing
layers or differences from the original game updates across 7,566 ticks.

Deferrals count a separate problem. They suppress extra frames for the entire
tick. Across the 2,321-tick fight they fell from 30 to 1, and across the
611-tick map visit from 15 to 3. Creating a texture can still require the full
tick. In the rendered replay above, all three deferrals occurred at the title
before the save loaded. Ticks 4470–6717 produced 10,801 frames at intervals
of 6.94444 ms of game time. The full-tick comparison passed.

**Performance.** At the school gate, 11.24% of the sampled EE time went to
`FrameRate::Journal::store`. Most aligned writes repeated the check for an
already saved block. The timings below use unpaced D3D11 output at 1×, 4:3
with sampling off. The last column counts frames above the 6.94 ms budget.

| Scene | Build | Mean | 95th percentile | Over budget |
| --- | --- | ---: | ---: | ---: |
| School gate | Before | 4.139 ms | 7.022 ms | 76 / 1,104 |
| School gate | After | 3.690 ms | 6.624 ms | 17 / 1,104 |
| Thebel fight | Before | 2.657 ms | 4.812 ms | 1 / 624 |
| Thebel fight | After | 2.411 ms | 4.394 ms | 0 / 624 |

To repeat the gate measurement using the same `$tool` and `$scene` as above,
run the following from the repository root.

```powershell
& $tool run --headless --fps 144 --fps-from 4997 --ticks 5243 --seconds 700 @scene --perf-capture 4998:1104 --perf-name gate144 --no-fingerprint
```

## April 25 and 26 at 144 fps

The next run loaded file 4 from the April 24 scratch card. It went through
school, the city map, the shrine and the dorm, then the shops and Thebel
through floor 6. It stopped on April 26. The local recording is
`data/local/input/journey144-0426.md`. The last file 4 checkpoint, after
the Venus Eagle fight, is in `data/local/cards/journey144-0426`.

- **Map and terminal sprites.** The draw at 0x00112684 reads the queue
  before the map and terminal submit the next positions and fades. At tick
  14083 the map wrote the position at 0x00423068 and 0x00423074. It first
  appeared in the draw at 14084. Keep the last committed inputs for up to
  512 draws, including the terminal's direct calls to 0x001127d0. Sample
  X, Y and the fade byte only when the previous tick, draw order, caller,
  sprite address, artwork bank and index match. Restore them immediately
  after drawing so the next controller still reads its own values.
- **Terminal animation.** The clock at +0x480 wraps every 180 ticks.
  Sample it at 0x0044a7dc before computing the ripple. The original draw
  at 0x0044aab0 uses the mesh left by the preceding tick. For display
  steps, issue that draw after the vertex update at 0x0044aacc. Sampling
  the clock alone left 35 held ticks even with the marker fixes. The two markers
  have separate delays. Only a step through 0x00448194 advances their
  opacity and both positions. Their common limit of 23 is a hold.
- **Status and map menus.** Maestro already receives fractional time.
  The track flag at 0x004b1b94 can still select a stepped pose. Allow
  RenderWare's own interpolation at 0x004b1620 between adjacent keys up
  to one animation tick apart. Leave longer holds and missing keys alone.
  The party status controller posts the two opacities at priority 6335,
  after Maestro draws at 6333. Keep each outgoing value for the next
  draw. Sample the portrait's displacement before the landing clamp.
- **Battle and transition effects.** The layer drawn at 0x00321d40 uses
  particles whose age can run in either direction. Use the signed increment
  at sp + 0xe0 for the flight curve at 0x0033fcec and both opacity ramps.
  The white screen fade at 0x00107a10 uses the same clock and direction
  as the dark fade at 0x00107794.

**Map performance.** The same long frames recurred at presents 14046,
14317, 14716 and 15110. Sampling present 14046 showed menu geometry setup
in 0x004b0430, 0x00497600 and 0x004982b0. The five training scenes had
left those functions in the unoptimized build. A separate original-rate
profile through tick 14812 measured 38,743, 32,502 and 44,676 executions
of their busiest blocks. In all, 55 more functions qualified for the
[reference list](guest_hot.tsv) at its existing 10,000 threshold.

Unpaced 1× D3D11 runs of the same 1,560 frames, with sampling off, had
identical draw, vertex, state change and upload counts per frame. Long
frames still occur on transitions.

| Build | Mean | 95th percentile | Maximum | Over 6.94 ms |
| --- | ---: | ---: | ---: | ---: |
| Before | 2.088 ms | 5.213 ms | 30.324 ms | 28 |
| After | 1.813 ms | 4.595 ms | 19.347 ms | 5 |

```powershell
$tool = 'D:\fes-recompilation\build\release\p3fes-tool.exe'
$route = @('--card-seed','data/local/cards/journey144-0424','--input','data/local/input/journey144-0426.md')
& $tool run --headless @route --fps 144 --fps-from 14002 --ticks 14430 --seconds 700 --perf-capture 14003:1560 --perf-name map144_apr25 --no-fingerprint
```

**Motion checks.** A hold here means a layer changed between game ticks but
showed no intermediate motion. The counts include discrete changes of artwork.
The status check used a separate replay from the April 26 checkpoint before
the fight. The map and battle windows use the recording above.

| Layer | Held ticks before | After |
| --- | ---: | ---: |
| Party status Maestro | 79 | 11 |
| Party status portrait | 18 | 3 |
| Map Maestro | 134 | 22 |
| Map sprites | 103 | 0 |
| Terminal | 264 | 0 |
| Queued sprites in the terminal and battle window | 49 | 1 |
| Screen fades in that window | 19 | 3 |
| Battle particle layer | 120 | 0 |

The final release matched the original-rate checks across 9,430 ticks
for game clock, task writes, callbacks, draw hashes and mixed audio.
There were no missing layers in 45,284 display frames. Six ticks still
needed a full pass for texture creation. The terminal changed on all
1,272 intervals between its 1,273 display samples.

```powershell
& $tool run --headless @route --fps 144 --fps-from 13149 --frame-audit 13150 --ticks 14812 --seconds 700 --no-render --check-timing
& $tool run --headless @route --fps 144 --fps-from 59289 --frame-audit 59290 --ticks 65405 --seconds 2800 --no-render --check-timing
```
