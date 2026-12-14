#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../Telegram/SourceFiles"
out="$(mktemp -d)"
trap 'rm -f "$out/jetton" "$out/teledex" && rmdir "$out"' EXIT
check() {
  "${CXX:-g++}" -std=c++20 -I. "gram/tests/$2.cpp" gram/gram_cell.cpp "wallet/$3.cpp" -o "$out/$1"
  "$out/$1"
}
check jetton jetton_transfer_check wallet_swap_payloads
check teledex teledex_payloads_check wallet_swap_teledex
