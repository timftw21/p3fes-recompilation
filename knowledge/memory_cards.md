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
  If the process ID has been reused, a numeric suffix keeps the previous folder intact.
  chosen. (libmc2 itself: `iop_services.md` S-MC2-*.)
- **M-CLUSTERS** A formatted card has 8,001 usable 1,024-byte clusters. A
  directory takes ceil(entries / 2) with "." and ".." counted (the root
  too), a file ceil(size / 1024). libmc2's `GetInfo` free-cluster count and
  the overlay use the same accounting. The root uses one cluster on an
  empty card. See S-MC2-ACCOUNTING in `iop_services.md`.
- **M-WRITE** Each write stages a replacement beside the card on the same
  volume. The new file's data is flushed to the disk before the rename:
  the rename could outlive a power cut that loses
  [cached data](https://learn.microsoft.com/windows/win32/fileio/file-caching).
  A file write preserves its creation time. A save import credits
  the space occupied by the previous save and finishes writing the new save
  before moving the old one. A failed rename restores the previous save or
  reports the path where its backup can be recovered. A delete moves the
  save out of the card in one step first, so a file in use by another
  program leaves the save whole. chosen.
- **M-RECOVER** The staging folder is `.p3fes-card-<process id>-<start time>-<n>`
  beside the slots; a replaced save waits in it as
  `previous/<slot>/<save>` until `new` has taken its place. When play opens
  the cards, the folders of programs that have ended are cleaned up. A folder
  that still holds `new` was cut short: its previous save goes back to the
  slot, or stays in the folder when the slot has a save of that name. The
  folder of a running program (same id and start time) is left alone. chosen.
- **M-CHANGED** Importing or deleting a save marks each socket on the affected
  slot for revalidation on its next `GetInfo`.
- **M-TIME** In play, `Stat` converts the entry's creation and modification
  times to the configured time zone. Headless runs use 2007-01-01 00:00:00.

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
  layout is documented in [PlayStation 2 Memory Card File System](https://www.ps2savetools.com/ps2memcardformat.html).
- **M-PSU-ORDER** The first entry is the save's directory: its length is the
  number of entries that follow, ".", ".." and then one per file. Each file's
  entry is followed by its data, zero-padded to a multiple of 1,024 bytes
  counted from the start of the data. The entry's length is the file's
  exact size. [EMS archive layout](https://www.ps2savetools.com/documents/ps2-save-game-format-for-ems-adapter-psu/)
- **M-PSU-TIME** A time is reserved byte, second, minute, hour, day, month
  and a 16-bit year (sceMcStDateTime), in Japan time (UTC+9) whatever zone the
  console is set to ([Time of Day](https://www.ps2savetools.com/ps2memcardformat.html);
  mymc converts the same way). Export writes the creation and modification times
  of the files and the save folder so, and import turns them back into the
  files' own times when the archive supplies valid dates.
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

- **M-CARRY** Observed in The Journey's New Game with `journey_text.txt`.
  The transfer screen reads 56 bytes at offset zero from each
  `/BASLUS-21569SaveN/BASLUS-21569SaveN` in order, with N from 0 through 15.
  It polls `GetInfo` afterward. Signalling a card change caused a second
  scan and selecting an entry read the whole file. Verified with synthetic
  saves on a scratch card. The transfer of actual progress remains unverified.
- **M-CARRY-IMPORT** Chosen. After a scan finds no complete header, the
  F1 hint opens Memory cards. Persona 3 transfer imports only matching
  save folders with a same-named data file large enough for the header.
  It accepts a .psu, an 8 MB card image, a save or card folder, or a
  loose numbered data file. The usual replacement confirmation and staged
  writes apply to slot 1. The game validates the contents and applies
  the transfer itself.

## Raw card images (.ps2)

Added 2026-12-09 (`src/system/memcard_image.cpp`; the overlay's "Import a card
image..." and "Export as a card image..."). Everything here is **recalled**
from mymc (`ps2mc.py`, `ps2mc_ecc.py`) and [PlayStation 2 Memory Card File
System](https://www.ps2savetools.com/ps2memcardformat.html), and UNVERIFIED
until an image written by PCSX2 or a console is read: no card image was at
hand. The selftest checks only that what is written reads back.

- **M-RAW-PAGES** An image is 16,384 pages of 512 bytes, each followed by 16
  spare bytes (8,650,752 bytes, PCSX2's format) or not (8,388,608). A
  cluster is two pages. The spare bytes hold the ECC of the page's four
  128-byte parts, three bytes each, then four zeros.
- **M-RAW-ECC** Per 128 bytes: column parity starts at 0x77 and is XORed with
  each byte's column mask (bit i the parity of the byte under 0x55, 0x33,
  0x0F, 0x00, 0xAA, 0xCC, 0xF0); two line parities start at 0x7F and, for
  each byte of odd parity at index i, take `~i` and `i`; the three bytes are
  the column parity, the first line parity masked to 7 bits and the second.
  128 zero bytes give 77 7F 7F, which matches the spare area of erased pages
  in card dumps as remembered.
- **M-RAW-SUPER** Page 0: "Sony PS2 Memory Card Format ", version
  "1.2.0.0" at +0x1C, page length 512 (+0x28), 2 pages a cluster (+0x2A), 16
  pages an erase block (+0x2C), 0xFF00 (+0x2E), 8,192 clusters (+0x30), the
  allocatable area's offset 41 (+0x34) and length 8,135 (+0x38), the root
  directory's cluster (+0x3C, relative to the area), the backup blocks 1023
  and 1022 (+0x40, +0x44), the indirect FAT cluster list (32 words at +0x50:
  8), the bad block list (32 words at +0xD0: -1), card type 2 (+0x150) and
  flags 0x2B (+0x151: bit 0x01 ECC, 0x08 bad blocks listed; 0x10, erased
  blocks read as zeros, is clear), as mymc writes them and PCSX2's card
  reports them. Import checks the page and cluster sizes, the cluster
  count and the area's bounds and reads whatever list of FAT clusters the
  card names; export writes this layout, with unused clusters as zeros.
- **M-RAW-BACKUP** Backup block 2 (block 1022) is erased to ones, spare bytes
  included. A console that finds it otherwise takes the last write for cut
  short and copies backup block 1 over the erase block its first word names,
  so zeros there would cost the card its superblock. Source: the format page
  and [PS2SDK's mcman](https://github.com/ps2dev/ps2sdk/blob/master/iop/memorycard/mcman/src/main.c)
  (`mcman_checkBackupBlocks`). UNVERIFIED on a console.
- **M-RAW-FAT** The FAT has a 32-bit entry per allocatable cluster (relative
  to the area): bit 31 set when in use, the next cluster in the low 31 bits,
  0xFFFFFFFF at the end of a chain, 0x7FFFFFFF when free. Entry k is word
  k % 256 of the FAT cluster that word (k / 256) % 256 of indirect cluster
  ifc[k / 65536] names. Import refuses a chain that leaves the area, passes a
  free entry, visits a cluster twice or shares it with another imported entry.
- **M-RAW-DIR** A directory is 512-byte entries in the .psu layout
  (M-PSU-ENTRY), two a cluster. The root's "." entry holds the number of
  entries; a save's count is in its entry in the root. A save's "." names the
  root's cluster and the save's index in it; ".." is mode 0xA426. An entry
  without bit 0x8000 is deleted and skipped. An empty file's cluster is
  0xFFFFFFFF.
- **M-RAW-IMPORT** Import adds every save in the root to the slot, replacing
  one of the same name once the player has confirmed it, as a .psu import does
  (M-PSU-IMPORT's name and size
  rules apply). A file in the root, a save holding a folder or a name a card
  folder cannot hold is left out and named in the message. Export writes all
  of a slot's saves, with ECC, in name order, clusters allocated in order;
  saves that need more than 8,001 clusters including the root are refused.
  The [physical allocation area](https://www.ps2savetools.com/ps2memcardformat.html)
  still spans 8,135 clusters. Its last 134 remain available as replacements.
  Import checks the root index and the two special directory entries and
  rejects duplicate save destinations before writing to a slot.
