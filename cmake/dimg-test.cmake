# libdos by Zac Walker
#
# dimg's round trip, as ctest runs it: a floppy and a hard disk made from a
# folder of stand-in DOS files, listed, and a file copied back out of each.
#
#   cmake -DDIMG=<dimg> -DWORK=<scratch folder> -P dimg-test.cmake

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/bin")

# Boot code as EXE2BIN leaves it: 512 bytes at an offset, ending 55h AAh - and
# a boot sector's starting with the jump over its parameter block, by which a
# floppy is told from a hard disk's master boot record. The names are in upper
# case, and dimg asks for some in lower: it finds them whatever the case.
function(boot_code name offset)
    string(REPEAT " " ${offset} lead)
    string(ASCII ${ARGN} start)
    string(LENGTH "${start}" used)
    math(EXPR rest "510 - ${used}")
    string(REPEAT " " ${rest} code)
    string(ASCII 85 170 signature)
    file(WRITE "${WORK}/bin/${name}" "${lead}${start}${code}${signature}")
endfunction()

boot_code(MSBOOT.BIN 31744 235 60 144) # at 7C00h: jmp short 3Eh, nop
boot_code(FDBOOT.BIN 1536 250)         # at 600h: cli
file(WRITE "${WORK}/bin/IO.SYS" "the BIOS")
file(WRITE "${WORK}/bin/MSDOS.SYS" "the kernel")
file(WRITE "${WORK}/bin/COMMAND.COM" "the shell, which comes back out")
file(WRITE "${WORK}/extra.txt" "a file given with -f")

function(dimg)
    execute_process(COMMAND "${DIMG}" ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "dimg ${ARGN} failed (${result}):\n${output}${errors}")
    endif()
    set(output "${output}" PARENT_SCOPE)
endfunction()

function(expect text)
    string(FIND "${output}" "${text}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "No \"${text}\" in:\n${output}")
    endif()
endfunction()

function(same original copy)
    file(READ "${original}" before HEX)
    file(READ "${copy}" after HEX)
    if(NOT before STREQUAL after)
        message(FATAL_ERROR "${copy} is not what went into the image")
    endif()
endfunction()

# A 1.44 MB floppy, dated and numbered from a fixed time.
dimg(-o "${WORK}/floppy.img" -b "${WORK}/bin" -s 1440 -f "${WORK}/extra.txt" -t 600000000)
file(SIZE "${WORK}/floppy.img" size)
if(NOT size EQUAL 1474560)
    message(FATAL_ERROR "The floppy is ${size} bytes, not 1474560")
endif()
dimg(-dir "${WORK}/floppy.img")
foreach(name IO.SYS MSDOS.SYS COMMAND.COM EXTRA.TXT)
    expect("${name}")
endforeach()
dimg(-extract "${WORK}/floppy.img" "A:\\COMMAND.COM" "${WORK}/floppy-command.com")
same("${WORK}/bin/COMMAND.COM" "${WORK}/floppy-command.com")

# A hard disk behind FDISK's master boot record, from the same folder.
dimg(-o "${WORK}/disk.img" -b "${WORK}/bin" -hd 64 -t 600000000)
expect("Created")
dimg(-dir "${WORK}/disk.img")
expect("Volume C:")
expect("COMMAND.COM")
string(FIND "${output}" "Partition type" stray)
if(NOT stray EQUAL -1)
    message(FATAL_ERROR "Unexpected stray partition entry in:\n${output}")
endif()
dimg(-extract "${WORK}/disk.img" "C:\\COMMAND.COM" "${WORK}/disk-command.com")
same("${WORK}/bin/COMMAND.COM" "${WORK}/disk-command.com")

# Boot code cut short of its 512 bytes, or without 55h AAh, is no boot record: dimg says so, and makes nothing.
function(dimg_fails)
    execute_process(COMMAND "${DIMG}" ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(result EQUAL 0)
        message(FATAL_ERROR "dimg ${ARGN} should have failed:\n${output}${errors}")
    endif()
    set(output "${output}${errors}" PARENT_SCOPE)
endfunction()

file(MAKE_DIRECTORY "${WORK}/short" "${WORK}/unsigned")
file(COPY "${WORK}/bin/IO.SYS" "${WORK}/bin/MSDOS.SYS" "${WORK}/bin/COMMAND.COM" DESTINATION "${WORK}/short")
file(COPY "${WORK}/bin/IO.SYS" "${WORK}/bin/MSDOS.SYS" "${WORK}/bin/COMMAND.COM" DESTINATION "${WORK}/unsigned")
string(REPEAT " " 31800 short_code) # 56 bytes of the 512 at 7C00h
file(WRITE "${WORK}/short/MSBOOT.BIN" "${short_code}")
string(REPEAT " " 32256 unsigned_code) # all 512, but no 55h AAh
file(WRITE "${WORK}/unsigned/MSBOOT.BIN" "${unsigned_code}")
foreach(kind short unsigned)
    dimg_fails(-o "${WORK}/${kind}.img" -b "${WORK}/${kind}" -s 1440 -t 600000000)
    expect("no boot record at offset 0x7C00")
    if(EXISTS "${WORK}/${kind}.img")
        message(FATAL_ERROR "dimg made ${kind}.img from boot code that is no boot record")
    endif()
endforeach()

# Failure after opening a staged output must not touch the previous image or leave a stage behind.
file(WRITE "${WORK}/original.img" "keep the previous image")
file(COPY_FILE "${WORK}/original.img" "${WORK}/previous.img")
dimg_fails(-o "${WORK}/previous.img" -b "${WORK}/bin" -hd 1 -heads 255 -t 600000000)
expect("the disk is too small")
same("${WORK}/original.img" "${WORK}/previous.img")

file(WRITE "${WORK}/ABCDEFGH-one.txt" "first")
file(WRITE "${WORK}/ABCDEFGH-two.txt" "second")
dimg_fails(-o "${WORK}/previous.img" -b "${WORK}/bin" -hd 4 -f "${WORK}/ABCDEFGH-one.txt"
    -f "${WORK}/ABCDEFGH-two.txt" -t 600000000)
expect("duplicate DOS 8.3 name")
same("${WORK}/original.img" "${WORK}/previous.img")
file(GLOB stages "${WORK}/*.dimg-*")
if(stages)
    message(FATAL_ERROR "Temporary output remained: ${stages}")
endif()

dimg_fails(-o "${WORK}/previous.img" -b "${WORK}/bin" -s 360typo -t 600000000)
expect("-s must be 360 or 1440")
dimg_fails(-o "${WORK}/previous.img" -b "${WORK}/bin" -hd 64 -heads 4294967297 -t 600000000)
expect("-heads must be 1 to 255")
dimg_fails(-o "${WORK}/previous.img" -b "${WORK}/bin" -t 600000000junk)
expect("-t must be a number")
same("${WORK}/original.img" "${WORK}/previous.img")
dimg(-extract "${WORK}/floppy.img" "A:\\COMMAND.COM" "${WORK}/previous.img")
same("${WORK}/bin/COMMAND.COM" "${WORK}/previous.img")

# Everything passed: the run's files go with it. A failed run leaves them to be looked at, and the next run removes them.
file(REMOVE_RECURSE "${WORK}")
