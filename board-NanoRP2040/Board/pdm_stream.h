// pdm_stream.h -- streams the board's decimated 8 kHz mic PCM to the USB host.
// See pdm_stream.c for the frame format and why it rides the CLI's CDC port.

#ifndef BOARD_PDM_STREAM_H_
#define BOARD_PDM_STREAM_H_

#include <stdint.h>

// Called by voice_cmd.c with every decimated PCM sample (after gain, DC block
// and hum notch -- exactly what the recognizer hears). A no-op unless
// mic-stream has been started.
void pdm_stream_feed_sample(int16_t sample);

// Offers the model's input window (VOICE_NUM_FRAMES x VOICE_NUM_MELS int8, row
// major) to the host, interleaved with the audio frames. Ignored unless
// mic-stream is on and the previous window has finished sending. Lets the host
// compare the board's own features with the trainer's for the same audio.
void pdm_stream_offer_spec(const int8_t *spec, int rows, int cols);

#endif
