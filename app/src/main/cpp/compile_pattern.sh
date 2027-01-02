#!/bin/sh
# Compiles the pattern shaders into pattern_pass_spv.hpp. Needs glslangValidator.
set -e
cd "$(dirname "$0")"
{
    printf '#pragma once\n\n// Made by compile_pattern.sh.\n\n#include <cstdint>\n\nnamespace lsfg_android {\n'
    for name in pattern_look pattern_take pattern_put scroll_small scroll_vote scroll_match; do
        glslangValidator -V --target-env vulkan1.1 -o "/tmp/$name.spv" "$name.comp" >&2
        printf '\nalignas(4) static constexpr uint32_t k%sSpv[] = {\n' "$(printf %s "$name" | sed 's/^./\U&/;s/_\(.\)/\U\1/')"
        od -An -v -tx4 "/tmp/$name.spv" | sed 's/  *\([0-9a-f]\{8\}\)/ 0x\1u,/g;s/^/   /'
        printf '};\n'
    done
    printf '\n} // namespace lsfg_android\n'
} > pattern_pass_spv.hpp
