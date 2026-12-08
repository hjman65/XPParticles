#!/bin/sh
# Validates the GLSL shaders embedded in src/renderer.cpp with Khronos'
# reference compiler (glslang), since X-Plane only compiles them at runtime.
# Usage: tools/check_shaders.sh [path-to-glslang]
set -e
GLSLANG=${1:-glslang}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

OUT="$OUT" perl -e '
    local $/;
    my $src = <STDIN>;
    my @m = $src =~ /R"GLSL\(\n(.*?)\)GLSL"/sg;
    die "expected 2 shaders, found " . scalar(@m) . "\n" unless @m == 2;
    for my $p (["rain.vert", $m[0]], ["rain.frag", $m[1]]) {
        open(my $fh, ">", "$ENV{OUT}/$p->[0]") or die "$!\n";
        print $fh $p->[1];
        close $fh;
    }
' < "$ROOT/src/renderer.cpp"

"$GLSLANG" "$OUT/rain.vert"
"$GLSLANG" "$OUT/rain.frag"
"$GLSLANG" -l "$OUT/rain.vert" "$OUT/rain.frag"
echo "Shaders OK"
