# libdos by Zac Walker
#
# demu's command line, as ctest runs it: what the tool itself does, which the libraries' suites do not reach. --cc and
# what it writes, its map and a refusal; --ccbench; the debugger's --info, --disasm, --run and --bench; the runner's
# tail, console, exit code, environment, confinement to its drive, and LIB; and boot mode, on boot sectors of the
# test's own. The DOS programs are tests/dos's and examples', compiled here by demu.
#
#   cmake -DDEMU=<demu> -DWORK=<scratch folder> -DSOURCE=<the repository> -P demu-test.cmake

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/sub")
file(WRITE "${WORK}/nothing" "")
set(dos "${SOURCE}/tests/dos")

# Runs demu in WORK with ARGN and nothing on its standard input, and fails unless it exits with expected; what it
# wrote is left in output and errors. An argument with a semicolon in it cannot pass through ARGN.
function(demu expected)
    execute_process(COMMAND "${DEMU}" ${ARGN} WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/nothing" TIMEOUT 120
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(NOT result STREQUAL "${expected}")
        message(FATAL_ERROR "demu ${ARGN} exited ${result}, not ${expected}:\n${output}${errors}")
    endif()
    set(output "${output}" PARENT_SCOPE)
    set(errors "${errors}" PARENT_SCOPE)
endfunction()

# Fails unless text is in what demu last wrote to stream: output or errors.
function(expect stream text)
    string(FIND "${${stream}}" "${text}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "No \"${text}\" in demu's ${stream}:\n${${stream}}")
    endif()
endfunction()

# Fails if text is in what demu last wrote to stream.
function(refuse stream text)
    string(FIND "${${stream}}" "${text}" at)
    if(NOT at EQUAL -1)
        message(FATAL_ERROR "\"${text}\" should not be in demu's ${stream}:\n${${stream}}")
    endif()
endfunction()

function(same original copy)
    file(READ "${original}" before HEX)
    file(READ "${copy}" after HEX)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "${copy} is not the same as ${original}")
    endif()
endfunction()

# ---- The usage -------------------------------------------------------------------------------------------------------

demu(1)
expect(output "demu - DOS program runner, debugger and C compiler (libdos)")
expect(output "Running a program:")
expect(output "Boot mode:")
demu(1 --bogus)
expect(output "Running a program:")

# ---- --cc and --ccbench ----------------------------------------------------------------------------------------------

demu(0 --cc "${SOURCE}/examples/hello/hello.c" -o "${WORK}/HELLO.COM")
expect(output "hello.c: ")
expect(output "Wrote ${WORK}/HELLO.COM")
foreach(program kid environ screen waits)
    string(TOUPPER "${program}" name)
    demu(0 --cc "${dos}/${program}.c" -o "${WORK}/${name}.COM")
endforeach()
# An -o that names an .EXE makes an MZ executable. The bytes are read as hex: text from a binary file is not reliable.
demu(0 --cc "${dos}/small.c" -o "${WORK}/SMALL.EXE")
file(READ "${WORK}/SMALL.EXE" head LIMIT 2 HEX)
if(NOT head STREQUAL "4d5a") # MZ
    message(FATAL_ERROR "SMALL.EXE is not an MZ executable")
endif()

# The map lists what each function cost, and a function nothing reaches is not in the program.
demu(0 --cc "${dos}/calls.c" --map -o "${WORK}/CALLS.COM")
expect(output " functions, ")
expect(output "h  fib\n")
refuse(output "never_called")

# A refusal names the file and the line, on stderr, and writes nothing.
file(WRITE "${WORK}/refused.c" "int main(void)\n{\n\tdouble d = 2;\n\treturn (int)d;\n}\n")
demu(1 --cc "${WORK}/refused.c" -o "${WORK}/REFUSED.COM")
expect(errors "refused.c(3,")
if(EXISTS "${WORK}/REFUSED.COM")
    message(FATAL_ERROR "A program ddc refused was written")
