#!/usr/bin/env python3
"""Let the loader join touching free RAM ranges when it picks the kernel's window.

hotdogb has 8 GB, but the firmware's memory map hands the RAM above 3.8 GB over as
three EfiConventionalMemory descriptors that touch one another:

    f4000000 - 140000000  1216 MB
    140000000 - 180000000  1024 MB
    180000000 - 280000000  4096 MB

choose_window() (arch/arm64/boot/src/window.c) took the largest single descriptor,
4 GB, so the kernel ran with 4095 MB and a third of the phone stayed unused.  This
patch makes it collect the free ranges (both sides of the payload when it splits
one), put them in address order and join those that touch: one 6.19 GB window,
0xF4000000..0x280000000.

The firmware's own memory map may still hold several entries inside that block, and
DXE's AllocateAddress refuses a range crossing them (EFI_NOT_FOUND); claim_block()
therefore claims the window piecewise, splitting only a refused range, until every
page of it is EfiLoaderData.  The kernel then gets memSize 6335 MB instead of
4095 MB; the resident root image has ~5.3 GB of room (the fastboot stage download
itself stays limited to 4 GiB - 1, so a system image can be up to ~3.99 GB).

usage: window-merge.py <tree with arch/arm64/boot/src/window.c>
"""
import os
import sys

NEW = '''\
	/*
	 * The firmware's map need not join neighbouring free ranges: on hotdogb the RAM from
	 * 0xF4000000 to 0x280000000 arrives as three ConventionalMemory descriptors
	 * (1216 MB + 1024 MB + 4096 MB) that touch one another.  Taking the largest descriptor
	 * alone left the kernel 4 GB of the 8 GB the phone has.  Collect the free ranges (both
	 * sides of the payload, when it splits one), put them in address order and join the ones
	 * that touch.
	 */
	{
		static uint64_t seg_lo[128], seg_hi[128];
		int nseg = 0, have_cur = 0;
		uint64_t cur_lo = 0, cur_hi = 0;

		for (uint64_t off = 0; off < map_size; off += desc_size) {
			efi_memory_descriptor *d = (efi_memory_descriptor *)(map_buf + off);
			uint64_t lo, hi, part_lo[2], part_hi[2];
			int npart = 0;

			if (d->type != EfiConventionalMemory) {
				continue;
			}
			lo = d->phys_start;
			hi = d->phys_start + (d->pages << 12);
			/* the payload sits in RAM that UEFI may consider free: stay clear of it */
			if (lo < pay_hi && hi > pay_lo) {
				if (lo < pay_lo) {
					part_lo[npart] = lo;
					part_hi[npart++] = pay_lo;
				}
				if (hi > pay_hi) {
					part_lo[npart] = pay_hi;
					part_hi[npart++] = hi;
				}
			} else {
				part_lo[0] = lo;
				part_hi[0] = hi;
				npart = 1;
			}
			for (int k = 0; k < npart; k++) {
				uint64_t a = (part_lo[k] + BASE_ALIGN - 1) & ~(BASE_ALIGN - 1);
				uint64_t b = part_hi[k] & ~(BASE_ALIGN - 1);

				if (b > a && nseg < (int)(sizeof(seg_lo) / sizeof(seg_lo[0]))) {
					seg_lo[nseg] = a;
					seg_hi[nseg] = b;
					nseg++;
				}
			}
		}
		for (int i = 0; i < nseg; i++) {
			for (int j = i + 1; j < nseg; j++) {
				if (seg_lo[j] < seg_lo[i]) {
					uint64_t t = seg_lo[i];

					seg_lo[i] = seg_lo[j];
					seg_lo[j] = t;
					t = seg_hi[i];
					seg_hi[i] = seg_hi[j];
					seg_hi[j] = t;
				}
			}
		}
		for (int i = 0; i < nseg; i++) {
			if (have_cur && seg_lo[i] <= cur_hi) {
				if (seg_hi[i] > cur_hi) {
					cur_hi = seg_hi[i];
				}
			} else {
				if (have_cur && cur_hi - cur_lo > best_size) {
					best_base = cur_lo;
					best_size = cur_hi - cur_lo;
				}
				cur_lo = seg_lo[i];
				cur_hi = seg_hi[i];
				have_cur = 1;
			}
		}
		if (have_cur && cur_hi - cur_lo > best_size) {
			best_base = cur_lo;
			best_size = cur_hi - cur_lo;
		}
	}
'''

