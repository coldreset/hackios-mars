#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "hakios.sound_shared.h"

static unsigned checks;
static unsigned failures;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		fprintf(stderr, "FAIL: %s\n", what);
	}
}

int
main(void)
{
	uint32_t users = 0;
	const uint32_t speaker = HAKIOS_SOUND_SHARED_SPEAKER;
	const uint32_t microphone = HAKIOS_SOUND_SHARED_MICROPHONE;

	/* The microphone's existing ASM map asks for MIC_PERIODS * 4096 = 32 KiB.
	 * Keep that region behind the eight playback pages and page-aligned. */
	check(HAKIOS_SOUND_SHARED_PAGE_BYTES == 4096u, "SMMU page size");
	check(HAKIOS_SOUND_SHARED_PLAYBACK_PAGES == 8u, "playback occupies eight pages");
	check(HAKIOS_SOUND_SHARED_MIC_PAGE == 8u, "microphone starts on page eight");
	check(HAKIOS_SOUND_SHARED_PLAYBACK_BYTES == 32768u, "playback region is 32 KiB");
	check(HAKIOS_SOUND_SHARED_MIC_BYTES >= 8u * 4096u, "microphone capacity covers its eight periods");
	check(HAKIOS_SOUND_SHARED_MIC_BYTES == 65536u, "reserved microphone region is 64 KiB");
	check(HAKIOS_SOUND_SHARED_BYTES == 98304u, "shared allocation is 96 KiB");
	check(HAKIOS_SOUND_SHARED_BYTES == HAKIOS_SOUND_SHARED_PAGES * HAKIOS_SOUND_SHARED_PAGE_BYTES,
	    "all shared bytes belong to a mapped page");
	check(HAKIOS_SOUND_SHARED_PAGES == 24u, "twenty-four pages map behind the stream");
	check(HAKIOS_SOUND_SHARED_MIC_PAGE * HAKIOS_SOUND_SHARED_PAGE_BYTES ==
	    HAKIOS_SOUND_SHARED_PLAYBACK_BYTES, "microphone offset follows the playback buffer");
	check(HAKIOS_SOUND_SHARED_MIC_PAGE + 8u <= HAKIOS_SOUND_SHARED_PAGES,
	    "microphone periods fit inside their mapped region");
	check(HAKIOS_SOUND_SHARED_PAGES <= 512u, "mapping fits in its SMMU level-three table");
	check(HAKIOS_SOUND_SHARED_MIC_PAGES * HAKIOS_SOUND_SHARED_PAGE_BYTES ==
	    HAKIOS_SOUND_SHARED_MIC_BYTES, "microphone reservation is exactly its pages");
	check(speaker != microphone && speaker != 0 && microphone != 0, "owners are distinct bits");
	check((speaker & (speaker - 1u)) == 0 && (microphone & (microphone - 1u)) == 0, "each owner has one bit");

	/* Locking is the driver's job. This models only its user mask: allocate and
	 * expose on the first owner; keep that exposure while the other user stays;
	 * tear down only when the last owner gives it back. */
	check(!hakios_sound_shared_take(&users, 0), "zero owner rejected");
	check(users == 0, "rejected zero owner leaves state alone");
	check(!hakios_sound_shared_take(&users, speaker | microphone), "combined owner cannot be taken twice");
	check(!hakios_sound_shared_take(&users, 1u << 7), "unknown owner rejected");
	check(users == 0, "rejected owners leave state alone");
	check(hakios_sound_shared_take(&users, speaker), "speaker takes shared allocation");
	check(users == speaker, "speaker recorded");
	check(hakios_sound_shared_take(&users, microphone), "microphone shares existing allocation");
	check(users == (speaker | microphone), "both users recorded");
	check(hakios_sound_shared_take(&users, speaker), "duplicate speaker take remains valid");
	check(users == (speaker | microphone), "duplicate take does not change count or clear microphone");
	check(!hakios_sound_shared_give(&users, 0), "zero owner cannot be released");
	check(!hakios_sound_shared_give(&users, 1u << 7), "unknown owner cannot be released");
	check(users == (speaker | microphone), "rejected releases leave state alone");
	check(hakios_sound_shared_give(&users, speaker), "speaker release accepted");
	check(users == microphone, "microphone keeps allocation alive after speaker leaves");
	check(hakios_sound_shared_give(&users, speaker), "duplicate speaker release accepted");
	check(users == microphone, "duplicate release cannot clear microphone");
	check(hakios_sound_shared_give(&users, microphone), "last user releases allocation");
	check(users == 0, "allocation is idle after last release");
	check(hakios_sound_shared_give(&users, microphone), "release while idle accepted");
	check(users == 0, "idle release stays idle");
	/* Reverse acquisition order is also valid. */
	check(hakios_sound_shared_take(&users, microphone) && users == microphone, "microphone may arrive first");
	check(hakios_sound_shared_take(&users, speaker) && users == (microphone | speaker), "speaker may join microphone");
	check(hakios_sound_shared_give(&users, microphone) && users == speaker, "microphone may leave first");
	check(hakios_sound_shared_give(&users, speaker) && users == 0, "speaker may leave last");

	printf("shared DSP memory layout and ownership: %u checks, %u failures\n", checks, failures);
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
