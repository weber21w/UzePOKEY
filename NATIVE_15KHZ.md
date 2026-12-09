# Native 15.72 kHz POKEY synthesis

UzePOKEY has one synthesis mode: one POKEY output sample for every Uzebox DAC
sample. At 262 samples per 60 Hz video frame this is 15,720 Hz.

Unlike the former UzeSID build matrix, there is no 7.86 kHz core plus
interpolation. POKEY's channel state is substantially smaller and cheaper to
advance, so the native-rate path is the default and only path.

`make normal` and `make native15` are compatibility aliases. `make quiet` and
`make native15-quiet` build the same core with the optional mix attenuation.
