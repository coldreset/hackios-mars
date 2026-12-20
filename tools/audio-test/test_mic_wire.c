#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "hakios.mic_wire.h"

static unsigned checks;

#define CHECK(condition) do { \
	checks++; \
	if (!(condition)) { \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void)
{
	char line[HAKIOS_MIC_WIRE_LINE_CAPACITY];
	int16_t samples[HAKIOS_MIC_WIRE_SAMPLES_PER_LINE + 1];
	static const char expected[] = "mic-pcm: 17 ffff0000123480007fff0001\n";

	memset(samples, 0, sizeof(samples));
	samples[0] = -1;
	samples[1] = 0;
	samples[2] = (int16_t)0x1234;
	samples[3] = INT16_MIN;
	samples[4] = INT16_MAX;
	samples[5] = 1;
	CHECK(hakios_mic_wire_line(NULL, sizeof(line), 0, samples, 1) == -1);
	CHECK(hakios_mic_wire_line(line, sizeof(line), 0, NULL, 1) == -1);
	CHECK(hakios_mic_wire_line(line, sizeof(line), 0, samples, 0) == -1);
	CHECK(HAKIOS_MIC_WIRE_SAMPLES_PER_LINE == 30u);
	CHECK(hakios_mic_wire_line(line, sizeof(line), 0, samples, HAKIOS_MIC_WIRE_SAMPLES_PER_LINE + 1) == -1);
	CHECK(hakios_mic_wire_line(line, sizeof(line), 17, samples, 6) == (int)strlen(expected));
	CHECK(strcmp(line, expected) == 0);
	CHECK(hakios_mic_wire_line(line, strlen(expected), 17, samples, 6) == -1);
	CHECK(hakios_mic_wire_line(line, strlen(expected) + 1, 17, samples, 6) == (int)strlen(expected));
	CHECK(strcmp(line, expected) == 0);

	for (unsigned i = 0; i < HAKIOS_MIC_WIRE_SAMPLES_PER_LINE; i++) {
		samples[i] = (int16_t)(0x8000u ^ (uint16_t)(i * 257));
	}
	int n = hakios_mic_wire_line(line, sizeof(line), UINT32_MAX, samples, HAKIOS_MIC_WIRE_SAMPLES_PER_LINE);
	CHECK(n > 0 && n < (int)sizeof(line));
	CHECK(strncmp(line, "mic-pcm: 4294967295 ", 20) == 0);
	CHECK(line[n - 1] == '\n' && line[n] == '\0');
	CHECK((size_t)n == strlen(line));
	CHECK(strncmp(line + 20, "8000810182028303", 16) == 0);
	/* The kernel's kept-line replay buffer is 168 bytes including the NUL. */
	CHECK((size_t)n + 1 <= 168u);

	/* Every word consumes exactly four lowercase hex characters. */
	for (unsigned i = 0; i < HAKIOS_MIC_WIRE_SAMPLES_PER_LINE; i++) {
		const char *word = line + 20 + i * 4;
		for (unsigned j = 0; j < 4; j++) {
			CHECK((word[j] >= '0' && word[j] <= '9') || (word[j] >= 'a' && word[j] <= 'f'));
		}
		unsigned value = (unsigned)((word[0] >= 'a' ? word[0] - 'a' + 10 : word[0] - '0') << 12 |
			(word[1] >= 'a' ? word[1] - 'a' + 10 : word[1] - '0') << 8 |
			(word[2] >= 'a' ? word[2] - 'a' + 10 : word[2] - '0') << 4 |
			(word[3] >= 'a' ? word[3] - 'a' + 10 : word[3] - '0'));
		CHECK(value == (uint16_t)samples[i]);
	}

	n = hakios_mic_wire_line(line, sizeof(line), 0, samples, 1);
	CHECK(n == (int)strlen("mic-pcm: 0 8000\n"));
	CHECK(strcmp(line, "mic-pcm: 0 8000\n") == 0);
	printf("mic wire format: %u checks, 0 failures\n", checks);
	return 0;
}
