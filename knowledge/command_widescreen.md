# Command menu in widescreen

Headless checks on 2026-12-30 used the 4/23 dormitory save. The pad opened
Command from the field, entered each of the seven choices and returned to play.
The same inputs ran at 4:3 and 16:9. All saves were scratch copies.

## What moved

At 1× the renderer has 214 extra columns. A left-aligned draw keeps its game
coordinate. Centring adds 107 and right alignment adds 214. The old layout
recomputed those choices from the rectangles touching on each frame. A slide,
a longer label or a dialog could change the group even for stationary artwork.
Ticks below refer to the replay at the original game rate.

| Screen | Reproduction and symptom before the fix | Placement now |
| --- | --- | --- |
| Command | At 4364 the heading and time sat 107 columns to the right of the choices. On entry and exit the character and Persona cards, gauge pieces and portrait layers changed sides as they overlapped. | The heading, time, rows, money and two cards stay left. The two halves of the background Persona move together in the middle. The character and action buttons stay right. |
| Skill | At 4439 the selected skill's cost used the middle. The other costs and scrollbar used the right. Choosing Dia at 4445 shifted the names and left the description behind. | The whole list and description move together on the right. The party and target cursor stay left. |
| Item | At 4718 the three tabs used three alignments. Targeting Medicine, changing tabs and scrolling moved the inventory, quantities and prompts. The Discard dialog at 4975 and the buttons underneath jumped left together. | Keep the tabs, inventory and descriptions together at the [split between panels](#item-panels). The party and side decorations stay at their edges. The dialog stays centred independently of the prompt row. |
| Persona | Dismiss pulled the prompts into the middle at 5415. In Details at 5583 the third resistance icon ended at x = 145. The fourth began at x = 266, widening a 14-column gap to 121. Labels and gauge pieces also split off. | Keep the sheet together on the left, artwork on the right and title between the shoulder buttons. Dismiss and Assign have independent centred dialogs. |
| Equip | At 5891 and 5951 some comparison numbers moved 107 columns away from others in the same column. Names, highlights and the buttons moved as the selection changed across Weapon, Body, Feet and Accessory. | Centre the rows, cursor, names and comparisons together. Keep the hint at the left and actions at the right. |
| Status | The attribute rows and character card changed alignment during the slide. Switching to Persona at 6696 reproduced the broken resistance row at 6765. | The cards, attributes and Persona sheet keep their internal spacing through both directions of the switch. |
| S.Link | During entry the list bars, card and scrollbar shifted independently. Switching from Fool to Magician moved the same card frame at x = 24 from centre to right between 7077 and 7162. The member biography pulled the lower left hint to the right. | Keep the list, card, rank, member names and hint on the left. Keep the scrollbar, portrait and biography on the right. |
| System | The list, cursor, vertical lettering and help text changed alignment as pages opened and closed. At 7447 the selection prompt was offset from the actions. | The list and actions stay on the right, with the help text on the left. |
| Calendar | At 7517 the right month control was 107 columns farther from the date grid than in 4:3. The split was visible when moving between days and months. | Centre the month controls and grid as one calendar. |
| Quest | At 7738 the three headings at x = 61, 272 and 553 used left, middle and right alignment above a centred table. Back changed alignment during the transition. | Centre the headings with the table. Back stays right. |
| Fusion Spells | The vertical divider moved between centre and right on entry and exit while the description pane stayed on the right. | The divider belongs to the description pane. The list and its hint stay left. |
| Dictionary | The divider had the same jump during the slide. The two text columns stayed on their respective sides while browsing. | Keep the divider with the right column and scrollbar throughout. |
| Config | Moving through the settings changed the width of the help line. The longer battle menu hint switched to the middle and back. | Keep every hint left, the settings table centred and the action prompts right. |
| Back to Title | At 8749 the dialog was centred but the list, highlight and help underneath had followed it into the middle. | The dialog remains independent of the System panels, including when cancelled. |

Two layout rules apply across pages.

- The scrolling Skill, Item, Persona, Equip and Status headings crossed the
  alignment thresholds during ordinary motion. One copy could jump, or pull
  a stationary prompt along with it. Each copy now follows its own centre
  across the display at the original size.
- The selection bands in Equip and the line behind the Quest headings use a
  five-column cap followed by a repeated texture column. The first pass at centring
  these tables left a 107-column gap at the left end. The cap stays at the left edge
  and only the repeated part extends to the far side, including during entry.

See G-WIDE in [Graphics bindings](graphics_bindings.md) for the game functions
and sprite sets and R-WIDE in [Renderer rules](render_rules.md) for placement
and clipping.

## Item panels

The Maestro background fills the display. Centring the whole inventory kept
the rows together but put dark letters on the dark half of the heading.
At 1×, the first column of the second colour moved by a different amount on
each page. The same divider ran through the equipment stats.

| Page | Tick in the Item replay | 4:3 split | 16:9 split | Text error with centring |
| --- | ---: | ---: | ---: | --- |
| Use | 4454 | 221 | 294 | Expendable Items was 34 columns too far right |
| Use on a party member | 4502 | 290 | 387 | Expendable Items was 10 columns too far right |
| Equip | 4700 | 386 | 515 | Weapons, Armor, etc. and the stats were 22 columns too far left |
| Key | 4973 | 386 | 515 | Special Items was 22 columns too far left |

Each page now shares a projected origin at its divider. Use follows the
animated heading as the party panel expands and contracts. Equip and Key
share a fixed divider. Each list keeps its icons, quantities, scrollbar and
description together while the pages crossfade.

The Item replay starts with the same save and Triangle press as below.
Use `--ticks 5330` and replace the subsequent inputs with
`4360D 4385X 4460X 4508O 4558D 4582D 4606U 4630U 4656R 4706D 4730D 4754U 4778S 4840D 4864X 4929R 4979D 5003L 5053L 5103R 5153R 5203R 5258O`.
U means Up. This selects a target for Medicine, backs out, scrolls the
lists, declines Discard and cycles the tabs in both directions.

At 1× the four title rectangles in the table had 1,011, 285, 654 and 674
pixels different from the 4:3 originals when centred. With the split as
origin all four matched exactly, as did the inventory rows and descriptions.
All 42 heading and tab regions sampled across 21 settled frames matched.
Both 4:3 outputs were unchanged across 156 sampled frames. The 4/20 save
also exercised the larger party. At 2× with `--widescreen --fps 60 --fps-from 4380 --frame-audit 4380 --check-timing`
the replay produced 951 extra frames with no timing differences.

## Replay

Use `p3fes-tool run --headless --card-seed data/local/cards/user-20261209 --input <pad-file> --ticks 8980 --seconds 180`.
Add `--widescreen` for the second pass. Start with `data/local/input/tartarus_entrance.txt`
and insert a second Down at 1440 for two frames to select slot 3. After the
load sequence, press Triangle at 4300. Each entry below gives an absolute
tick and a button held for two frames. For example, `4370X` means
`4370 press cross for 2 frames`. X is Cross, O is Circle, S is Square,
D is Down, L and R are Left and Right, and L1 and R1 are the shoulder buttons.

| Destination | Pad inputs |
| --- | --- |
| Skill and target | 4370X 4445X 4495O 4545D 4569O |
| Item and target | 4629D 4654X 4724X 4774O 4824D |
| Equipment inventory, Discard and Key Items | 4846R 4891D 4916S 4981D 5006X 5071R 5116X 5151O |
| Persona, Dismiss and Details | 5221D 5246X 5321D 5356S 5421D 5446X 5511X 5589R1 5635L1 5677O 5732O |
| Equip, Weapon and Body | 5797D 5822X 5897X 5957D 5985O 6040D 6065X 6125D 6147O |
| Feet and Accessory | 6202D 6227X 6287D 6309O 6364D 6389X 6449D 6471O 6526O |
| Status and Persona status | 6596D 6621X 6696R 6771L 6843O |
| S.Link list, details and member selection | 6911D 6936X 7011X 7083D 7113R1 7168L1 7223O 7288O |
| System and Calendar | 7358D 7383X 7453X 7523R 7548R1 7583O |
| Quest | 7653D 7679X 7744R 7779D 7809O |
| Fusion Spells | 7874D 7899X 7967D 7999O |
| Dictionary | 8067D 8092X 8160D 8188D 8213D 8243O |
| Config | 8308D 8333X 8401D 8425D 8449D 8473D 8497D 8521D 8545D 8570O |
| Back to Title, cancel and leave Command | 8642D 8668X 8755X 8825O 8895O |

The Quest and Fusion Spells pages opened with no unlocked entries on this
save. Their populated detail views remain unverified. Separate runs included
assigning Pixie, changing a setting and choosing Confirm, and the larger party
on 4/20 in Skill and Item.

## Checks

- An idle run followed the five headings for over 1,000 ticks each.
  Each visible copy moved by at most two game columns between ticks, including
  the wrap. No stationary button changed alignment.
- At 1×, comparing the 4:3 reference rectangles at their new positions gave
  exact pixel matches for the Skill names (88 × 82 at tick 4439), the
  resistance rows in Persona and Status (364 × 50 at 5583 and 6765), the
  Calendar control (50 × 18 at 7517) and the Quest headings (548 × 25 at 7738).
- In 119 sampled frames from the final build, both the native and displayed
  4:3 images matched the pre-change run byte for byte. The 16:9 images also
  matched the run used to check drawing positions with diagnostics enabled.
- The same replay at 2× with `--widescreen --fps 60 --fps-from 4300 --frame-audit 4300 --check-timing`
  produced 4,685 extra frames and no timing differences. Checks of 17 regions
  across the menus and dialogs put each within one native column of its 1×
  position.
