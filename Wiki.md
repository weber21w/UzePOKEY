{{Gameinfo
|title          = UzePOKEY
|caption        = Atari POKEY music player for Uzebox
|genre          = Music Player / Utility
|developer      = Lee Weber (D3thAdd3r)
|code license   = GNU GPL v3 or later
|engine         = Uzebox
|video mode     = 3
|release date   = 2026
|language       = English
}}

'''UzePOKEY''' is an Atari POKEY music player for Uzebox. It plays POKEY VGM files directly and can pre-emulate supported SAP music through a lightweight 6502 core derived from UzeSID. The resulting POKEY register stream is stored as VGM in a writable cache appended to `UZEPOKEY.UZE`, so later playback does not repeat 6502 emulation.

==Current Features==

* POKEY VGM command playback (`0xBB`)
* Mono and dual POKEY
* Native 15.72 kHz Uzebox DAC output
* Direct `.VGM` loading
* SAP TYPE B and TYPE C pre-emulation
* PAL/NTSC and FASTPLAY timing
* Persistent SAP-to-VGM cache
* Source fingerprint + subtune cache keys
* UzeSID-derived 6502 interpreter used only during conversion
* FAT16/FAT32 file browser
* SNES controller and Super Mouse UI
* 128 KiB SPI RAM initial target

==Design==

<pre>
.VGM --------------------------> VGM parser -> POKEY -> DAC
.SAP -> 6502 pre-emulation -> VGM cache ----^
</pre>

On a cache hit, the 6502 emulator is not run.

==Current SAP Limits==

The first pass supports TYPE B/C and the default subtune. TYPE D/S/R, POKEY timer IRQ playback, cycle-accurate WSYNC handling and COVOX are future work. Very long generated streams can exceed the temporary SPI RAM capacity.

==Building==

<pre>
cd uzebox-master/demos/UzePOKEY/default
make clean && make
</pre>

The build creates and appends an 8 MiB writable cache to `UzePOKEY.uze` after the padded 60 KiB program area.

==Development Notes==

The POKEY renderer is a deliberately low-cost sample-domain implementation rather than a cycle-exact Atari emulator. High-frequency transitions are collapsed to the 15.72 kHz Uzebox output rate to preserve AVR frame-time margin. The SAP 6502 interpreter only runs during first-play conversion.

[[Category:Applications]]
[[Category:Music]]
[[Category:Uzebox software]]
