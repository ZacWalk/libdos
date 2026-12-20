# NOTICE.md: imported CPU core and generated BIOS glyphs. tests/dos is compiled by ddc for DOS, not by the host's compiler.
@{ Build='build/debug'; Paths=@('apps','dos','examples','include','src','tests',':!src/emu/cpu.c',':!src/emu/rom-font.c',':!tests/dos') }
