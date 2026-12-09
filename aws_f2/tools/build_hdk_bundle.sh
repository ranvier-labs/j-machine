#!/usr/bin/env bash
set -euo pipefail

output="$1"
shift
staging="$(mktemp -d)"
trap 'rm -rf "${staging}"' EXIT

root="${staging}/cl_j_machine"
mkdir -p "${root}"

while (( "$#" )); do
  destination="$1"
  source="$2"
  shift 2
  mkdir -p "${root}/$(dirname "${destination}")"
  cp "${source}" "${root}/${destination}"
done

# Normalize timestamps across all staged entries for reproducible archives.
find "${root}" -exec touch -t 202001010000.00 {} +

if tar --version 2>/dev/null | grep -qi 'gnu'; then
  tar --sort=name \
      --mtime='UTC 2020-01-01' \
      --owner=0 \
      --group=0 \
      --numeric-owner \
      -cf "${output}" \
      -C "${staging}" \
      cl_j_machine
else
  # macOS / BSD tar deterministic archive creation: sorted file list,
  # normalized uid/gid/uname/gname, no macOS extended attributes.
  manifest="${staging}/.manifest"
  (cd "${staging}" && LC_ALL=C find cl_j_machine -print | LC_ALL=C sort) > "${manifest}"
  COPYFILE_DISABLE=1 tar \
      --uid 0 \
      --gid 0 \
      --uname "" \
      --gname "" \
      --no-xattrs \
      -n \
      -cf "${output}" \
      -C "${staging}" \
      -T "${manifest}"
fi