CLAIM_BLOCK = '''\
/* Claim [lo, hi) as EfiLoaderData.  DXE refuses an AllocateAddress that crosses one of its
 * memory-map entries (EFI_NOT_FOUND), so a refused range is split in two and both halves
 * claimed in turn.  The split falls on a 32 MB boundary (BASE_ALIGN, the size this board's
 * entries end on) so that the cuts land on the entry boundaries instead of stepping over
 * them and leaving a last piece that straddles one; inside a single 32 MB block it splits
 * by pages.  A half that fails gives back what the other half claimed. */
static int
claim_block(uint64_t lo, uint64_t hi)
{
	uint64_t claim = lo;
	efi_status s = BS->allocate_pages(AllocateAddress, EfiLoaderData, (hi - lo) >> 12, &claim);

	if (!EFI_ERROR(s)) {
		return 1;
	}
	if (hi - lo <= 0x1000) {
		print("claim %x size %x failed: %x\\n", lo, hi - lo, s);
		return 0;
	}
	uint64_t mid;
	if (hi - lo > BASE_ALIGN) {
		mid = (lo + ((hi - lo) >> 1)) & ~(BASE_ALIGN - 1);
		if (mid <= lo) {
			mid = lo + BASE_ALIGN;
		}
		if (mid >= hi) {
			mid = hi - BASE_ALIGN;
		}
	} else {
		mid = lo + (((hi - lo) >> 1) & ~(uint64_t)0xFFF);
	}
	if (mid <= lo || mid >= hi) {
		print("claim %x size %x failed: %x\\n", lo, hi - lo, s);
		return 0;
	}
	if (!claim_block(lo, mid)) {
		return 0;
	}
	if (!claim_block(mid, hi)) {
		BS->free_pages(lo, (mid - lo) >> 12);
		return 0;
	}
	return 1;
}

'''

# The first version of claim_block (split the range in half by pages): upgrade trees that have it.
CLAIM_BLOCK_V1 = '''\
/* Claim [lo, hi) as EfiLoaderData; DXE refuses an AllocateAddress that crosses one of its
 * memory-map entries, so a refused range is split in two and the halves claimed in turn. */
static int
claim_block(uint64_t lo, uint64_t hi)
{
	uint64_t claim = lo;
	efi_status s = BS->allocate_pages(AllocateAddress, EfiLoaderData, (hi - lo) >> 12, &claim);

	if (!EFI_ERROR(s)) {
		return 1;
	}
	if (hi - lo <= BASE_ALIGN) {
		print("claim %x size %x failed: %x\\n", lo, hi - lo, s);
		return 0;
	}
	uint64_t mid = lo + (((hi - lo) >> 1) & ~(uint64_t)0xFFF);

	return claim_block(lo, mid) && claim_block(mid, hi);
}

'''

CLAIM_OLD = '''\
	/* UEFI stays alive while the kernel runs, so the kernel must own all of its window. */
	uint64_t claim = best_base;
	efi_status s = BS->allocate_pages(AllocateAddress, EfiLoaderData, best_size >> 12, &claim);
	print("phys window %x size %x, claim status %x\\n", best_base, best_size, s);
	if (EFI_ERROR(s)) {
		return 0;
	}
'''

CLAIM_NEW = '''\
	/*
	 * UEFI stays alive while the kernel runs, so the kernel must own all of its window.
	 * The firmware's own map may still hold several entries inside the block joined above,
	 * and its AllocateAddress refuses a range that crosses them: claim it piecewise.
	 */
	if (!claim_block(best_base, best_base + best_size)) {
		return 0;
	}
	print("phys window %x size %x claimed\\n", best_base, best_size);
'''


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/boot/src/window.c')
    text = open(path, encoding='utf-8', newline='').read()
    changed = False

    if 'seg_lo[128]' not in text:
        anchor = 'if (d->type != EfiConventionalMemory) {'
        if text.count(anchor) != 1:
            sys.exit(f'{path}: the free-range test is not there once ({text.count(anchor)})')
        loop = 'for (uint64_t off = 0; off < map_size; off += desc_size) {'
        at = text.find(anchor)
        start = text.rfind(loop, 0, at)
        if start < 0:
            sys.exit(f'{path}: no memory-map loop before the free-range test')
        start = text.rfind('\n', 0, start) + 1
        printline = '\tprint("largest free block %x size %x\\n", best_base, best_size);'
        end = text.find(printline, at)
        if end < 0:
            sys.exit(f'{path}: no largest-free-block print after the loop')
        text = text[:start] + NEW + text[end:]
        changed = True

    if CLAIM_BLOCK_V1 in text:
        if text.count(CLAIM_BLOCK_V1) != 1:
            sys.exit(f'{path}: the first claim_block is there more than once')
        text = text.replace(CLAIM_BLOCK_V1, CLAIM_BLOCK)
        changed = True
    elif 'claim_block(' not in text:
        anchor = 'static int\nchoose_window(const struct payload_info *pi)\n{'
        if text.count(anchor) != 1:
            sys.exit(f'{path}: choose_window is not there once ({text.count(anchor)})')
        text = text.replace(anchor, CLAIM_BLOCK + anchor)
        changed = True
    elif CLAIM_BLOCK not in text:
        sys.exit(f'{path}: claim_block is there but not in a shape this script knows')

    if CLAIM_OLD in text:
        if text.count(CLAIM_OLD) != 1:
            sys.exit(f'{path}: the window claim is there more than once')
        text = text.replace(CLAIM_OLD, CLAIM_NEW)
        changed = True
    elif CLAIM_NEW not in text:
        sys.exit(f'{path}: neither the old nor the new window claim was found')

    if not changed:
        print(f'{path}: already joins touching free ranges and claims them piecewise')
        return
    open(path, 'w', encoding='utf-8', newline='').write(text)
    print(f'{path}: joins touching free ranges, claims the window piecewise')


main()
