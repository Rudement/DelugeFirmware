Type for the currently selected oscillator.

Can select from:
 - <string-for name="STRING_FOR_SINE">SINE</string-for>.
 - <string-for name="STRING_FOR_TRIANGLE">TRIANGLE</string-for>.
 - <string-for name="STRING_FOR_SQUARE">SQUARE</string-for>.
 - <string-for name="STRING_FOR_ANALOG_SQUARE">ANALOG_SQUARE</string-for>.
 - <string-for name="STRING_FOR_SAW">SAW</string-for>.
 - <string-for name="STRING_FOR_ANALOG_SAW">ANALOG_SAW</string-for>.
 - <string-for name="STRING_FOR_HALF_SINE">HALF_SINE</string-for>. Only the top half of a sine: warm and hollow.
 - <string-for name="STRING_FOR_PARABOLA">PARABOLA</string-for>. Round, between sine and triangle.
 - <string-for name="STRING_FOR_TRAPEZOID">TRAPEZOID</string-for>. A triangle with flat tops, between triangle and
   square.
 - <string-for name="STRING_FOR_SHARK_FIN">SHARK_FIN</string-for>. Curved rise, sharp fall: between saw and
   triangle.
 - <string-for name="STRING_FOR_CZ_SAW_PULSE">CZ_SAW_PULSE</string-for>. The Casio CZ saw-pulse wave: a saw for half
   the cycle, flat for the other half.
 - <string-for name="STRING_FOR_CZ_RESONANT">CZ_RESONANT</string-for>. The Casio CZ resonance wave: a buzz with a
   formant peak in it. Its pulse width menu becomes
   <string-for name="STRING_FOR_CZ_RESONANCE">RESONANCE</string-for>, which moves the peak (0 = 4x the note,
   up to 16x, down to 1x); modulate it for a filter-like sweep.
 - <string-for name="STRING_FOR_WAVETABLE">WAVETABLE</string-for>.
   Wavetable oscillators must have a sample loaded with the [file menu](./file_browser.md) to produce sound.
 - <string-for name="STRING_FOR_SAMPLE">SAMPLE</string-for>
   Sample oscillators must have a sample loaded with the [file menu](./file_browser.md) to produce sound. Available only
   if the oscillator type is <string-for name="STRING_FOR_SUBTRACTIVE">SUBTRACTIVE</string-for>.
 - <string-for name="STRING_FOR_INPUT">INPUT</string-for>
   Monitor of the built-in microphone. Available only if nothing is plugged in to mic or line-in inputs and the
   oscillator is in <string-for name="STRING_FOR_SUBTRACTIVE">SUBTRACTIVE</string-for> mode.
 - <string-for name="STRING_FOR_INPUT_LEFT">INPUT_LEFT</string-for>
   Monitor of the left input channel. Available only if something is plugged in to mic or line-in inputs and the
   oscillator is in <string-for name="STRING_FOR_SUBTRACTIVE">SUBTRACTIVE</string-for> mode.
 - <string-for name="STRING_FOR_INPUT_RIGHT">INPUT_RIGHT</string-for>
   Monitor of the right input channel. Available only if something is plugged in to mic or line-in inputs and the
   oscillator is in <string-for name="STRING_FOR_SUBTRACTIVE">SUBTRACTIVE</string-for> mode.
 - <string-for name="STRING_FOR_INPUT_STEREO">INPUT_STEREO</string-for>
   Monitor of both input channels. Available only if something is plugged in to mic or line-in inputs and the
   oscillator is in <string-for name="STRING_FOR_SUBTRACTIVE">SUBTRACTIVE</string-for> mode.
