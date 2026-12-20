#!/usr/bin/env bash
# Build and run the gift book's tests (no Qt, no Logos SDK). Needs libsodium and nlohmann_json:
# from nixpkgs by default.
set -euo pipefail
cd "$(dirname "$0")/.."
SODIUM_DEV=${SODIUM_DEV:-$(nix build --no-link --print-out-paths nixpkgs#pkgsStatic.libsodium.dev)}
SODIUM_LIB=${SODIUM_LIB:-$(nix build --no-link --print-out-paths nixpkgs#pkgsStatic.libsodium)/lib}
JSON_INC=${JSON_INC:-$(nix build --no-link --print-out-paths nixpkgs#nlohmann_json)/include}
OUT=$(mktemp -d)
g++ -O1 -g -std=c++17 -Wall -Wextra -fsanitize=address,undefined -Isrc -I"$SODIUM_DEV/include" -I"$JSON_INC" \
    test/gift_book_test.cpp src/gift_book.cpp "$SODIUM_LIB/libsodium.a" -o "$OUT/t"
"$OUT/t" "$OUT"
rm -rf "$OUT"