endif()
demu(1 --cc "${dos}/kid.c" --cpu 286)
expect(output "--cpu is 8086 or 386, not 286")
demu(1 --cc)
expect(output "No C source to compile")
demu(1 --ccbench "${dos}/kid.c" --map)
expect(output "Unknown option --map")

# --ccbench runs the program to its end and says what it took.
demu(0 --ccbench "${SOURCE}/examples/bench/bench.c")
if(NOT output MATCHES "exit code [0-9]+, [0-9]+ instructions, [0-9]+ cycles")
    message(FATAL_ERROR "--ccbench said:\n${output}")
endif()

# ---- The debugger ----------------------------------------------------------------------------------------------------

demu(0 --info "${WORK}/HELLO.COM")
expect(output "  format             COM (loaded at PSP:0100)")
demu(0 --info "${WORK}/SMALL.EXE")
expect(output "  format             MZ executable")
expect(output "  entry point        CS:IP ")
demu(1 --info "${WORK}/MISSING.COM")
expect(output "Cannot read ${WORK}/MISSING.COM")
# Headers that say more than the file holds: one cut short is described as broken; one whose NE pointer, 41414141h,
# lies past the end, and one too short to hold that pointer at 3Ch, have no NE image. A CMake string holds no zero byte,
# so every field is 4141h.
file(WRITE "${WORK}/CUT.EXE" "MZxxxxxxxxxx")
demu(0 --info "${WORK}/CUT.EXE")
expect(output "  format             MZ executable with a truncated header; it will not load")
foreach(size 64 48)
    math(EXPR fill "${size} - 2")
    string(REPEAT "A" ${fill} fields)
    file(WRITE "${WORK}/FAR${size}.EXE" "MZ${fields}")
    demu(0 --info "${WORK}/FAR${size}.EXE")
    expect(output "  format             MZ executable\n")
    expect(output "  relocations        16705 at 4141h")
    refuse(output "NE image")
endforeach()

demu(0 --disasm "${WORK}/HELLO.COM" 3)
string(REGEX MATCHALL "[0-9A-F][0-9A-F][0-9A-F][0-9A-F]:[0-9A-F][0-9A-F][0-9A-F][0-9A-F]  " lines "${output}")
list(LENGTH lines count)
if(NOT count EQUAL 3 OR NOT output MATCHES "^[0-9A-F]+:0100  ")
    message(FATAL_ERROR "--disasm 3 is not three instructions from the entry point:\n${output}")
endif()

demu(0 --run "${WORK}/SCREEN.COM" --frames 30 --screen --state --bmp "${WORK}/screen.bmp" --wav "${WORK}/screen.wav")
expect(output "Running C:\\SCREEN.COM from ")
expect(output "Program exited with code 0")
expect(output "AX=")
expect(output "--- video mode ")
expect(output "on the screen")
expect(output "Wrote ${WORK}/screen.bmp (")
expect(output "Wrote ${WORK}/screen.wav (")
file(READ "${WORK}/screen.bmp" head LIMIT 2 HEX)
file(READ "${WORK}/screen.wav" riff LIMIT 4 HEX)
if(NOT head STREQUAL "424d" OR NOT riff STREQUAL "52494646") # BM, RIFF
    message(FATAL_ERROR "--bmp and --wav did not write a bitmap and a wave file")
endif()

# The trace tail: the last instructions, of a program still running when the frames are up.
demu(0 --run "${WORK}/WAITS.COM" --frames 1 --trace-tail 4)
if(NOT output MATCHES "--- last 4 instructions of [0-9]+ ---")
    message(FATAL_ERROR "--trace-tail 4 said:\n${output}")
endif()
expect(output "Still running after 1 frames")

# A folder is mounted at the shell's prompt, and --args typed at it.
demu(0 --run "${WORK}" --args dir --frames 90 --screen)
expect(output "Mounted ")
expect(output "Directory of")
expect(output "Still running after 90 frames")

