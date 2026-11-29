# New star as a home

Mac is fixed. The user confirmed on 2026-10-20 that putting an empire home on a star the map just added no longer crashes. Windows now does that same grow in the reorder hook. A 2026-10-20 game logged `start planet lists 590 to 591` with the human home on the added star and reached Play. Deleting a default star is a separate crash. See `DELETE-STAR.md`. Do not turn star moves on. Do not turn add and remove off. Add and remove stay.

Read this before editing `win/galaxy.c` or `win/bind.c`. The Mac implementation is `fit_planet_lists` and `cheat_reorder_c` in `galaxy.mm`, and `find_planet_lists` in `bind.c`.

## What the player hits

The crash happens only when an empire's starting system is a star this tool created. A home on a star the galaxy already had does not crash, including a game where other new stars exist and nobody lives on them. Connected new stars and island new stars both crashed on Mac before the fix. Lanes were not the difference.

On Mac the names were also wrong: every added star was named Star. That was a separate bug. `InitializeSystem` skips `TakeStarName` when the name length is already nonzero. GenerateStars passes an empty `CPersistentName`. Mac now passes `CPersistentName("")`. The user confirmed those names are random. The crash remained until the planet-list grow below. Windows already plants an empty immortal name in `create_added_star` (`name_header` at +0, tail at +0x40). Leave that name path alone.

## The cause

`InitEmpireSystems` builds one planet list per star, then calls `ReorderPlayerLocations`. Our hook runs inside that call and can append stars and point a home at a new index. The planet lists are still the old size. The new index is one past the end.

On a random galaxy the order is:

1. Size `CPdxArray<CPdxArray<CPlanet*>>` at metadata+0x18 to the current system count.
2. Alloca one `SInitSystemState` per star. The stride is 0x1a0. This block is indexed later by empire slot, not by home system index. Empire count fits in the old size. Do not try to grow this stack block.
3. Call `ReorderPlayerLocations`. The hook adds stars here and writes home indexes.
4. `InitializeQueue` hands each empire `planet_data + homeIndex * 0x18`.

A home on an original star is inside the allocation. A home on the first added star is the next slot. The game then default-appends a planet into that slot. The read of the empty array header can succeed. The write of the count at slot+0x14 faults, because that address is past the allocation and on a read-only page.

On Mac, after the empty-name fix, the 2026-10-20 01:38 dump died in `InitializeSystem` at +3196, `str wzr, [x22, #0x14]`. x22 was a heap address, readable, not writable. Older dumps, from when the name was still the literal Star, died earlier at +3120, `ldrb [x21, #8]`, right after `AddPlanet`. That earlier fault is not the one the resize fixes. If a Windows crash is a write of the out-array count, this is the bug. If it is still the planet byte load, say so and do not paper over it with a resize.

A new star that is not anybody's home still gets a misc initializer later, through `InitializeUninitializedSystems`. Those initializers have planets, and those games finish. The new star object is good enough. The empire-home path is the one that uses the pre-sized lists.

Deleting stars does not need a shrink. Removed indexes are remapped downward, and the pre-sized list is still big enough. Adding and then deleting can put a new star's final index back inside the old size. The unsafe homes are the ones whose final index is greater than or equal to the list count.

## What Mac does now

Inside the reorder hook, after the original reorder and after `offer_start_pick` has added stars and written homes:

- Read the system count from the game.
- Read the planet-list count at `meta + planet_lists + 0x14`.
- If the system count is greater, call `SetSizeAndEmplace(meta + planet_lists, system_count)`.
- If a home index is still outside the list, put that empire back on the home it had before the picker and log `start empire N kept system M`.

The grow runs only from the random-galaxy hook. A smaller count must not be passed. On Mac, `SetSizeAndEmplace` destroys tail elements when the requested count is below the current count. An equal count stores the same count and does not destroy.

The binder looks up one symbol and one shape. The symbol is:

`__ZN9CPdxArrayIS_IP7CPlanetiEiE17SetSizeAndEmplaceIJEEEviDpRKT_`

The shape is the single call of that function inside `InitEmpireSystems` before the reorder call. The `this` pointer is `add x0, metadata, #imm`, and `w1` is loaded from the system-count word. On Cygnus 4.5.2 the checker expects the function at `0x1005d8fdc` and the immediate `0x18`. Those numbers stay in the Mac checker. A missing symbol or a second shape leaves `grow_planet_lists` null. The map still loads. Homes past the old list stay on their original stars, and add/remove still run.

The metadata pointer is x22 across the reorder call. `check_meta_register` requires `mov x22, x2` and requires that x22 is not overwritten before the call. The naked stub copies x22 into an argument before C code can reuse it. Do not read a callee-saved register from normal C and assume it is still the game's value.

`InitializeQueue` reloads the data pointer from metadata+0x20 at the use site. metadata+0x18 is the array object. +8 is the data pointer, so +0x20 from the metadata base. `SetSize` updates that field when it allocates. The game sees the new buffer. Confirm the Windows use site also reloads. A pointer copied before the hook would be the freed buffer after a grow.

Do not call `UpdateDatabaseArrays` or `GenerateGalacticMap` from the hook. `UpdateDatabaseArrays` rebuilds the system id list from the galactic database and brings back stars that were removed from the list only.

## Windows, this exe

Both installs are Cygnus v4.5.2 (9776). The notes below were read from:

`/Volumes/Storage/CrossOverSteamLibrary/steamapps/common/Stellaris/stellaris.exe`

Image base `0x140000000`. No PDB. These addresses are what the checker may expect on this file. The DLL finds them again from the log sentence and the instruction shape. A later patch has different addresses. Do not write these RVAs into the DLL.

