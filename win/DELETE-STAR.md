# Deleting a default star

Read this before editing the delete path. Windows lives in `win/galaxy.c` and `win/bind.c`. Mac lives in `galaxy.mm` and `bind.c`. Mac still splices neighbor ids in `unlink_neighbors`. That splice is not this crash, and the Mac guard does not change it. Do not guess the Mac neighbor offset `0x1168` on Windows.

## What the player hits

Remove a star the galaxy already generated, press Play, and Stellaris dies during galaxy setup on a worker thread. The editor itself has already returned. The log has `start star delete N` and then nothing.

Two dumps on Cygnus v4.5.2, both with image base `0x7FF6A24B0000`:

- `stellaris_20261020_024442` and `024247` read address `0x59C`. RIP RVA `0xA55DD0`. The removed id was 347.
- `stellaris_20261020_033004` read address `0x5BC`. RIP RVA `0xA53EC2`. The removed id was 36. `rdi` was 36 and `r14` was `36 * 8`. That run already logged `start star delete guard 3`, so the lane patches below were in place and the game got past them.

A home on a new star is a different crash. See `NEW-STAR-HOME.md`. Do not shrink planet lists to fix a delete.

## The cause

`delete_star` drops both directions of each hyperlane, nulls the galactic-database slot, sets the high bit of the object id, and splices that id out of the system `CPdxArray`. The id is not renumbered. On a fresh galaxy the list index and the galactic id are the same number, so removing 36 or 347 leaves a gap at that id.

After the reorder hook returns, the filler at RVA `0xA537B0` builds a pointer array indexed by galactic id:

1. Allocate `new_system_count * 8` and zero it.
2. For each id still in the system list, look it up in the galactic database.
3. If the lookup matches, store the object at `array[object_id]`, not at the list index.

The removed id is never visited, so its slot stays null. The array count is the new system count. A deleted id below that count is still in range. The dump of the second crash showed slot 35 and slot 37 live and slot 36 null, with count `0x24D` (589).

Hiding the database slot is not what makes the hole. If the id stayed in the system list but the slot was null or the id was masked, the filler's lookup fails and it stores the fallback object at the fallback's own id. `array[deleted_id]` is still null. The star has to remain a normal database object and stay in the system list for the filler to write that slot. That is not a delete.

Leaving the id in the list keeps the star in the galaxy. Swapping it with the last id would mean rewriting every lane, home, and database slot. Do not do that from this hook. `UpdateDatabaseArrays` rebuilds the system list from the database and brings removed stars back. Do not call it, and do not call `GenerateGalacticMap`.

## What the walk does with the null

Two shapes in this generation pass assume every id in the array is a live `CGalacticObject`.

The lane checks load a pointer with a scaled index and then read the hyperlane count. The hyperlane `CPdxArray` is at object `+0x588`, so the count is at `+0x59C`. A count of zero already jumps to the loop step. A null must take that same jump. The continue path does not read the compare flags. On this exe there are three, and only three, where the instruction before the compare is `mov reg, [base+index*8]` and the next instruction is a short `jz`:

| Preferred address | Register | Patched length | Zero-lane landing |
| --- | --- | --- | --- |
| `0x140A539D8` | rdx | 9 | `0x140A53A3A` |
| `0x140A543BC` | r8 | 10 | `0x140A5440B` |
| `0x140A55DD0` | r8 | 10 | `0x140A55E20` |

`0xA55DD0` is the worker the first dump hit. `0xA539D8` is the filler's own loop after the fill, and it would fault next if only the worker were patched. `0xA543BC` is the same shape in the other job. Patching any other `cmp dword [reg+0x59C], 0` is wrong. Those loads are not from an id-indexed pointer array. More than four strict matches means the shape is no longer unique: `hole_count` stays 0 and deletes stay off.

The matrix walk is the second dump. It loads the object, then compares a dword at `+0x5BC`. The branch that fires when the field is nonzero still reads `[object+8]` and clears an output slot. The other branch does more work and also reads the object. A null cannot take either one. The safe landing is the loop step after that clear, `inc edi` at `0x140A53FA8`. `edi` is the index and `rsi` is the output base. For a hole, the index is the missing id, so the stub writes a zero qword at `output[index]` and then steps. The site on this exe is `0x140A53EC2`, register r13, patched length 14. The nonzero landing is `0x140A53F97`. The zero-field landing is `0x140A53ED0`. The binder requires the 17 bytes at the nonzero landing to be the clear of `[rsi+rax*8]`. One match. A miss leaves `slot_count` at 0.

## What Windows does now

`find_lane_holes` and `find_null_slots` scan `.text` at launch. A miss does not fail the bind. `set_reason` stays `ok` and the editor still opens.

Each site is 9, 10, or 14 bytes. That is too short for a 14-byte absolute jump, and the trampoline page can land more than 2GB away, so a 5-byte `E9` would not reach it. The stubs are written to a separate page allocated within 0x70000000 of the site, then the page is made executable, then each site becomes `E9 rel32` plus nops. If a patch fails, the sites already written are restored and the page is freed.

The lane stub is `test reg, reg`, jump to the zero-lane landing if the pointer is null, then the original compare, then the same landing if the count is zero, else jump to the instruction after the short `jz`. The slot stub jumps to its compare when the pointer is live. When it is null, it clears the output slot and jumps to the loop step.