demu(0 --bench "${WORK}/WAITS.COM" --seconds 0.1 --warmup 2)
expect(output "Benchmarking C:\\WAITS.COM from ")
expect(output "  full ")
expect(output "sustains 60 fps at cpu_hz = ")
demu(1 --bench "${WORK}/HELLO.COM" --seconds 0.1 --warmup 60)
expect(output "Program exited during warmup with code 0")

# ---- The runner ------------------------------------------------------------------------------------------------------

# The tail as the original demu built it, the program's console on demu's own, and its exit code.
demu(3 -r "${WORK}" "${WORK}/KID.COM" one "two three")
if(NOT output STREQUAL " one \"two three\"")
    message(FATAL_ERROR "KID.COM's tail came out as [${output}]")
endif()
# Named without its extension, the program is found with .COM after it.
demu(3 -r "${WORK}" "${WORK}/KID")
demu(3 -v -r "${WORK}" "${WORK}/KID.COM")
expect(errors "[demu] ")
demu(0 -d "${WORK}/SMALL.EXE")
expect(output "MZ executable")
# The program and the current folder have to be on the drive.
demu(1 -r "${WORK}/sub" "${WORK}/KID.COM")
expect(errors "have to be inside")
demu(1 -cpu z80 "${WORK}/KID.COM")
expect(errors "demu: unknown processor z80")
demu(1 -x "${WORK}/KID.COM")
expect(errors "demu: unknown option -x")

# The environment: COMSPEC, the host's variables a build tool reads and -e's, each name in upper case and each host
# path moved onto drive C:; an entry outside the drive is left out, and a variable with nothing left is not passed.
# Run here rather than through demu(), whose ARGN would split LIST's value at its semicolon.
execute_process(COMMAND "${DEMU}" -r "${WORK}" -e "EXTRA=${WORK}/sub" -e "LIST=${WORK}/a;${SOURCE}"
        -e "OUTSIDE=${SOURCE}" -e lower=x "${WORK}/ENVIRON.COM"
    WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/nothing" TIMEOUT 120
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT result STREQUAL "7")
    message(FATAL_ERROR "ENVIRON.COM exited ${result}, not 7:\n${output}${errors}")
endif()
# DOS ends a line in CR LF, which some CMake versions hand on as LF alone, so the line ends are made one before looking.
string(REPLACE "\r\n" "\n" lines "${output}")
foreach(variable "COMSPEC=C:\\COMMAND.COM" "EXTRA=C:\\SUB" "LIST=C:\\A" "LOWER=x")
    expect(lines "${variable}\n")
endforeach()
refuse(output "OUTSIDE=")

# LIB: lib-omf.c stands in for LIB.EXE, which is never read. The object has three records - THEADR naming A, a PUBDEF
# of four names and MODEND - each longer than 256 bytes, so that no length has a zero byte, which a CMake string
# cannot hold. Checksums are not checked.
string(ASCII 1 one)
string(REPEAT "x" 254 filler)
string(ASCII 128 1 1 1 theadr)
string(APPEND theadr "A${filler}${one}")
string(ASCII 144 83 1 1 1 pubdef) # length 0153h; group 1, segment 1
string(ASCII 80 name_length)
string(ASCII 1 1 1 offset_and_type)
string(REPEAT "q" 78 name_tail)
foreach(n 1 2 3 4)
    string(APPEND pubdef "${name_length}P${n}${name_tail}${offset_and_type}")
endforeach()
string(APPEND pubdef "${one}")
string(ASCII 138 1 1 128 modend)
string(REPEAT "x" 255 filler)
string(APPEND modend "${filler}${one}")
file(WRITE "${WORK}/A.OBJ" "${theadr}${pubdef}${modend}")
file(SIZE "${WORK}/A.OBJ" size)
if(NOT size EQUAL 862)
    message(FATAL_ERROR "A.OBJ is ${size} bytes, not 862")