`InitEmpireSystems` is the function that logs `Invalid star class, skipping system`. On this file it starts at RVA `0x986350`. Its arguments are `rcx` parameters, `rdx` random, `r8` metadata, `r9` partitions. The prologue copies metadata to r14:

```
mov r14, r8
mov r12, rdx
mov rdi, rcx
lea rcx, [r8 + 0x18]
mov rax, qword ptr [rip + game_state]
mov edx, dword ptr [rax + 0x59c]
call 0x14098ee00
```

`0x59c` is the system count: the system array is at +0x588 and the `CPdxArray` count field is +0x14. `0x14098ee00` is `SetSizeAndEmplace` for `CPdxArray<CPdxArray<CPlanet*>>`. It is the call before the reorder, and it is the only one of that shape. The reorder call is at `0x14098642a`, RVA of the function `0x985E00`. At that call r14 is still metadata:

```
lea rax, [r14 + 0x60]
mov r8d, dword ptr [r14 + 0x14]
mov rdx, qword ptr [r14 + 8]
mov ecx, dword ptr [rdi + 0xd0]
call ReorderPlayerLocations
```

`find_reorder` already requires that one call: homes from +8, count from +0x14, clusters from +0x60, all from the same register. On this exe that register is r14. r14 is nonvolatile, and `hooked_reorder` is a normal C function, so the compiler can reuse r14 after saving it. Copy r14 in a stub before C code runs, the way the Mac stub copies x22. Store the register the binder proved. If a future build keeps metadata in a different register, do not read r14 anyway. Leave the grow off and restore out-of-range homes.

`SetSizeAndEmplace` at `0x14098ee00` takes `rcx = array`, `edx = count`. Current count is `[rcx+0x14]`, capacity is `[rcx+0x10]`, data is `[rcx+8]`. Element stride is 0x18. When `edx` is greater than the count it allocates if the capacity is short, then default-constructs each new slot: a vtable pointer and two zero qwords. When `edx` is less than the count it calls the destructor on each tail element and then stores the smaller count. When the counts are equal it only stores the count. Call it only when the new system count is greater than the list count.

The static-galaxy function is the one the binder already calls `static_empires`, checker address `0x14097ff30`. Its second argument is metadata (`rdx`, saved to r15). The first real work is the same resize, and it runs after `hooked_static` returns into the original:

```
mov r15, rdx
lea rcx, [rdx + 0x18]
mov edx, dword ptr [game + 0x59c]
call 0x14098ee00
```

That count is the post-hook system count. A new-star home on a static galaxy is already inside the list the game is about to build. Do not grow on the static path when that shape is present. If the shape is missing, you have not proved the static path is safe: restore homes that are past the pre-hook system count before returning to the original, and log it.

The first 0x5000 bytes of `InitEmpireSystems` on this exe do not qword-load `[r14+0x20]`. The planet-list base is likely passed into `InitializeQueue` or read back from metadata there. Find that load. It has to be the live data pointer after the hook. Growing is wrong if the game cached the pointer before `ReorderPlayerLocations`.

`hooked_reorder` currently does not receive metadata. `offer_map` writes the new home indexes with no view of the planet lists. `find_reorder` computes the metadata register and then drops it on the floor after `find_system_list`. Keep that register in the bind result.

## Work to do

1. In the binder, from the `Invalid star class, skipping system` function, find the one call before reorder whose `this` is `lea rcx, [meta+imm]` and whose `edx` is the system count `[game + system_array + 0x14]`. `imm` is the planet-list offset. On this exe it is 0x18. The call target is the grow function. Require one match. Zero or two matches means the grow stays off.
2. Require the metadata register at the reorder call to be a register the stub actually copies. On this exe that is r14, and `mov r14, r8` still holds through the call. Record the offset and the function. Checker expectations for this exe: grow `0x14098ee00`, planet lists `0x18`.
3. In the reorder stub, copy that metadata register into an argument, call the original reorder, run `offer_map`, then grow. Snapshot the home indexes and the system count before `offer_map`.
4. Grow only when `system_count > list_count`. Pass `(meta + planet_lists, system_count)`. Log `start planet lists A to B`.
5. After the grow, any home index outside the list count goes back to the snapshot. Log `start empire N kept system M`. This is also the whole behavior when the shape was missing.
6. Leave `hooked_static` without a grow while its opening resize is the shape above. If that shape fails, restore out-of-range homes there too.
7. Do not shrink on deletes. Do not call `UpdateDatabaseArrays` or `GenerateGalacticMap`. Do not hardcode the RVAs in the DLL. Do not change the immortal empty name. Do not enable star moves in this change. Windows still logs `start star move stayed off` and must keep doing that.

## How to test

Quit Stellaris and install the new DLL. Then:

- Three new games with your home on a star that already existed. Those should keep working.
- Three new games with your home on a star you just added. The log should contain `start planet lists <old> to <new>`, with the new count one or more above the old count, and the galaxy should finish loading.
- One game that adds a star, deletes an earlier star, and homes on the new star. The remapped index can fall back inside the old list. It must still load.
- One static galaxy with a home on a new star. The log should not need a grow line. It must still load.
- One game that only adds stars and leaves every home on an original star. That already worked. It must still work, and it should not log a grow unless the system count actually rose and something called the resize. Calling the resize when the count grew is safe even if no home uses the new slot.

A crash that still writes past the planet list means the pointer was stale or the grow did not run. A crash on the prescripted-planet byte, before any planet is appended, is a different bug. Say which one you hit.
