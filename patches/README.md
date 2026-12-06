# Patches to the STS2 CoreCLR fork

`make coreclr` applies every `*.patch` here to `work/sts2/work/dotnet-runtime` (the
asuasu/dotnet-runtime-ounce checkout at d68097cd) before building, and skips any that are
already applied. To take one out again, reverse-apply it with `git apply --reverse` in that
checkout.

## coreclr-hostcodeheap-kaihen-staging.patch

On Switch 2 the fork's W^X "RW" address is kaiHEN staging, not an alias of the RX
memory: the RX copy changes only when the writer is released and the bytes are
published. `HostCodeHeap` (the code heap for DynamicMethod/LCG code, which STS2 never
uses) keeps its free list inside the code memory, and read it back through RX addresses
while the writes were still staged:

- `AllocMemory_NoThrow` wrote a new free block's header, then called `AllocFromFreeList`
  before releasing the writer, so it read an unpublished (zero) size and failed. The first
  DynamicMethod in a process then threw OutOfMemoryException from
  `HostCodeHeap::InitializeHeapList` (seen on the console in System.Text.Json's
  generated "FarmGetter"). Later ones happened to work, apparently because the next
  kaiHEN mapping reused the same pages, which still held the header the failed attempt
  had published.
- `AddToFreeList` and `FreeMemForCode` read the inserted block's size and next pointer
  through RX right after writing them through RW. They now read the RW copy.

## coreclr-rwblock-exact-release.patch

The fatal "The RW block to unmap was not found", seen when several threads JIT at once.

`ExecutableAllocator::MapRW` registers an RW block (refcounted) for each writer, reusing a
block that already covers the requested RX range, or adding a new granule-aligned one.
`UnmapRW(pRW)` released the first block in the list whose RW range contained the address.
On Linux every RW block is a separate mapping with its own addresses, so that is exact. On
Switch 2 the RW address is kaiHEN staging at a fixed offset from the RX address, so blocks
that overlap in RX also overlap in RW, and the search can hit another writer's block:

1. Writer 1 maps a range in granule 0: new block A = granule 0.
2. Writer 2 maps a range crossing into granule 1: not inside A, so new block B = granules
   0-1, put at the head of the list.
3. Writer 3 maps a range in granule 1: B covers it, so B's refcount becomes 2.
4. Writers 1 and 2 finish. Both addresses are in B, which is found first: B drops to 0
   and is removed and published while writer 3 is still writing.
5. Writer 3 finishes. Its address is in granule 1, which no block covers now: fatal.

The same confusion can also publish a block too early or leave a writer's bytes
unpublished. Now `ExecutableWriterHolder` keeps the block `MapRW` used (`m_mapping`) and
`UnmapRW` releases exactly that block (and publishes it, as before, when other writers
still hold it). Non-Switch builds are unchanged.

## coreclr-interleaved-backout-kaihen.patch

The fix for the silent crash when several threads JIT at once ("The RW block to unmap was not
found" in traced runs, a plain process kill otherwise).

Interleaved stub heaps (precodes, call counting stubs) keep each code page's data page right
after it, at `code + GetStubCodePageSize()`. On Switch 2 that page lies inside the kaiHEN code
mapping, so in-process it is read-only; every write to it must go through an
`ExecutableWriterHolder`. The fork already does that for precode and call-counting data, but not
in `UnlockedLoaderHeap::UnlockedBackoutMem`, which zeroes the data page with a direct `memset`.

Backouts happen when `DynamicMethodTable::AddMethodsToList` races: two threads find a module's
free DynamicMethod list empty at the same time, both allocate a `MethodDescChunk` with temporary
entry points (precodes), and the loser's `AllocMemTracker` backs its allocation out. That direct
`memset` then faults on the read-only page, and since homebrew has no exception handler the
process dies with no message. It happens the first time two threads make DynamicMethods for a
module (reflection invoke stubs are DynamicMethods, so plain `MethodInfo.Invoke` or generic
instantiation from several threads hits it too), and again each time a chunk runs out.

The patch writes the zeroes through an `ExecutableWriterHolderNoLog` on `TARGET_SWITCH2`, both in
`UnlockedBackoutMem` and in the DEBUG-only `0xcc` fill in `InsertFreeBlock`. The HelloSwitch2
steps "first 2", "mix 3", "JIT stress 4a-*/4b-4e" and "JIT stress 5" (8 threads, repeated rounds
on fresh modules, past several chunk refills) all died before it.

The diagnostic patches used to find this (serialize-writers, zz-race-diag) are retired to
work/retired-patches/.

## coreclr-accept-x64-il-assemblies.patch

Stardew Valley's macOS build runs under Rosetta, so its own assemblies ("Stardew Valley.dll",
MonoGame.Framework, xTile, Lidgren, BmFont, StardewValley.GameData, Steamworks.NET) are IL-only
with the x64 platform target: PE32+ with machine AMD64, no ReadyToRun code. CoreCLR on arm64
refused them ("The assembly architecture is not compatible with the current process
architecture", CLR_E_BIND_ARCHITECTURE_MISMATCH). On `TARGET_SWITCH2` arm64 the binder's
`IsValidArchitecture` also accepts peAMD64, and `ValidatePEFileMachineType` accepts IL-only AMD64
images. Images with x64 native or ReadyToRun code are still refused by the image loader.

## smapi/

Not runtime patches: `make smapi-source` applies `patches/smapi/*.patch` to the SMAPI
checkout in `work/smapi` (tag 4.5.2; an older checkout there is kept as `work/smapi-<version>`). `switch2.patch` makes SMAPI use rooted paths for the
game folder, and decode mod PNGs with the managed StbImageSharp inside the game's MonoGame
(there is no native SkiaSharp on the console), timing the decoding in native.log.