endif()

# The library: its header page, the module on the page after it, then LIB's end record.
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" OUT.LIB +A.OBJ)
file(READ "${WORK}/OUT.LIB" header LIMIT 1 HEX)
file(READ "${WORK}/OUT.LIB" module OFFSET 512 LIMIT 862 HEX)
file(READ "${WORK}/OUT.LIB" end OFFSET 1374 LIMIT 1 HEX)
file(READ "${WORK}/A.OBJ" object HEX)
if(NOT header STREQUAL "f0" OR NOT module STREQUAL object OR NOT end STREQUAL "f1")
    message(FATAL_ERROR "OUT.LIB is not A.OBJ in a library")
endif()
# A response file makes the same library.
file(WRITE "${WORK}/LIB.RSP" "RSP.LIB\ny\n+A.OBJ;\n")
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" @LIB.RSP)
same("${WORK}/OUT.LIB" "${WORK}/RSP.LIB")
demu(1 -r "${WORK}" "${WORK}/LIB.EXE" BAD.LIB +MISSING.OBJ)
expect(errors "lib: cannot open 'MISSING.OBJ'")
# A response file's lines may end in CR LF, as DOS editors write them.
file(WRITE "${WORK}/CRLF.RSP" "CRLF.LIB\r\ny\r\n+A.OBJ;\r\n")
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" @CRLF.RSP)
same("${WORK}/OUT.LIB" "${WORK}/CRLF.LIB")
# An object whose PUBDEF runs past the end of the file: the library is made with the object as it is.
string(ASCII 144 83 1 1 1 cut_pubdef) # a PUBDEF of 0153h bytes, of which the file holds 2
file(WRITE "${WORK}/CUT.OBJ" "${theadr}${cut_pubdef}")
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" CUT.LIB +CUT.OBJ)
file(READ "${WORK}/CUT.LIB" header LIMIT 1 HEX)
file(READ "${WORK}/CUT.LIB" module OFFSET 512 LIMIT 265 HEX)
file(READ "${WORK}/CUT.OBJ" object HEX)
if(NOT header STREQUAL "f0" OR NOT module STREQUAL object)
    message(FATAL_ERROR "CUT.LIB is not CUT.OBJ in a library")
endif()
# A library cut in its header record, and one whose module runs past its end, give LIB no modules: each is made again
# from what LIB is given, as OUT.LIB was.
string(ASCII 240 1 2 cut_header) # F0h, a header of 0201h bytes, none of them in the file
file(WRITE "${WORK}/CUTHDR.LIB" "${cut_header}")
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" CUTHDR.LIB +A.OBJ)
same("${WORK}/OUT.LIB" "${WORK}/CUTHDR.LIB")
string(ASCII 240 253 1 page_header) # F0h, a header of 01FDh bytes: pages of 512
string(REPEAT "x" 509 page_rest)
string(ASCII 128 1 1 1 cut_theadr) # a THEADR of 0101h bytes, of which the file holds 1
file(WRITE "${WORK}/CUTMOD.LIB" "${page_header}${page_rest}${cut_theadr}")
demu(0 -r "${WORK}" "${WORK}/LIB.EXE" CUTMOD.LIB +A.OBJ)
same("${WORK}/OUT.LIB" "${WORK}/CUTMOD.LIB")

# ---- Boot mode -------------------------------------------------------------------------------------------------------

