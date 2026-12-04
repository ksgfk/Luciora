file(READ "${INPUT}" bytes HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," values "${bytes}")
file(WRITE "${OUTPUT}" "${values}\n")
