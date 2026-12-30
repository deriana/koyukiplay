"""Convert compiled SPIR-V binary (.spv) into a C++20 constexpr uint32_t array header."""

import pathlib
import struct
import sys


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("Usage: embed_spv.py <input.spv> <output.hpp> <symbol_name>\n")
        return 1

    in_path = pathlib.Path(sys.argv[1])
    out_path = pathlib.Path(sys.argv[2])
    symbol = sys.argv[3]

    data = in_path.read_bytes()
    if len(data) == 0 or len(data) % 4 != 0:
        sys.stderr.write(f"Invalid SPIR-V size for {in_path}: {len(data)} bytes\n")
        return 1

    words = struct.unpack(f"<{len(data) // 4}I", data)
    if words[0] != 0x07230203:
        sys.stderr.write(f"Invalid SPIR-V magic in {in_path}: 0x{words[0]:08x}\n")
        return 1

    out_path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "#pragma once",
        "",
        "#include <array>",
        "#include <cstdint>",
        "",
        "namespace koyuki::gpu::shaders {",
        "",
        f"inline constexpr std::array<uint32_t, {len(words)}> {symbol} = {{",
    ]

    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")

    lines.extend([
        "};",
        "",
        "} // namespace koyuki::gpu::shaders",
        "",
    ])

    out_path.write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
