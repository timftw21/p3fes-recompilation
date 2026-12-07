# Memory cards on the host

Hand-written. `extract` and `census` never touch this file. It records the
folder model of the memory cards, the .psu format the overlay imports and
exports, and where each fact comes from. Code: `src/system/memcard.cpp`
(model, .psu, free space), `src/system/mc2.cpp` (the game's libmc2 binding),
`src/ui/overlay.cpp` (the "Memory cards" tab). Checks: `p3fes-tool run
--selftest cards`.

Every rule below is marked with how it is known. **recalled** means written
from memory of a public description with no copy at hand (nothing is
downloaded in this project); **observed** means the game's own code or this
build shows it; **chosen** is a decision of this build. A rule that matters
and is only recalled is UNVERIFIED until a real .psu or card image is read.

## The folder model

- **M-LAYOUT** In play a card is a folder: `data/user/memcards/slot1` and
  `slot2`, both made if missing and both present and formatted for libmc2.
  A save is a folder inside a card, holding its files: `icon.sys`, the icon
  models (`list.ico`, ...) and the data files. The game's path "/DIR/FILE"
  maps to `<slot>/DIR/FILE`. Headless runs keep the scratch card in
  `data/local/scratch_card/run<pid>`, made fresh and removed at the end.
  chosen. (libmc2 itself: `iop_services.md` S-MC2-*.)
- **M-CLUSTERS** A card has 8,135 allocatable 1,024-byte clusters. A
  directory takes ceil(entries / 2) with "." and ".." counted (the root
  too), a file ceil(size / 1024). libmc2's `GetInfo` free-cluster count and
  the overlay's "KB used" both use `memcard::free_clusters`. recalled
  (S-MC2-GEOMETRY), UNVERIFIED.
- **M-WRITE** libmc2 writes go through a temporary file renamed over the
  original; an import writes the whole save beside the card
  (`<card>.import`) and renames it in, so a failure leaves the card as it
  was. chosen.
- **M-CHANGED** When the overlay imports or deletes a save, the next libmc2
  command of the game sees the library's "media changed" answer once (every
  socket needs a new `GetInfo`), as it would after a card swap. chosen.
- **M-TIME** Directory entries answered by `Stat` carry a time. Headless:
  2007-01-01 00:00:00, so runs are identical. Play: the host's local time in
  the time zone of the settings. Whether the game reads it is not known (the
  save screens show the console's own time stamps on a real card); UNVERIFIED.

## icon.sys

- **M-ICON-SYS** `icon.sys` is "PS2D" at +0, the line break position of the
  title at +6 (u16, a byte offset into the title), and the title at +0xC0 as
  68 bytes of Shift-JIS, NUL-terminated. The overlay joins the two lines
  with a space and decodes with the Windows code page 932. recalled
  (PS2 save format documentation, mymc, uLaunchELF), UNVERIFIED against a
  game save; the other fields (colours, light, icon file names) are ignored.

## .psu

The format of uLaunchELF, mymc and the EMS tools: one save in one file.

- **M-PSU-ENTRY** A .psu is a sequence of 512-byte entries in the memory
  card's own directory-entry layout, little-endian: mode u16 at +0 (0x8427 a
  directory, 0x8497 a file; bit 0x20 directory, bit 0x10 file), unused u16,
  length u32 at +4, created time at +8 (8 bytes), cluster u32 at +0x10 and
  directory entry u32 at +0x14 (zero here), modified time at +0x18 (8
  bytes), attributes u32 at +0x20, zeros to +0x40, the name at +0x40 (32
  bytes, NUL-padded), zeros to +0x200. recalled (mymc ps2mc_dirent), the
  layout is UNVERIFIED.
- **M-PSU-ORDER** The first entry is the save's directory: its length is the
  number of entries that follow, ".", ".." and then one per file. Each file's
  entry is followed by its data, zero-padded to a multiple of 1,024 bytes
  counted from the start of the data. The entry's length is the file's
  exact size. recalled, UNVERIFIED.
- **M-PSU-TIME** A time is reserved byte, second, minute, hour, day, month
  and a 16-bit year (sceMcStDateTime). Export writes each file's modification
  time (UTC; the PS2 stores local time, which the game does not care about).
  Import restores them. chosen.
- **M-PSU-IMPORT** Import accepts what export writes and what the public
  tools write as far as the rules above go: it reads the directory entry's
  count, skips "." and "..", takes every entry with the file bit, and
  refuses anything else, a count above 4,096, a file above 8 MiB, a name a
  card cannot hold and any cut-short file. A name is 1 to 31 characters,
  without `/ \ : * ? " < > |`, controls, or "." and ".." (so a hostile .psu
  cannot write outside the save). Checked by the selftest with a file named
  `..\escape` and a folder named `..`. chosen.
- **M-PSU-ROUNDTRIP** Export, delete, import gives byte-identical files
  (including an empty file and one of exactly 1,024 bytes), and exporting
  the imported save gives the same .psu bytes (the selftest).

## Persona 3 carry-over

- **M-CARRY** FES's carry-over feature reads the original Persona 3's save
  as `BASLUS-21569Save%d` (`known_release` records the serial). The overlay
  lists those folders with "(Persona 3 carry-over)"; importing a .psu of
  one is the same operation as any other import. Nothing else about it is
  modelled: whether the game accepts the save depends on libmc2's answers
  and the save's own contents, which the overlay does not touch. observed
  (the serial), the rest chosen.

## Not done

- **M-RAW** Raw 8 MB card images (.ps2, with or without ECC) are not
  supported in this build. A card image holds the same saves in the
  console's own file system (superblock, FAT, clusters of 1,024 or 1,056
  bytes); importing one needs a reader of that file system, exporting one
  needs a writer, neither written.
