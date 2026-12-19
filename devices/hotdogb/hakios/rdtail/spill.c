/* Part of the loader (included by loader.c, not compiled alone): the end of the system's image in RAM the kernel has no use for. */
/*
 * The kernel's RAM is one piece (window.c), and an image of 4 GB kept in it leaves a phone of 8 GB some 2 GB for the system:
 * it then kills its own window server for want of memory. The firmware's map has more, in pieces the kernel cannot take
 * (below its window: 911 MB of them on redwood). As the kernel starts, the end of the image moves there, and what it lay in
 * is the kernel's. The kernel is told of the pieces, in the image's order, as boot-arg rdtail=ADDRESS:BYTES,... (hex), and
 * reads its RAM disk 0 on through them.
 *
 * A kernel without that word in it is given the image whole. Whatever changes the image asks for it whole first
 * (spill_back()), or gives it up (spilled = 0).
 */
#define SPILL_PIECES    8
#define SPILL_SMALLEST  (32ULL << 20)
#define SPILL_LEAVE     (128ULL << 20)          /* the firmware's own: it goes on running beside the kernel */
#define SPILL_WORD      "rdtail"

static struct {
	uint64_t at, size;
} spill[SPILL_PIECES];
static unsigned spill_pieces;
static int spill_looked;
static uint64_t spilled;        /* how many bytes of the image's end are in the pieces now, filled in their order */

/* the pieces, claimed once and kept: the largest first, as long as SPILL_LEAVE stays free */
static void
spill_claim(void)
{
	static uint8_t map[65536];

	if (spill_looked) {
		return;
	}
	spill_looked = 1;
	while (spill_pieces < SPILL_PIECES) {
		uint64_t map_size = sizeof(map), key, desc_size, best = 0, size = 0, free_bytes = 0, at;
		uint32_t version;

		if (EFI_ERROR(BS->get_memory_map(&map_size, map, &key, &desc_size, &version))) {
			return;
		}
		for (uint64_t off = 0; off < map_size; off += desc_size) {
			const efi_memory_descriptor *d = (const efi_memory_descriptor *)(map + off);
			uint64_t from = (d->phys_start + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
			uint64_t to = (d->phys_start + (d->pages << 12)) & ~(PAGE_SIZE_MAX - 1);

			if (d->type != 7) {
				continue;
			}
			free_bytes += d->pages << 12;
			if (to > from && to - from > size) {
				best = from;
				size = to - from;
			}
		}
		if (size < SPILL_SMALLEST || free_bytes <= SPILL_LEAVE) {
			return;
		}
		if (free_bytes < size + SPILL_LEAVE) {
			/* (a part of the largest piece that still leaves the firmware its SPILL_LEAVE: on hotdogb the second
			 * piece is 411 MB while 440 MB are free, so the whole of it is refused and 283 MB go unused) */
			size = (free_bytes - SPILL_LEAVE) & ~(PAGE_SIZE_MAX - 1);
			if (size < SPILL_SMALLEST) {
				return;
			}
		}
		at = best;
		if (EFI_ERROR(BS->allocate_pages(AllocateAddress, EfiLoaderData, size >> 12, &at))) {
			return;
		}
		spill[spill_pieces].at = best;
		spill[spill_pieces++].size = size;
	}
}

/* the image's end, between its place in the window and the pieces */
static void
spill_copy(int out, uint64_t from, uint64_t bytes)
{
	for (unsigned i = 0; i < spill_pieces && bytes != 0; i++) {
		uint64_t n = bytes < spill[i].size ? bytes : spill[i].size;
		void *here = (void *)(win_base + RESIDENT_RD_OFFSET + from), *there = (void *)spill[i].at;

		memcpy(out ? there : here, out ? here : there, n);
		from += n;
		bytes -= n;
	}
}

/* the image whole again, in its place. Only while no kernel runs */
static void
spill_back(void)
{
	if (spilled != 0) {
		spill_copy(0, resident_rd_size - spilled, spilled);
		spilled = 0;
	}
}

/* before a kernel starts: the end of its image out of the kernel's RAM, if the kernel knows of it. How much of it is out */
static uint64_t
spill_out(const uint8_t *kernel, uint64_t kernel_size)
{
	uint64_t room = 0, want;
	int knows = 0;

	for (uint64_t i = 0; i + sizeof(SPILL_WORD) <= kernel_size && !knows; i++) {
		knows = kernel[i] == SPILL_WORD[0] && memcmp(kernel + i, SPILL_WORD, sizeof(SPILL_WORD)) == 0;
	}
	if (!knows) {
		spill_back();
		return 0;
	}
	if (spilled != 0 || resident_rd_size == 0) {
		return spilled;
	}
	spill_claim();
	for (unsigned i = 0; i < spill_pieces; i++) {
		room += spill[i].size;
	}
	/* (whole pages of the kernel's, on both sides of the cut; the first 64 MB stay, the volume's superblocks in them) */
	want = resident_rd_size > (64ULL << 20) ? resident_rd_size - (64ULL << 20) : 0;
	want = want < room ? want : room;
	if (want < SPILL_SMALLEST) {
		return 0;
	}
	want -= (PAGE_SIZE_MAX - ((resident_rd_size - want) & (PAGE_SIZE_MAX - 1))) & (PAGE_SIZE_MAX - 1);
	spill_copy(1, resident_rd_size - want, want);
	spilled = want;
	print("the image's last %d MB are in %d pieces of RAM outside the kernel's\n", spilled >> 20, (uint64_t)spill_pieces);
	return spilled;
}

/* "rdtail=... " for the kernel's arguments; nothing when the image is whole */
static void
spill_argument(char *text, uint64_t room)
{
	uint64_t left = (spilled + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
	uint32_t at = 0;

	text[0] = 0;
	for (unsigned i = 0; i < spill_pieces && left != 0; i++) {
		uint64_t n = left < spill[i].size ? left : spill[i].size;

		format_into(text + at, room - at, "%s%x:%x", i == 0 ? SPILL_WORD "=" : ",", spill[i].at, n);
		while (text[at] != 0) {
			at++;
		}
		left -= n;
	}
	if (at != 0 && at + 1 < room) {
		text[at++] = ' ';
		text[at] = 0;
	}
}
