/* What the parser touches that has nothing to do with the six voices: the FX bus, the menu, the
 * sequencer's mutes, the front panel UART. All inert here. */
enum State { MIDI_STATUS, MIDI_DATA1, MIDI_DATA2, SYSEX_DATA, IGNORE };
#define FX_MODE_PAGE 99
#define FX_REVERB 5
typedef struct { int dummy; } KitrefFxDummy;
static struct {
	uint8_t fxType, audioRouting; float dryWet;
	struct { uint8_t distortionType; float p1; } distortion;
	struct { uint8_t delayType; } delay;
	KitrefFxDummy compressor, ringmod;
} fxBus;
static uint8_t menu_activePage;
static uint8_t menu_getSubPage(void) { return 0; }
static void menu_switchSubPage(uint8_t a, uint8_t b) { (void)a; (void)b; }
static void FxBus_setParameter(int i, float v) { (void)i; (void)v; }
static void FxBus_prepareFxChange(void) {}
static void FxBus_updateParameter(void) {}
static void Compressor_setRatio(KitrefFxDummy* c, uint8_t v) { (void)c; (void)v; }
static void Ringmod_setWave(KitrefFxDummy* c, uint8_t v) { (void)c; (void)v; }
static void seq_setMute(uint8_t v, uint8_t m) { (void)v; (void)m; }
static void uart_sendFrontpanelByte(uint8_t b) { (void)b; }
