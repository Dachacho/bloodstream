#!/bin/bash
# Copy non-system dylibs linked by Bloodstream.app into Contents/Frameworks,
# rewrite all install names/references to bundle-relative @loader_path paths,
# and ad-hoc sign the bundled libraries and app. Safe to run repeatedly.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
APP="$ROOT/Bloodstream.app"
CONTENTS="$APP/Contents"
MACOS="$CONTENTS/MacOS"
FRAMEWORKS="$CONTENTS/Frameworks"

if [ ! -d "$MACOS" ]; then
  echo "error: $MACOS not found; build Bloodstream.app first" >&2
  exit 1
fi

mkdir -p "$FRAMEWORKS"

TMPDIR_BUNDLE="$(mktemp -d "${TMPDIR:-/tmp}/bloodstream-bundle.XXXXXX")"
trap 'rm -rf "$TMPDIR_BUNDLE"' EXIT
COPIED="$TMPDIR_BUNDLE/copied.tsv"
SEEN="$TMPDIR_BUNDLE/seen.txt"
: > "$COPIED"
: > "$SEEN"

QUEUE=()

enqueue() {
  local candidate="$1"
  if grep -Fxq -- "$candidate" "$SEEN"; then
    return 0
  fi
  printf '%s\n' "$candidate" >> "$SEEN"
  QUEUE+=("$candidate")
}

is_macho() {
  file -b "$1" 2>/dev/null | grep -q 'Mach-O'
}

is_system_path() {
  case "$1" in
    /usr/lib/*|/usr/bin/*|/System/*|/Library/Apple/*) return 0 ;;
    *) return 1 ;;
  esac
}

canonical_file() {
  local p="$1"
  local d
  d="$(cd "$(dirname "$p")" && pwd -P)"
  printf '%s/%s\n' "$d" "$(basename "$p")"
}

get_install_id() {
  local file="$1"
  otool -D "$file" 2>/dev/null | awk 'NR==2 { sub(/^[ \t]+/, ""); print; exit }' || true
}

list_deps() {
  local file="$1"
  otool -L "$file" | awk '
    NR > 1 {
      sub(/^[ \t]+/, "")
      sub(/ \(.*/, "")
      if (length($0) > 0) print
    }
  '
}

