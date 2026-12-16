#!/usr/bin/env bash
# import-symbols.sh — build the pinned fe7_us decomp and import its symbols.
#
# Run under WSL. End to end: submodule -> byte-exact ROM -> readelf -> the
# engine's shared importer -> symbols/. Nothing here needs root, provided the
# distro's binutils are installed (`sudo apt install build-essential
# gcc-arm-none-eabi`, as the decomp's README says; arm-none-eabi-cpp is used
# for the C files).
#
# The submodule at third_party/fe7_us is the PROVENANCE record: it pins the
# exact upstream revision whose build reproduces this project's ROM. It is not
# the build sandbox — agbcc installs INTO the decomp tree, and a Windows-side
# build over /mnt is slow, so the script maintains a WSL-side clone checked out
# to the submodule's pinned SHA and builds there (same split as EmeraldRecomp,
# KirbyAmazingMirrorRecomp and MarioKartSuperCircuitRecomp).
#
# fe7_us is mostly disassembly: asm/code.s holds ~7.5k `thumb_func_start` /
# `func_end` functions (typed STT_FUNC with sizes), and every byte from
# 0x080C57DC on is `.incbin "baserom.gba"`, so the decomp needs baserom.gba in
# its root. .text and .rodata/.data are separate output sections, so readelf's
# section table gives the code/data split; the link map is captured anyway.
#
# The gate is the built fe7_us.gba SHA-1 against game.toml [identity].sha1. A
# decomp revision that does not reproduce our exact ROM produces symbols that
# are wrong for it, so a mismatch aborts instead of importing.
#
# Usage: tools/decomp/import-symbols.sh [--force-clone]
set -euo pipefail

# ── per-project configuration ───────────────────────────────────────
DECOMP_NAME="fe7_us"
DECOMP_URL="https://github.com/Eebit/fe7_us"
AGBCC_URL="https://github.com/pret/agbcc"   # what tools/install_agbcc.sh uses
PROGRAM_ID="AE7E"
PROGRAM_NAME="Fire Emblem (USA)"
# Runtime IWRAM code copies the importer can resolve by symbol name:
# m4aSoundInit (src/m4a.c) CpuCopy32s SoundMainRam_load into
# `u8 SoundMainRam[0x400]` (STT_OBJECT, st_size 0x400).
#
# The other two copies have NO destination symbol in the decomp — their IWRAM
# addresses exist only as literal-pool constants — so they cannot be pairs and
# are reviewed [[code_copy]] entries in game.toml instead:
#   IrqInit       CpuFastSet 0x200 words: IntrMain 0x080000FC -> 0x03003950,
#                 size 0x800, then INTR_VECTOR = 0x03003950
#   func_0800427C CpuSet: ArmCodeStart..ArmCodeEnd 0x08000228..0x080009FC ->
#                 0x03002F40, size 0x7D4 (starts with a literal pool, so the
#                 entry is NOT runtime_start; seed the functions individually)
CODE_COPY_PAIRS=(
  "SoundMainRam=SoundMainRam_load:thumb"
)

# ── locations ───────────────────────────────────────────────────────
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SANDBOX="${DECOMP_SANDBOX:-$HOME/${DECOMP_NAME}-build}"
AGBCC_SRC="${AGBCC_SRC:-}"
J="${J:-4}"
IMPORTER="$REPO/gbarecomp/tools/symbol_import/import_decomp_symbols.py"
OUT="$REPO/symbols"

say() { printf '==> %s\n' "$*"; }

[ -f "$IMPORTER" ] || {
    echo "missing $IMPORTER — is the gbarecomp submodule checked out?" >&2
    exit 1
}
for tool in arm-none-eabi-as arm-none-eabi-cpp arm-none-eabi-ld \
            arm-none-eabi-objcopy readelf iconv python3 git make; do
    command -v "$tool" >/dev/null || {
        echo "missing $tool — sudo apt install build-essential gcc-arm-none-eabi" >&2
        exit 1
    }
done

# The expected identity comes from game.toml, not a second hardcoded copy.
WANT="$(sed -n '/^\[identity\]/,/^\[/{s/^sha1 *= *"\([0-9a-f]\{40\}\)".*/\1/p}' "$REPO/game.toml" | head -n1)"
[ -n "$WANT" ] || { echo "no [identity].sha1 in game.toml" >&2; exit 1; }

