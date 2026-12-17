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
0xF4000000..0x280000000 (6335 MB for the kernel; MAX_MEM_SIZE still caps at 7.75 GB).
The resident root image then has 5.3 GB of room instead of 2.5 GB; the fastboot
stage download itself stays limited to 4 GiB - 1, so a system image can be up to
about 3.99 GB.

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


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = os.path.join(sys.argv[1], 'arch/arm64/boot/src/window.c')
    text = open(path, encoding='utf-8', newline='').read()
    if 'seg_lo[128]' in text:
        print(f'{path}: already joins touching free ranges')
        return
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
    open(path, 'w', encoding='utf-8', newline='').write(text[:start] + NEW + text[end:])
    print(f'{path}: choose_window now joins touching free ranges')


main()