`g_holes_on` is set only when every lane site and the slot site patched. The log line is `start star delete guard 4` (3 + 1). If either finder misses, or the near page cannot be allocated, the log is `start star delete guard stayed off` and `doomed_count` is cleared. The game keeps the star. That is the failure mode. Do not delete anyway.

When the guard is on, `delete_star` is unchanged: drop the lanes, null the database slot, mask the id, splice the system list. Those are what make the star gone. The patches are what make the hole legal.

The checker expectations for this exe live in `startmap_bind`'s `STARTMAP_BINDCHECK` main. They are not compiled into the DLL. Preferred image base `0x140000000`.

## What to leave alone

- Star moves stay off. The log keeps saying `start star move stayed off`.
- Do not shrink planet lists on a delete.
- Do not call `0x215210` or `0x26C6A0`.
- Do not put `CreateThread` or `LoadLibrary` back in `version.dll` `DllMain`.
- Do not hardcode `0xA55DD0`, `0xA53EC2`, or `0x1168` in the DLL.
- The empty immortal name path stays as it is.

## How to test

Quit Stellaris and install the DLL. Then:

- One new game that deletes one original star and presses Play. The log should contain `start star delete guard 4` and `start star delete N`, and the galaxy should finish loading.
- One new game that deletes nothing. It should still load, and the guard line is still written at startup.
- One new game that adds a star and homes on it. That is the planet-list path, not this one. It should still log `start planet lists`.
- If Play dies again, the faulting RVA is the next consumer of the same null. Say which field it read. Do not turn the delete back on by ignoring a missed signature.

## What Mac does

Same hole, clang shapes. The hyperlane count is not at `+0x59C`. The hyperlane `CPdxArray` on this binary is at object `+0x580`, and the count word is the proved `CPdxArray` displacement `+0x14`, so the load is `[object+0x594]`. The matrix field is not assumed to be `+0x5BC`. The clear proves which field it is. On this binary that load is `[object+0x5B4]`. Neither number is written into the dylib. The finder is given the recovered hyperlane count displacement and the recovered object id.

A lane hit is an indexed `ldr x` (scaled `lsl #3`, `uxtw #3`, or pre-scaled `lsl #0`), the next instruction a 32-bit load of the count word from that object, and the next a 32-bit `cbz`/`cbnz` of that word. The zero landing is the branch target for `cbz`, or the instruction after the branch for `cbnz`. The live path resumes at the count load. Patch the index load only.

A slot hit is the same index load in `lsl #3` or `uxtw #3` form, then a 32-bit load of some other positive field, then a 32-bit `cbz`/`cbnz` of that word. One landing is the clear: load the object id, `and` with `0xffffff`, then either `str xzr` or a plain `ldr` of a sentinel plus `str` of that register, scaled by the masked id, then `add` of the index register by 1. The other landing must read the object within 40 instructions before writing that register. A null takes neither of the game's branches. The stub copies the sentinel load (Mac does not store an immediate 0 here) and writes `output[index]`, then branches to the `add`. The index is the missing id.

On this binary the strict scan is three sites, and only three. Checker expectations live in the Mac `STARTMAP_BINDCHECK` main. They are not compiled into the dylib.

| Site | Object | Zero or step landing | Live resume |
| --- | --- | --- | --- |
| `0x100577018` | x8 | `0x100577008` | `0x10057701c` |
| `0x100578128` | x1 | `0x100578114` | `0x10057812c` |
| `0x1005777f8` | x24, index x25, output x19 | step `0x1005777e8` | `0x1005777fc` |

`0x100577018` is inside `BuildHyperlaneDistances`. The index is already a byte offset (`lsl #0`). `0x100578128` is the worker `operator()`. Clang kept that as one function. MSVC split a second copy, which is why Windows logs `start star delete guard 4` and Mac logs `start star delete guard 3`. `0x1005777f8` is inside `CreateDistanceToBypassCache`. The sentinel is `ldr x10, [x28]`.

Do not patch the `madd` plus `ldr` of a `0x18`-stride record that then loads `+0x594`. Those are AStar node walks. They compare against a live source object and are not this id-indexed pointer array. On this binary they sit at `0x1005787a4`, `0x100b308d8`, `0x100b31024`, `0x100b35bf0`, `0x10192160c`, and `0x101bda680`.

More than four strict lane matches, or a missing clear, leaves that count at 0. The bind still returns ok. `startmap_arm_delete_guard` allocates one page within 64MB of the first site (`b` reaches ±128MB; `cbz` does not, so the stub branches locally and then uses `b`). It patches each site with a 4-byte `b`. If a patch fails, the sites already written are restored and the page is freed. `g_holes_on` is set only when every lane site and the slot site patched. Otherwise the log is `start star delete guard stayed off` and `star_deletes` is cleared. The game keeps the star.

`delete_listed_star` is unchanged when the guard is on. Do not hardcode these VAs, `0x5B4`, or `0x1168` in the dylib. Do not shrink planet lists. Do not call `UpdateDatabaseArrays` or `GenerateGalacticMap`.

Mac test, after quitting Stellaris: `python3 mac/install.py --build-only`. Then one new game that deletes one original star and presses Play. The log should contain `start star delete guard 3` and `start star delete N`, and the galaxy should finish loading. One new game that deletes nothing should still load. The guard line is written at startup either way.