# The player-supplied ROM: whichever roms/*.gba matches the identity.
ROM="${FE7_ROM:-}"
if [ -z "$ROM" ]; then
    for c in "$REPO"/roms/*.gba "$REPO"/roms/*.GBA; do
        [ -f "$c" ] || continue
        if [ "$(sha1sum "$c" | cut -d' ' -f1)" = "$WANT" ]; then ROM="$c"; break; fi
    done
fi
[ -n "$ROM" ] && [ -f "$ROM" ] || {
    echo "no ROM under $REPO/roms matches game.toml identity $WANT (or set FE7_ROM)" >&2
    exit 1
}
got_rom="$(sha1sum "$ROM" | cut -d' ' -f1)"
[ "$got_rom" = "$WANT" ] || {
    echo "$ROM sha1 $got_rom != game.toml identity $WANT" >&2; exit 1; }
say "ROM $ROM sha1 OK"

# The pinned revision, read from the submodule rather than hardcoded here, so
# bumping the decomp is a submodule update and nothing else.
PINNED="$(git -C "$REPO" ls-tree HEAD "third_party/$DECOMP_NAME" | awk '{print $3}')"
[ -n "$PINNED" ] || { echo "third_party/$DECOMP_NAME is not a submodule" >&2; exit 1; }
say "pinned $DECOMP_NAME revision: $PINNED"

# ── 1. build sandbox at the pinned revision ─────────────────────────
if [ "${1:-}" = "--force-clone" ]; then rm -rf "$SANDBOX"; fi
if [ ! -d "$SANDBOX/.git" ]; then
    say "cloning $DECOMP_URL into $SANDBOX"
    git clone --quiet "$DECOMP_URL" "$SANDBOX"
fi
git -C "$SANDBOX" cat-file -e "$PINNED^{commit}" 2>/dev/null ||
    git -C "$SANDBOX" fetch --quiet origin
git -C "$SANDBOX" checkout --quiet --detach "$PINNED"
# Everything past .text is `.incbin "baserom.gba"`. Ours was sha1-verified
# against game.toml above.
cp -f "$ROM" "$SANDBOX/baserom.gba"

# ── 2. agbcc (pret/agbcc; reuse an existing install if there is one) ─
agbcc_ok() { [ -x "$1/bin/old_agbcc" ] && [ -f "$1/lib/libc.a" ] && [ -f "$1/lib/libgcc.a" ]; }
if ! agbcc_ok "$SANDBOX/tools/agbcc"; then
    if [ -z "$AGBCC_SRC" ]; then
        for c in "$HOME"/*/tools/agbcc; do
            [ "$c" = "$SANDBOX/tools/agbcc" ] && continue
            agbcc_ok "$c" && AGBCC_SRC="$c" && break
        done
    fi
    if [ -z "$AGBCC_SRC" ]; then
        say "building $AGBCC_URL (no existing install found)"
        # Build in a directory this run creates, and remove only that one.
        AGBCC_BUILD="$(mktemp -d "$HOME/agbcc-src.XXXXXX")"
        git clone --quiet "$AGBCC_URL" "$AGBCC_BUILD"
        (cd "$AGBCC_BUILD" && nice -n 10 ./build.sh >build.log 2>&1 &&
            ./install.sh "$SANDBOX" >/dev/null) || {
            tail -30 "$AGBCC_BUILD/build.log" >&2; exit 1; }
        rm -rf "$AGBCC_BUILD"
    else
        say "installing agbcc from $AGBCC_SRC"
        mkdir -p "$SANDBOX/tools/agbcc"
        cp -r "$AGBCC_SRC/." "$SANDBOX/tools/agbcc/"
    fi
fi

# ── 3. build + gate ─────────────────────────────────────────────────
cd "$SANDBOX"
say "building fe7_us.gba (make -j$J)"
nice -n 10 make -j"$J" fe7_us.gba > make.log 2>&1 || { tail -40 make.log >&2; exit 1; }

got="$(sha1sum fe7_us.gba | cut -d' ' -f1)"
if [ "$got" != "$WANT" ]; then
    echo "SHA-1 MISMATCH: built $got, expected $WANT (game.toml [identity])" >&2
    echo "This decomp revision does not reproduce our ROM; refusing to" >&2
    echo "import symbols that would be wrong for it." >&2
    exit 1
fi
say "fe7_us.gba sha1 $got OK"

# ── 4. capture + import ─────────────────────────────────────────────
mkdir -p "$OUT"
readelf -sW fe7_us.elf > "$OUT/${DECOMP_NAME}_readelf_syms.txt"
readelf -SW fe7_us.elf > "$OUT/${DECOMP_NAME}_readelf_sections.txt"
cp -f fe7_us.map "$OUT/${DECOMP_NAME}.map"
printf '%s\n' "$PINNED" > "$OUT/${DECOMP_NAME}_decomp_revision.txt"

ccargs=()
for p in "${CODE_COPY_PAIRS[@]}"; do ccargs+=(--code-copy-pair "$p"); done

say "importing $PROGRAM_ID"
python3 "$IMPORTER" \
    --id "$PROGRAM_ID" --name "$PROGRAM_NAME" \
    --syms     "$OUT/${DECOMP_NAME}_readelf_syms.txt" \
    --sections "$OUT/${DECOMP_NAME}_readelf_sections.txt" \
    --map      "$OUT/${DECOMP_NAME}.map" \
    --rom      "$ROM" \
    "${ccargs[@]}" \
    --out "$OUT"

say "done. The CMake build layers symbols/${PROGRAM_ID}_symbols.toml,"
say "imported_symbols.tsv and imported_data_symbols.tsv; reconfigure + rebuild."
