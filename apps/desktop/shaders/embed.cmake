file(READ "${INPUT}" shader HEX)
string(REGEX REPLACE "(..)" "0x\\1," shader "${shader}")
file(WRITE "${OUTPUT}" "alignas(4) inline constexpr unsigned char ${SYMBOL}[] = {${shader}};\n")