get_rpaths() {
  local file="$1"
  otool -l "$file" | awk '
    /LC_RPATH/ { in_rpath = 1; next }
    in_rpath && /^[ \t]*path / {
      sub(/^[ \t]*path /, "")
      sub(/ \(offset.*/, "")
      print
      in_rpath = 0
    }
  '
}

run_install_name_tool() {
  local output
  if ! output="$(install_name_tool "$@" 2>&1)"; then
    printf '%s\n' "$output" >&2
    return 1
  fi
}

resolve_ref() {
  local referencing="$1"
  local ref="$2"
  local refdir
  refdir="$(cd "$(dirname "$referencing")" && pwd -P)"
  local expanded suffix rp base mapped orig_dir ref_id
  local base_dirs=("$refdir")

  if uses_framework_layout "$referencing"; then
    mapped="$(awk -F '\t' -v n="$(basename "$referencing")" '$1 == n { print $2; exit }' "$COPIED")"
    if [ -n "$mapped" ]; then
      orig_dir="$(dirname "$mapped")"
      if [ "$orig_dir" != "$refdir" ] && [ -d "$orig_dir" ]; then
        base_dirs+=("$orig_dir")
      fi
    fi
    ref_id="$(get_install_id "$referencing" || true)"
    case "$ref_id" in
      /*)
        orig_dir="$(dirname "$ref_id")"
        if [ "$orig_dir" != "$refdir" ] && [ -d "$orig_dir" ]; then
          base_dirs+=("$orig_dir")
        fi
        ;;
    esac
  fi

  case "$ref" in
    @loader_path/*)
      printf '%s/%s\n' "$refdir" "${ref#@loader_path/}"
      return 0
      ;;
    @executable_path/*)
      printf '%s/%s\n' "$MACOS" "${ref#@executable_path/}"
      return 0
      ;;
    @rpath/*)
      suffix="${ref#@rpath/}"
      while IFS= read -r rp; do
        [ -n "$rp" ] || continue
        for base in "${base_dirs[@]}"; do
          expanded="$rp"
          expanded="${expanded//@loader_path/$base}"
          expanded="${expanded//@executable_path/$MACOS}"
          case "$expanded" in
            /*) ;;
            *) expanded="$base/$expanded" ;;
          esac
          if [ -e "$expanded/$suffix" ]; then
            printf '%s\n' "$expanded/$suffix"
            return 0
          fi
        done
      done < <(get_rpaths "$referencing")
      for base in "${base_dirs[@]}"; do
        if [ -e "$base/$suffix" ]; then
          printf '%s\n' "$base/$suffix"
          return 0
        fi
      done
      return 1
      ;;
    /*)
      printf '%s\n' "$ref"
      return 0
      ;;
    *)
      printf '%s/%s\n' "$refdir" "$ref"
      return 0
      ;;
  esac
}

copy_dep() {
  local source="$1"
  local dest="$2"
  local name
  name="$(basename "$dest")"
  local source_canon dest_canon

  source_canon="$(canonical_file "$source")"
  dest_canon="$(canonical_file "$dest")"

  if grep -Fq -- "$name"$'\t' "$COPIED"; then
    local recorded
    recorded="$(awk -F '\t' -v n="$name" '$1 == n { print $2; exit }' "$COPIED")"
    if [ "$recorded" != "$source_canon" ]; then
      echo "error: dylib basename collision for $name ($recorded vs $source_canon)" >&2
      exit 1
    fi
    return 0
  fi

  if [ ! -e "$dest" ] || [ "$source_canon" != "$dest_canon" ]; then
    if [ ! -e "$source" ]; then
      echo "error: missing dylib dependency $source" >&2
      exit 1
    fi
    cp -L "$source" "$dest"
    chmod u+w "$dest"
    echo "bundled $name"
  fi
  printf '%s\t%s\n' "$name" "$source_canon" >> "$COPIED"
}

uses_framework_layout() {
  case "$1" in
    "$FRAMEWORKS"/*) return 0 ;;
    *) return 1 ;;
  esac
}

# Start from every Mach-O executable in MacOS (including bloodstream-player).
for file in "$MACOS"/*; do
  [ -f "$file" ] || continue
  if is_macho "$file"; then
    enqueue "$file"
  fi
done

index=0
while [ "$index" -lt "${#QUEUE[@]}" ]; do
  file="${QUEUE[$index]}"
  index=$((index + 1))
  echo "processing ${file#$ROOT/}"

  install_id="$(get_install_id "$file" || true)"
  deps=()
  while IFS= read -r dep; do
    [ -n "$dep" ] || continue
    if [ -n "$install_id" ] && [ "$dep" = "$install_id" ]; then
      continue
    fi
    deps+=("$dep")
  done < <(list_deps "$file")

  is_framework_member=0
  if uses_framework_layout "$file"; then
    is_framework_member=1
  fi

  if [ "${#deps[@]}" -gt 0 ]; then
    for dep in "${deps[@]}"; do
      if is_system_path "$dep"; then
        continue
      fi
      resolved="$(resolve_ref "$file" "$dep")" || {
        echo "error: cannot resolve dependency $dep referenced by $file" >&2
        exit 1
      }
      if is_system_path "$resolved"; then
        continue
      fi
      if [ ! -e "$resolved" ]; then
        echo "error: dependency $dep ($resolved) referenced by $file does not exist" >&2
        exit 1
      fi

      name="$(basename "$resolved")"
      dest="$FRAMEWORKS/$name"
      copy_dep "$resolved" "$dest"
      enqueue "$dest"

      if [ "$is_framework_member" -eq 1 ]; then
        new_ref="@loader_path/$name"
      else
        new_ref="@loader_path/../Frameworks/$name"
      fi
      if [ "$dep" != "$new_ref" ]; then
        run_install_name_tool -change "$dep" "$new_ref" "$file"
      fi
    done
  fi

  if [ "$is_framework_member" -eq 1 ]; then
    new_id="@loader_path/$(basename "$file")"
    if [ "$install_id" != "$new_id" ]; then
      run_install_name_tool -id "$new_id" "$file"
    fi
  fi

  while IFS= read -r rpath; do
    [ -n "$rpath" ] || continue
    case "$rpath" in
      /opt/homebrew/*|/usr/local/*|*/Cellar/*)
        run_install_name_tool -delete_rpath "$rpath" "$file" || true
        ;;
    esac
  done < <(get_rpaths "$file")
done

# Verify no package-manager paths remain in any executable or bundled dylib.
check_list=()
for file in "$MACOS"/*; do
  [ -f "$file" ] || continue
  if is_macho "$file"; then
    check_list+=("$file")
  fi
done
for file in "$FRAMEWORKS"/*.dylib; do
  [ -e "$file" ] || continue
  if is_macho "$file"; then
    check_list+=("$file")
  fi
done

failed=0
for file in "${check_list[@]}"; do
  if otool -L "$file" | grep -Eq '/opt/homebrew|/usr/local'; then
    echo "error: unbundled path remains in $file" >&2
    otool -L "$file" | grep -E '/opt/homebrew|/usr/local' >&2
    failed=1
  fi
  if otool -l "$file" | grep -Eq 'path /opt/homebrew|path /usr/local'; then
    echo "error: unbundled LC_RPATH remains in $file" >&2
    otool -l "$file" | grep -E 'path /opt/homebrew|path /usr/local' >&2
    failed=1
  fi
done
if [ "$failed" -ne 0 ]; then
  exit 1
fi

run_codesign() {
  local output
  if ! output="$(codesign --force --sign - "$1" 2>&1)"; then
    printf '%s\n' "$output" >&2
    return 1
  fi
}

# Ad-hoc sign each modified executable and bundled dylib, then the app bundle.
for file in "$MACOS"/*; do
  [ -f "$file" ] || continue
  if is_macho "$file"; then
    run_codesign "$file"
  fi
done
for file in "$FRAMEWORKS"/*.dylib; do
  [ -e "$file" ] || continue
  run_codesign "$file"
done
run_codesign "$APP"
codesign --verify --deep --strict "$APP"

echo "bundle complete: $(find "$FRAMEWORKS" -maxdepth 1 -name '*.dylib' | wc -l | tr -d ' ') dylibs in Frameworks"
