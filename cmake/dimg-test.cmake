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