# A 160 KB floppy whose boot sector is ARGN's bytes, then at 7C40h "OK>$", then 55h AAh; the rest is spaces, as a CMake
# string has no zero byte.
function(floppy name)
    string(ASCII ${ARGN} code)
    string(LENGTH "${code}" used)
    math(EXPR gap "64 - ${used}")
    string(REPEAT " " ${gap} gap_text)
    string(ASCII 79 75 62 36 prompt) # OK>$
    string(REPEAT " " 442 rest)
    string(ASCII 85 170 signature)
    string(REPEAT " " 163328 tracks)
    file(WRITE "${WORK}/${name}" "${code}${gap_text}${prompt}${rest}${signature}${tracks}")
    file(SIZE "${WORK}/${name}" size)
    if(NOT size EQUAL 163840)
        message(FATAL_ERROR "${name} is ${size} bytes, not 163840")
    endif()
endfunction()

# mov si,7C40h / cld / lodsb / cmp al,'$' / je +6 / mov ah,0Eh / int 10h / jmp 7C04h, which prints OK>; then
# xor ax,ax / int 16h / mov ah,0Eh / int 10h / jmp 7C0Fh, which echoes every key - and no zero byte among them.
floppy(boot.img 190 64 124 252 172 60 36 116 6 180 14 205 16 235 245 49 192 205 22 180 14 205 16 235 246)
# push 1, which an 8088 does not have.
floppy(stop.img 106 1)

demu(0 --boot -a "${WORK}/boot.img" --expect "OK>" --line hi --expect hi --screen --log "${WORK}/boot.log")
expect(output "OK>hi")
file(READ "${WORK}/boot.log" log)
string(FIND "${log}" "OK>hi" at)
if(at EQUAL -1)
    message(FATAL_ERROR "The log is not what the console wrote:\n${log}")
endif()
demu(1 --boot -a "${WORK}/boot.img" --timeout 1 --expect NEVER)
expect(errors "demu: no \"NEVER\" after 1 emulated seconds")
demu(2 --boot -a "${WORK}/stop.img" --expect "OK>")
expect(errors "demu: the machine stopped at ")
expect(errors "not available on an 8086")
demu(2 --boot --bogus)
expect(errors "unknown boot option --bogus")

# A hard disk's geometry is read from its partition table: one sector whose code asks INT 13h for drive 80h's last head
# and prints it as a letter, then >. Every entry says the last head is 3 of 4 and the last sector 63, so the code
# prints D>; with one entry that disagrees the table is not believed, and the disk gets the 16 heads of a small blank
# one, P>; and without 55h AAh there is nothing to boot. As above, the sector holds no zero byte.
function(hard_disk name heads signature_low signature_high)
    # mov ah,08h / mov dl,80h / int 13h / mov al,dh / add al,'A' / mov ah,0Eh / int 10h / mov ah,0Eh / mov al,'>' /
    # int 10h / jmp $
    string(ASCII 180 8 178 128 205 19 136 240 4 65 180 14 205 16 180 14 176 62 205 16 235 254 code)
    string(REPEAT " " 424 gap)
    string(ASCII 128 1 1 1 1 3 63 1 1 1 1 1 1 1 1 1 entry) # active, type 01h, last head 3 and sector 63
    string(ASCII 128 1 1 1 1 ${heads} 63 1 1 1 1 1 1 1 1 1 last)
    string(ASCII ${signature_low} ${signature_high} signature)
    file(WRITE "${WORK}/${name}" "${code}${gap}${entry}${entry}${entry}${last}${signature}")
    file(SIZE "${WORK}/${name}" size)
    if(NOT size EQUAL 512)
        message(FATAL_ERROR "${name} is ${size} bytes, not 512")
    endif()
endfunction()
hard_disk(four.img 3 85 170)
hard_disk(mixed.img 15 85 170)
hard_disk(unsigned.img 3 32 32)
demu(0 --boot -c "${WORK}/four.img" --expect "D>")
demu(0 --boot -c "${WORK}/mixed.img" --expect "P>")
demu(2 --boot -c "${WORK}/unsigned.img" --expect ">")
expect(errors "nothing to boot")

# Everything passed: the run's files go with it. A failed run leaves them to be looked at, and the next run removes them.
file(REMOVE_RECURSE "${WORK}")
